#ifndef ENGINE_APP_H
#define ENGINE_APP_H

#include <stdbool.h>

#include "platform/window.h"
#include "render/adaptive_resolution.h"
#include "render/model.h"
#include "render/renderer.h"
#include "scene/character.h"
#include "scene/demo_scene.h"
#include "scene/effect_instance.h"
#include "scene/fly_camera.h"
#include "scene/navigation.h"
#include "scene/npc.h"
#include "world.h"

/*
 * The "game": what is shown and how it moves, shared by every platform. The
 * desktop main (main.c) and Android's (android_main.c) only differ in how
 * they get a window, options and input, and in how they run the loop.
 */

/* Quality presets: what to give up for speed. Phones start on low, desktops
 * on high; P (desktop) or a tap on the left half (Android) cycles them. */
typedef enum Quality { QUALITY_LOW, QUALITY_MEDIUM, QUALITY_HIGH, QUALITY_COUNT } Quality;

typedef struct QualityPreset {
    const char* name;
    float render_scale;       /* see renderer_set_render_scale */
    uint32_t shadow_cascades; /* see renderer_set_shadow_quality */
    uint32_t shadow_map_size;
    uint32_t light_shadow_size; /* spot and point light shadows (see renderer_set_light_shadow_size); 0 = off */
    bool ssao;  /* ambient occlusion */
    bool ssao_lean; /* with half the samples (see ssao.h) */
    bool bloom;
    uint32_t bloom_scale; /* the bloom chain starts at 1/bloom_scale of the render size (2 or 4) */
    bool fxaa;
    bool oit;   /* order-independent transparency, else blended surfaces are sorted */
    uint32_t fog_steps; /* volumetric fog's steps per ray (see renderer.fog_steps); 0 = no fog */
    uint32_t fog_scale; /* the fog's march at 1/fog_scale of the render resolution (2 or 4) */
    bool fog_light_shadows; /* the fog sees point and spot lights' shadows (shafts from them) */
    uint32_t probe_batch; /* light probes baked per frame (see probes.h); 0 = no probes */
    float particles;      /* fraction of each particle system drawn (see renderer.particle_density) */
} QualityPreset;

const QualityPreset* app_quality_preset(Quality quality);
/* QUALITY_COUNT if `name` isn't one. */
Quality app_quality_from_name(const char* name);

typedef struct AppOptions {
    bool validation;
    /* Models to switch between (M on desktops, holding the right half on
     * phones), after the built-in demo scene. Starts on the first one, or on
     * the demo scene if there are none or start_on_demo is set. */
    const char* const* model_paths;
    uint32_t model_count;
    bool start_on_demo;
    bool has_camera;        /* camera given */
    float camera[5];        /* x, y, z, yaw (degrees), pitch (degrees) */
    const char* env_path;   /* NULL = procedural sky */
    float exposure;
    bool no_auto_exposure;
    float sun_intensity;    /* < 0 = default (3.5 with the sky, 0 with an HDR) */
    float env_intensity;
    float shadow_distance;  /* < 0 = default (fits the scene) */
    bool show_cascades;
    float ao_radius;        /* < 0 = default (fits the scene) */
    float ao_power;
    bool show_ao;
    float bloom;
    bool no_fxaa;
    bool no_oit;            /* sort blended surfaces instead of weighted blended OIT */
    bool taa;               /* temporal anti-aliasing instead of FXAA */
    bool ssr;               /* screen-space reflections */
    bool no_light_shadows;  /* no shadows from spot and point lights */
    bool no_shadow_cache;   /* draw every light shadow layer every frame (to compare with the cache) */
    bool no_occlusion_culling; /* draw everything in view (to compare with culling) */
    float fog;              /* volumetric fog to start with: about how many times light dims by e over the
                               shadow distance (0 = off; F or a two-finger tap turns it on at 1) */
    float fog_anisotropy;   /* how much the fog scatters forwards, -1..1 */
    float fog_height;       /* height fog: thins by e every fog_height x the scene's height above its
                               ground (0 = the same everywhere) */
    float fog_noise;        /* how patchy the fog is, 0..1 (0 = even) */
    float fog_wind;         /* how fast the patches drift (1 = their size in 20 s; 0 = still) */
    bool no_probes;         /* light the scene from the environment map only, without light probes */
    bool no_texture_compression; /* keep material textures RGBA8 */
    bool no_texture_cache;       /* compress them on every load */
    bool no_background_textures; /* compress a model's textures before showing it, not in the frames after */
    uint32_t astc_block;         /* ASTC's footprint for opaque textures, 4, 5, 6 or 8 (0 = the default, 5) */
    bool no_astc;                /* use ETC2 on a GPU that also has ASTC */
    bool astc_check;             /* encode each texture to ASTC too and log its PSNR (texture_astc_check) */
    Quality quality;        /* the preset to start with */
    float render_scale;     /* resolution, as a fraction of the window's; 0 = the preset's */
    float target_fps;       /* adaptive resolution: lower the render scale (from the one above) to keep
                               the GPU's time per frame under 1/target_fps; 0 = off */
    bool stats;             /* frame rate and GPU times over the picture */
    const char* quality_hint; /* how to change the preset, for the overlay */
    const char* model_hint;   /* how to change the model, for the overlay */
    bool can_open_files;      /* the platform has a file picker: the menu offers it (see wants_file_picker) */
    bool has_gyroscope;       /* the platform can turn the camera with the gyroscope: the menu offers it */
    bool floor;             /* put a floor under the model */
    int animation;          /* which of the model's animations plays; -1 = rest pose */
    float anim_time;        /* start this many seconds into it */
    float anim_speed;       /* playback speed (0 = frozen) */
    int blend[2];           /* two cycles to blend (e.g. walk, run), and start on; -1: found by name */
    float blend_weight;     /* fixed weight of blend[1], 0 to 1; < 0 sweeps it back and forth */
    int additive;           /* animation added on top of the others; -1 = none */
    const char* additive_node; /* limit it to this node and those below; NULL = all */
    bool play;              /* start in play mode: walk the model around */
    const char* play_hint;  /* the controls of play mode, for the overlay */
    bool night;             /* no sun, dim sky */
    bool has_sun;           /* sun_direction given */
    Vec3 sun_direction;
    bool has_smoke;         /* smoke rises from smoke_position in loaded models */
    Vec3 smoke_position;
    const char* effect_path;  /* an effect file (see effect.h), reloaded when it changes */
    bool has_effect_at;       /* placed at effect_at, scaled by effect_scale (else on the scene's ground) */
    Vec3 effect_at;
    float effect_scale;
    const char* level_path; /* a static model to walk through: loaded models stand in it (see app.c) */
    float character_height; /* in a level, models are scaled to this height (level units, metres) */
    int32_t npcs;           /* in a level, this many copies of the model wander by themselves (-1: the scene's, else 0) */
    bool has_spawn;         /* in a level, models stand at `spawn` (else at its middle) */
    Vec3 spawn;
    float spawn_heading;    /* radians, the way they face: 0 = +Z, pi/2 = +X */
    bool no_foot_ik;        /* in a level, leave the feet as animated instead of on the ground */
    const char* clips;      /* the character's action clips: "jump=NAME,land=NAME,..." (else found by name) */
    uint32_t swarm;         /* this many small coloured lights wander over the scene (clustered lighting's demo) */
} AppOptions;

AppOptions app_default_options(void);

/* The scene editor (update_editor in app.c, the arithmetic in
 * scene_edit.h): F2 opens it over a scene file. A click picks an entity; a
 * drag moves it over the level plane through the point grabbed (with Shift,
 * up and down); the wheel while dragging turns it, Ctrl+wheel scales it;
 * Insert adds one from a list of models, Ctrl+D copies, Delete deletes; G
 * steps through the grid's sizes; Ctrl+Z undoes; Ctrl+S writes the changes
 * into the file. */
#define EDITOR_UNDO_MAX 64
typedef struct EditorUndo {
    Entity* entities; /* malloc'd: the list as it was before a change */
    uint32_t count;
    int32_t selected;
} EditorUndo;

typedef struct Editor {
    bool open;
    int32_t selected; /* entity index, -1 = none */
    bool dragging;
    bool vertical;      /* Shift was held when the drag started: up and down only */
    Vec3 grab;          /* the point grabbed, in the world */
    Vec3 grab_offset;   /* from the point grabbed to the entity's world position */
    Vec3 start;         /* the entity's world position when the drag started */
    Vec3 plane_normal;  /* of the plane the pointer drags the point over */
    bool unsaved;       /* changed since the file was last read or saved */
    EditorUndo undo[EDITOR_UNDO_MAX]; /* the oldest falls off the bottom */
    uint32_t undo_count;
    uint32_t grid;      /* which of the grid's sizes (app.c): 0 = off */
    double scaled_at;   /* when Ctrl+wheel last scaled: notches close together are one undo step */
    /* Insert's list of models (the scene's own, those next to it and on the
     * command line), and their paths as the scene names them. */
    Menu picker;
    char picker_paths[MENU_ITEMS_MAX][ENTITY_PATH_MAX];
} Editor;

typedef struct App {
    AppOptions opts;
    Renderer renderer;
    FlyCamera camera;
    Lighting lighting;
    AdaptiveResolution adaptive; /* see opts.target_fps */

    /* The models to switch between: the demo scene is number 0, then
     * paths[i] is number i + 1. Files the user opens are added at the end. */
    char** paths; /* malloc'd copies */
    uint32_t path_count, path_capacity;
    uint32_t current; /* what is shown: 0 = the demo scene */

    DemoScene demo;
    Model model;
    bool has_model;
    Menu menu;              /* the model menu (Tab, or holding the right half of a phone's screen) */
    bool gyro_look;         /* the user turned gyroscope look on (the platform reads it) */
    bool wants_file_picker; /* the menu asked for a file: the platform shows its picker and clears this */
    World scene_world; /* a scene file's entities (see world.h), instead of a model */
    bool has_scene;
    Editor editor;     /* F2: moving the scene's entities with the mouse */
    ParticleSystem smoke; /* --smoke, in a loaded model */
    bool has_smoke;
    /* --effect: the file's emitters, and the systems made from them in the
     * current scene. */
    Effect effect;
    bool has_effect;    /* the file was read at least once */
    EffectInstance effect_instance;
    bool effect_placed; /* effect_instance exists */
    Vec3 effect_origin;
    float effect_scale;
    int64_t effect_mtime; /* the file's, when it was read */
    double effect_check;  /* when hot reload last looked at it */
    Model floor;       /* created once, if the options ask for a floor */
    bool floor_created;
    bool has_floor;    /* shown under the current model */
    Mat4 floor_transform;
    bool has_environment; /* an HDR panorama replaced the procedural sky */
    Vec3 sky_sun;         /* where the procedural sky's sun is */

    /* A line for the overlay, such as a model that failed to load. */
    char message[160];
    double message_until;
    /* The model to show next frame, plus one (0 = none): a switch draws one
     * frame saying it's loading first, as the load stops everything. */
    uint32_t pending_model;

    /* Animated models get a pose, updated every frame. What plays is a
     * "motion": one of the model's animations, or (numbered animation_count)
     * the blend of two cycles at the same phase. */
    ModelPose pose;
    bool posed;
    int32_t animation;    /* the motion playing; -1 = rest pose */
    float anim_time;      /* seconds into it, or for the blend, its phase (0 to 1) */
    int32_t fade_from;    /* motion being faded out */
    float fade_from_time;
    float fade;           /* 0..1 through a cross-fade; 1 = none */
    int32_t blend_a, blend_b; /* the blend's two cycles, or -1 if the model has no such pair */
    float blend_weight;   /* how much of blend_b, now */
    float blend_clock;    /* drives the sweep */
    int32_t additive;     /* animation added on top, or -1 */
    float additive_time;
    float* additive_mask; /* per node, or NULL for all */

    /* Play mode, the motion after the blend when the model has walk and run
     * cycles: the controls walk the model around, and the camera follows. */
    bool has_gaits;
    CharacterGaits gaits;
    Character character;
    float follow_distance; /* from the camera to the point it looks at, above the character */
    float model_height;    /* of the model's first frame, and where its feet are */
    float model_ground;
    float model_size;      /* its height or length, whichever is more */
    Vec3 swarm_min, swarm_max; /* the box the swarm of lights wanders in (see opts.swarm) */
    Vec3 play_lo, play_hi; /* where it can walk: the floor, less a margin */
    float pin_x, pin_z;    /* where the root stays, for cycles that move it forward (root motion) */
    Mat4 model_transform;  /* where the model is drawn: wherever play mode left it */

    /* A level (--level, loaded once, or a scene file's): drawn with every
     * loaded model, which stands in it, scaled to the character height, and
     * walks through it in play mode, colliding with it. */
    Model level;
    bool has_level;
    CollisionMesh collision; /* its static surfaces */
    /* What its animations move (platforms, lifts, turntables) collides as
     * moving bodies, placed each frame by the level's pose. */
    CollisionBody* bodies;
    uint32_t body_count;
    CollisionWorld world; /* the static mesh and the bodies, as the character sees them */
    ModelPose level_pose;
    AnimationLayer* level_layers; /* one per animation, each masked to the nodes it moves */
    float* level_masks;           /* node_count per animation */
    bool level_animated;
    float level_time;
    Vec3 spawn;           /* where models stand, on the level's floor */
    /* Where the level and its character came from: the command line (kept
     * for the whole run) or the scene file shown (loaded with it, freed when
     * switching away). The spawn point and height asked for, from either. */
    bool level_from_scene;
    bool has_spawn_point;
    Vec3 spawn_point;
    float spawn_heading;    /* radians */
    float character_height; /* level units */
    float feet_offset;    /* model units from the model's origin up to its feet */
    CharacterShape shape; /* the character's body, sized to the model */
    /* Foot IK, in a level: each leg's foot, raised or lowered by how far the
     * ground under it is above or below the ground under the character
     * (eased, so steps don't snap). */
    LegChain legs[4];
    uint32_t leg_count;
    float leg_offsets[4];
    float body_length; /* along its heading */
    /* NPCs (npc.h): copies of the character wandering the level, finding
     * their way over the navigation grid built from its collision mesh.
     * Made by scene_load in a level, each with its own pose. */
    NavGrid nav;
    bool has_nav;
    Npc* npcs;
    ModelPose* npc_poses;
    uint32_t npc_count;
    float body_tilt;   /* radians, nose up: a long model follows the slope */

    Quality quality;
    float fog;     /* the amount shown (see AppOptions.fog); 0 = off */
    float fog_ground, fog_scene_height; /* what the height fog is relative to (scene_load) */
    Vec3 fog_drift; /* how far the wind has moved the fog's noise, in its patches' sizes */
    bool probes;   /* light probes on (I toggles; the low preset has none) */

    double start_time, last_time;
    long frame_count;

    /* "N fps | GPU ms | drawn | lights | exposure | speed", refreshed about
     * once a second. */
    double status_timer;
    long status_frames;
    char status[224];
    bool status_changed; /* set when status is refreshed; the caller clears it */
    /* What the stats overlay last showed, to redraw it between refreshes. */
    double overlay_fps;
    float overlay_gpu_ms[GPU_TIMER_COUNT];
    bool overlay_has_gpu_ms;
} App;

/* Creates the renderer on `window`, then the scene the options ask for. */
void app_init(App* app, Window* window, const AppOptions* opts);
/* Shows model number `index` (0 = the demo scene), in place of the current
 * one. Waits for the GPU. If it fails to load, shows the demo scene. */
void app_show_model(App* app, uint32_t index);
/* Shows the model at `path`, adding it to the list unless it's there. */
void app_open_model(App* app, const char* path);
/* Adds `path` to the list unless it's there; returns its index (from 1). */
uint32_t app_add_model_path(App* app, const char* path);
/* A line for the overlay, shown for a few seconds (and logged). */
#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
void app_show_message(App* app, const char* format, ...);
/* Steps the camera and animations by the time since the last call, then
 * renders a frame. Returns false if nothing could be drawn (the window is
 * minimised, or has no surface). */
bool app_frame(App* app, const Controls* controls);
void app_shutdown(App* app);

#endif
