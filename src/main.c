#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "math/vmath.h"
#include "platform/window.h"
#include "render/geometry.h"
#include "render/gltf_loader.h"
#include "render/model.h"
#include "render/renderer.h"
#include "scene/fly_camera.h"

typedef struct Options {
    bool validation;
    long max_frames;        /* 0 = run until the window closes */
    const char* model_path; /* NULL = built-in demo scene */
    bool has_camera;        /* --camera given */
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
    bool floor;             /* --floor: put a floor under the model */
    int animation;          /* which of the model's animations plays; -1 = rest pose */
    float anim_time;        /* start this many seconds into it */
    float anim_speed;       /* playback speed (0 = frozen) */
    bool night;             /* --night: no sun, dim sky */
    bool has_sun;           /* --sun given */
    Vec3 sun_direction;
} Options;

static void print_usage(const char* exe) {
    printf("Usage: %s [options] [model.gltf | model.glb]\n"
           "  --validation      enable Vulkan validation layers (default in Debug builds)\n"
           "  --no-validation   disable them\n"
           "  --frames N        exit after N frames (useful for smoke tests)\n"
           "  --camera X,Y,Z,YAW,PITCH\n"
           "                    start the camera here (angles in degrees; yaw 0 looks down -Z)\n"
           "  --env FILE.hdr    light the scene with an equirectangular HDR panorama\n"
           "                    (default: a procedural sky)\n"
           "  --exposure X      brightness multiplier before tone mapping, on top of\n"
           "                    auto exposure (default 1; above 1 is brighter)\n"
           "  --no-auto-exposure  don't adapt the exposure to the scene's brightness\n"
           "  --sun-intensity X strength of the directional sun (default 3.5; 0 with --env,\n"
           "                    since the panorama has its own sun)\n"
           "  --env-intensity X strength of the environment light (default 1)\n"
           "  --night           no sun and a dim sky, to show off the other lights\n"
           "  --shadow-distance X  how far from the camera the sun casts shadows\n"
           "                    (default: fitted to the scene; 0 = no shadows)\n"
           "  --show-cascades   tint each shadow cascade (debug view)\n"
           "  --sun X,Y,Z       direction towards the sun\n"
           "  --ao-radius X     ambient occlusion radius in world units\n"
           "                    (default: fitted to the scene; 0 = off)\n"
           "  --ao-power X      ambient occlusion strength (default 2)\n"
           "  --show-ao         display the ambient occlusion buffer (debug view)\n"
           "  --bloom X         glow around bright areas (default 0.04; 0 = off)\n"
           "  --no-fxaa         disable anti-aliasing\n"
           "  --floor           put a floor under the model\n"
           "  --animation N     play the model's animation N (default 0; -1 = rest pose)\n"
           "  --anim-time T     start the animation T seconds in\n"
           "  --anim-speed X    animation playback speed (default 1; 0 = frozen)\n"
           "\n"
           "Controls: hold right mouse to look, WASD to move, Space/E up, Ctrl/Q down,\n"
           "          Shift to go faster, mouse wheel to change speed, N for the next animation,\n"
           "          Esc to quit.\n",
           exe);
}

static Options parse_options(int argc, char** argv) {
    Options opts = {
#ifdef NDEBUG
        .validation = false,
#else
        .validation = true,
#endif
        .exposure = 1.0f,
        .sun_intensity = -1.0f,
        .env_intensity = 1.0f,
        .shadow_distance = -1.0f,
        .ao_radius = -1.0f,
        .ao_power = 2.0f,
        .bloom = 0.04f,
        .anim_speed = 1.0f,
    };
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--validation") == 0) {
            opts.validation = true;
        } else if (strcmp(argv[i], "--no-validation") == 0) {
            opts.validation = false;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            opts.max_frames = strtol(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--camera") == 0 && i + 1 < argc) {
            float* c = opts.camera;
            if (sscanf(argv[++i], "%f,%f,%f,%f,%f", &c[0], &c[1], &c[2], &c[3], &c[4]) != 5) {
                fprintf(stderr, "--camera expects X,Y,Z,YAW,PITCH\n");
                exit(EXIT_FAILURE);
            }
            opts.has_camera = true;
        } else if (strcmp(argv[i], "--env") == 0 && i + 1 < argc) {
            opts.env_path = argv[++i];
        } else if (strcmp(argv[i], "--exposure") == 0 && i + 1 < argc) {
            opts.exposure = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--night") == 0) {
            opts.night = true;
        } else if (strcmp(argv[i], "--no-auto-exposure") == 0) {
            opts.no_auto_exposure = true;
        } else if (strcmp(argv[i], "--sun-intensity") == 0 && i + 1 < argc) {
            opts.sun_intensity = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--env-intensity") == 0 && i + 1 < argc) {
            opts.env_intensity = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--shadow-distance") == 0 && i + 1 < argc) {
            opts.shadow_distance = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--ao-radius") == 0 && i + 1 < argc) {
            opts.ao_radius = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--ao-power") == 0 && i + 1 < argc) {
            opts.ao_power = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--bloom") == 0 && i + 1 < argc) {
            opts.bloom = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--floor") == 0) {
            opts.floor = true;
        } else if (strcmp(argv[i], "--animation") == 0 && i + 1 < argc) {
            opts.animation = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--anim-speed") == 0 && i + 1 < argc) {
            opts.anim_speed = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--anim-time") == 0 && i + 1 < argc) {
            opts.anim_time = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--no-fxaa") == 0) {
            opts.no_fxaa = true;
        } else if (strcmp(argv[i], "--show-ao") == 0) {
            opts.show_ao = true;
        } else if (strcmp(argv[i], "--show-cascades") == 0) {
            opts.show_cascades = true;
        } else if (strcmp(argv[i], "--sun") == 0 && i + 1 < argc) {
            Vec3* d = &opts.sun_direction;
            if (sscanf(argv[++i], "%f,%f,%f", &d->x, &d->y, &d->z) != 3 || vec3_length(*d) == 0.0f) {
                fprintf(stderr, "--sun expects X,Y,Z (not all zero)\n");
                exit(EXIT_FAILURE);
            }
            opts.has_sun = true;
        } else if (argv[i][0] != '-' && !opts.model_path) {
            opts.model_path = argv[i];
        } else {
            print_usage(argv[0]);
            exit(strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
        }
    }
    return opts;
}

/* ---------------------------------------------------------------------------
 * Demo scene: a tiled floor, spinning textured cubes, a grid of spheres
 * showing how metallic and roughness change a material, and tinted glass
 * panes that overlap each other (blended, so drawn back to front).
 * ------------------------------------------------------------------------- */

/* Four coloured point lights circling the centre cube and a spot light
 * sweeping the floor. */
#define DEMO_POINT_LIGHTS 4
#define DEMO_LIGHTS (DEMO_POINT_LIGHTS + 1)
static const Vec3 k_demo_light_colors[DEMO_LIGHTS] = {
    {1.0f, 0.55f, 0.2f}, {0.2f, 0.7f, 1.0f}, {1.0f, 0.25f, 0.7f}, {0.4f, 1.0f, 0.3f}, {1.0f, 0.95f, 0.85f},
};

typedef struct DemoScene {
    Model floor;
    Model cube;
    Model spheres;
    Model glass;
    Model bulbs[DEMO_LIGHTS]; /* a small glowing sphere at each light */
} DemoScene;

#define SPHERE_COLUMNS 7

/* A 40 m floor of grey checker tiles with bevelled edges from a normal map. */
static void create_floor(Renderer* r, Model* out) {
    ModelBuilder b;
    model_builder_init(&b);
    Texture floor_color, floor_normals;
    texture_create_checker(&r->ctx, 512, 2, 0xFFB0B0B0u, 0xFF808080u, &floor_color);
    texture_create_tile_normals(&r->ctx, 512, 2, 0.06f, &floor_normals);
    MaterialDesc floor_mat = material_desc_default();
    floor_mat.metallic_factor = 0.0f;
    floor_mat.roughness_factor = 0.55f;
    floor_mat.textures[MATERIAL_TEXTURE_BASE_COLOR].index = (int32_t)model_builder_add_texture(&b, floor_color);
    floor_mat.textures[MATERIAL_TEXTURE_NORMAL].index = (int32_t)model_builder_add_texture(&b, floor_normals);
    uint32_t plane = geometry_add_plane(&b, 40.0f, 20.0f, model_builder_add_material(&b, &floor_mat));
    model_builder_add_draw(&b, plane, mat4_identity());
    model_builder_finish(&b, r, out);
    model_builder_free(&b, &r->ctx);
}

static void demo_scene_create(Renderer* r, DemoScene* scene) {
    ModelBuilder b;
    create_floor(r, &scene->floor);

    /* Cubes: orange and white checker, semi-glossy plastic. */
    model_builder_init(&b);
    Texture cube_tex;
    texture_create_checker(&r->ctx, 256, 4, 0xFF3A7BE8u, 0xFFF2F2F2u, &cube_tex);
    MaterialDesc cube_mat = material_desc_default();
    cube_mat.metallic_factor = 0.0f;
    cube_mat.roughness_factor = 0.4f;
    cube_mat.textures[MATERIAL_TEXTURE_BASE_COLOR].index = (int32_t)model_builder_add_texture(&b, cube_tex);
    uint32_t cube = geometry_add_cube(&b, 1.0f, model_builder_add_material(&b, &cube_mat));
    model_builder_add_draw(&b, cube, mat4_identity());
    model_builder_finish(&b, r, &scene->cube);
    model_builder_free(&b, &r->ctx);

    /* Spheres: top row gold metal, bottom row red plastic; roughness goes
     * from 0 (left) to 1 (right). One primitive per material. */
    model_builder_init(&b);
    for (int row = 0; row < 2; ++row) {
        for (int col = 0; col < SPHERE_COLUMNS; ++col) {
            MaterialDesc mat = material_desc_default();
            bool metal = row == 0;
            mat.base_color_factor = metal ? vec4(1.0f, 0.766f, 0.336f, 1.0f) : vec4(0.8f, 0.08f, 0.06f, 1.0f);
            mat.metallic_factor = metal ? 1.0f : 0.0f;
            mat.roughness_factor = (float)col / (float)(SPHERE_COLUMNS - 1);
            uint32_t prim = geometry_add_sphere(&b, 0.45f, 48, 24, model_builder_add_material(&b, &mat));
            float x = ((float)col - (SPHERE_COLUMNS - 1) * 0.5f) * 1.2f;
            float y = metal ? 2.4f : 1.2f;
            model_builder_add_draw(&b, prim, mat4_translate(vec3(x, y, 0.0f)));
        }
    }
    model_builder_finish(&b, r, &scene->spheres);
    model_builder_free(&b, &r->ctx);

    /* Glass: thin boxes of tinted, glossy, see-through plastic, staggered in
     * depth so they overlap on screen. One primitive each, so each is sorted. */
    model_builder_init(&b);
    const Vec4 tints[] = {{0.9f, 0.15f, 0.1f, 0.45f}, {0.15f, 0.8f, 0.2f, 0.45f}, {0.15f, 0.35f, 0.95f, 0.45f}};
    for (int i = 0; i < 3; ++i) {
        MaterialDesc mat = material_desc_default();
        mat.base_color_factor = tints[i];
        mat.metallic_factor = 0.0f;
        mat.roughness_factor = 0.05f;
        mat.alpha_mode = ALPHA_MODE_BLEND;
        uint32_t prim = geometry_add_cube(&b, 1.0f, model_builder_add_material(&b, &mat));
        Mat4 place = mat4_mul(mat4_translate(vec3(-1.3f + 0.9f * (float)i, 0.55f, 2.6f - 0.6f * (float)i)),
                              mat4_mul(mat4_rotate(vec3(0.0f, 1.0f, 0.0f), 0.35f),
                                       mat4_scale(vec3(1.2f, 1.1f, 0.04f))));
        model_builder_add_draw(&b, prim, place);
    }
    model_builder_finish(&b, r, &scene->glass);
    model_builder_free(&b, &r->ctx);

    /* Bulbs: black, so they only show their own glow. */
    for (int i = 0; i < DEMO_LIGHTS; ++i) {
        model_builder_init(&b);
        MaterialDesc mat = material_desc_default();
        mat.base_color_factor = vec4(0.0f, 0.0f, 0.0f, 1.0f);
        mat.emissive_factor = vec3_scale(k_demo_light_colors[i], 6.0f);
        uint32_t prim = geometry_add_sphere(&b, 0.07f, 16, 8, model_builder_add_material(&b, &mat));
        model_builder_add_draw(&b, prim, mat4_identity());
        model_builder_finish(&b, r, &scene->bulbs[i]);
        model_builder_free(&b, &r->ctx);
    }
}

static void demo_scene_draw(Renderer* r, const DemoScene* scene, float t) {
    renderer_draw_model(r, &scene->floor, mat4_identity());
    renderer_draw_model(r, &scene->spheres, mat4_translate(vec3(0.0f, 0.0f, -6.5f)));

    /* A big cube in the middle and a ring of smaller ones bobbing around it. */
    Mat4 center = mat4_mul(mat4_translate(vec3(0.0f, 1.2f, 0.0f)),
                           mat4_mul(mat4_rotate(vec3(0.0f, 1.0f, 0.0f), t * 0.6f),
                                    mat4_rotate(vec3(1.0f, 0.0f, 0.3f), t * 0.4f)));
    renderer_draw_model(r, &scene->cube, center);

    const int ring = 8;
    for (int i = 0; i < ring; ++i) {
        float a = (float)i / ring * 2.0f * VM_PI + t * 0.2f;
        float bob = 0.25f * sinf(t * 1.5f + (float)i);
        Mat4 m = mat4_mul(mat4_translate(vec3(4.0f * cosf(a), 0.6f + bob, 4.0f * sinf(a))),
                          mat4_mul(mat4_rotate(vec3(0.0f, 1.0f, 0.0f), -a + t),
                                   mat4_scale(vec3(0.6f, 0.6f, 0.6f))));
        renderer_draw_model(r, &scene->cube, m);
    }
    renderer_draw_model(r, &scene->glass, mat4_identity());

    for (int i = 0; i < DEMO_LIGHTS; ++i) {
        Light light = {.color = k_demo_light_colors[i]};
        if (i < DEMO_POINT_LIGHTS) {
            float a = (float)i / DEMO_POINT_LIGHTS * 2.0f * VM_PI - t * 0.5f;
            light.type = LIGHT_POINT;
            light.position = vec3(2.3f * cosf(a), 0.5f + 0.2f * sinf(t * 2.0f + (float)i), 2.3f * sinf(a));
            light.intensity = 2.5f;
        } else {
            /* Hangs above the scene and sweeps a circle on the floor. */
            float a = t * 0.4f;
            Vec3 target = vec3(5.0f * cosf(a), 0.0f, 5.0f * sinf(a));
            light.type = LIGHT_SPOT;
            light.position = vec3(0.0f, 5.0f, 0.0f);
            light.direction = vec3_normalize(vec3_sub(target, light.position));
            light.intensity = 60.0f;
            light.inner_cone = 0.2f;
            light.outer_cone = 0.32f;
        }
        renderer_draw_light(r, &light);
        renderer_draw_model(r, &scene->bulbs[i], mat4_translate(light.position));
    }
}

static void demo_scene_destroy(Renderer* r, DemoScene* scene) {
    model_destroy(r, &scene->floor);
    model_destroy(r, &scene->cube);
    model_destroy(r, &scene->spheres);
    model_destroy(r, &scene->glass);
    for (int i = 0; i < DEMO_LIGHTS; ++i) model_destroy(r, &scene->bulbs[i]);
}

static float bounds_radius(Vec3 lo, Vec3 hi) {
    float radius = 0.5f * vec3_length(vec3_sub(hi, lo));
    return radius > 0.0f ? radius : 1.0f;
}

/* Places the camera so the whole model is in view, and scales speed and
 * clip planes to its size (models range from millimetres to kilometres). */
static void frame_model(FlyCamera* cam, Vec3 lo, Vec3 hi) {
    Vec3 center = vec3_scale(vec3_add(lo, hi), 0.5f);
    float radius = 0.5f * vec3_length(vec3_sub(hi, lo));
    LOG_INFO("Model bounds: (%.2f, %.2f, %.2f) to (%.2f, %.2f, %.2f)", lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
    if (radius <= 0.0f) radius = 1.0f;
    /* Far enough for the bounding sphere to fit the view vertically. */
    float distance = radius / sinf(cam->fov_y_radians * 0.5f);
    Vec3 eye = vec3_add(center, vec3_scale(vec3_normalize(vec3(0.0f, 0.3f, 1.0f)), distance));
    FlyCamera framed = fly_camera_create(eye, center);
    framed.move_speed = radius * 0.5f;
    framed.near_z = radius * 0.001f;
    framed.far_z = radius * 100.0f;
    *cam = framed;
}

#define CROSS_FADE_SECONDS 0.3f

/* Only the sun casts shadows, so a model's own directional light (the first,
 * if it has several) takes its place, at its rest-pose direction. */
static void take_model_sun(Renderer* r, Model* model, Lighting* lighting, bool procedural_sky) {
    for (uint32_t i = 0; i < model->light_count; ++i) {
        const ModelLight* ml = &model->lights[i];
        if (ml->light.type != LIGHT_DIRECTIONAL) continue;
        /* It shines down its node's -Z, so the sun is towards +Z. */
        Vec3 towards = vec3(MAT4_AT(ml->transform, 0, 2), MAT4_AT(ml->transform, 1, 2), MAT4_AT(ml->transform, 2, 2));
        if (vec3_length(towards) == 0.0f) continue;
        lighting->sun_direction = vec3_normalize(towards);
        lighting->sun_color = ml->light.color;
        lighting->sun_intensity = ml->light.intensity;
        if (procedural_sky) renderer_set_sky_environment(r, lighting->sun_direction);
        LOG_INFO("The model's directional light is the sun: (%.2f, %.2f, %.2f), intensity %.2f",
                 lighting->sun_direction.x, lighting->sun_direction.y, lighting->sun_direction.z,
                 lighting->sun_intensity);
        model->lights[i] = model->lights[--model->light_count]; /* so it isn't drawn twice */
        return;
    }
}

int main(int argc, char** argv) {
    Options opts = parse_options(argc, argv);

    Window window;
    window_init(&window, "engine", 1280, 720);

    Renderer renderer;
    renderer_init(&renderer, &window, opts.validation);

    FlyCamera camera = fly_camera_create(vec3(0.0f, 2.5f, 7.0f), vec3(0.0f, 1.0f, 0.0f));
    DemoScene demo = {0};
    Model model = {0};
    bool has_model = false;

    if (opts.model_path) {
        has_model = gltf_load(&renderer, opts.model_path, &model);
        if (!has_model) LOG_WARN("Falling back to the demo scene");
    }
    if (!has_model) demo_scene_create(&renderer, &demo);

    /* Animated models get a pose, updated every frame. */
    ModelPose pose = {0};
    bool posed = has_model && (model.skin_count > 0 || model.animation_count > 0 || model.weight_count > 0);
    int32_t animation = opts.animation < (int)model.animation_count ? opts.animation : -1;
    float anim_time = opts.anim_time;
    bool next_key_was_down = false;
    int32_t fade_from = -1;    /* animation being faded out */
    float fade_from_time = 0.0f;
    float fade = 1.0f;         /* 0..1 through a cross-fade; 1 = none */
    Vec3 bounds_min = model.bounds_min, bounds_max = model.bounds_max;
    if (posed) {
        model_pose_init(&model, &pose);
        /* Frame what the animation shows: skeletons often turn the bind pose around. */
        model_pose_update(&model, &pose, animation, anim_time);
        bounds_min = pose.bounds_min;
        bounds_max = pose.bounds_max;
    }
    float radius = bounds_radius(bounds_min, bounds_max);
    if (has_model) frame_model(&camera, bounds_min, bounds_max);

    /* Optional floor under the model, about ten times its size. */
    Model floor = {0};
    bool has_floor = has_model && opts.floor;
    Mat4 floor_transform = mat4_identity();
    if (has_floor) {
        create_floor(&renderer, &floor);
        Vec3 center = vec3_scale(vec3_add(bounds_min, bounds_max), 0.5f);
        float s = radius / 4.0f;
        floor_transform = mat4_mul(mat4_translate(vec3(center.x, bounds_min.y, center.z)), mat4_scale(vec3(s, s, s)));
    }
    if (opts.has_camera) {
        camera.position = vec3(opts.camera[0], opts.camera[1], opts.camera[2]);
        camera.yaw = vm_radians(opts.camera[3]);
        camera.pitch = vm_radians(opts.camera[4]);
    }

    /* The renderer starts with a procedural sky whose sun is at this
     * direction; an HDR panorama replaces it and brings its own sun. */
    Lighting lighting = {
        .sun_direction = vec3(0.4f, 1.0f, 0.6f),
        .sun_color = vec3(1.0f, 0.96f, 0.88f),
        .sun_intensity = 3.5f,
        .environment_intensity = opts.env_intensity,
        .exposure = opts.exposure,
        .auto_exposure = !opts.no_auto_exposure,
        /* Shadows reach about as far as the scene is big (the demo floor is 40 m). */
        .shadow_distance = has_model ? 3.0f * radius : 30.0f,
        /* Ambient occlusion looks for blockers within about a metre in
         * room-sized scenes (Sponza's radius is about 17 m). */
        .ao_radius = has_model ? 0.06f * radius : 1.0f,
        .ao_power = opts.ao_power,
        .bloom_strength = opts.bloom,
    };
    if (opts.shadow_distance >= 0.0f) lighting.shadow_distance = opts.shadow_distance;
    if (opts.ao_radius >= 0.0f) lighting.ao_radius = opts.ao_radius;
    renderer.show_cascades = opts.show_cascades;
    renderer.show_ao = opts.show_ao;
    renderer.fxaa = !opts.no_fxaa;
    if (opts.env_path && !renderer_load_environment(&renderer, opts.env_path)) {
        LOG_WARN("Keeping the procedural sky");
    } else if (opts.env_path) {
        /* Its brightest spot is (almost always) the sun: keep the directional
         * light there, but off by default, as the panorama already lights the
         * scene from that direction. */
        lighting.sun_direction = renderer.environment.brightest_direction;
        lighting.sun_intensity = 0.0f;
        LOG_INFO("Brightest direction: (%.2f, %.2f, %.2f)", lighting.sun_direction.x, lighting.sun_direction.y,
                 lighting.sun_direction.z);
    }
    if (has_model) take_model_sun(&renderer, &model, &lighting, !opts.env_path);
    if (opts.night) {
        lighting.sun_intensity = 0.0f;
        lighting.environment_intensity = 0.05f * opts.env_intensity;
    }
    if (opts.has_sun) {
        lighting.sun_direction = opts.sun_direction;
        /* The procedural sky's glow follows the sun. */
        if (!opts.env_path) renderer_set_sky_environment(&renderer, opts.sun_direction);
    }
    if (opts.sun_intensity >= 0.0f) lighting.sun_intensity = opts.sun_intensity;

    double start_time = window_time();
    double last_time = start_time;
    double fps_timer = start_time;
    long frame_count = 0, fps_frames = 0;

    while (!window_should_close(&window)) {
        window_poll_events(&window);
        if (window_key_down(&window, GLFW_KEY_ESCAPE)) break;

        double now = window_time();
        float dt = (float)(now - last_time);
        if (dt > 0.1f) dt = 0.1f; /* don't teleport after a hitch */
        last_time = now;
        float t = (float)(now - start_time);

        fly_camera_update(&camera, &window, dt);
        bool next_key = window_key_down(&window, GLFW_KEY_N);
        if (posed && next_key && !next_key_was_down && model.animation_count > 0) {
            /* Cross-fade from the current animation (which keeps playing
             * meanwhile) into the next one. */
            fade_from = animation;
            fade_from_time = anim_time;
            fade = 0.0f;
            animation = (animation + 1) % (int32_t)model.animation_count;
            anim_time = 0.0f;
            LOG_INFO("Playing animation %d: '%s'", animation, model.animations[animation].name);
        }
        next_key_was_down = next_key;
        if (posed) {
            if (fade < 1.0f) {
                model_pose_blend(&model, &pose, fade_from, fade_from_time, animation, anim_time, fade);
                fade_from_time += dt * opts.anim_speed;
                fade += dt / CROSS_FADE_SECONDS;
            } else {
                model_pose_update(&model, &pose, animation, anim_time);
            }
            anim_time += dt * opts.anim_speed;
        }
        Camera view = fly_camera_to_camera(&camera);

        if (!renderer_begin_frame(&renderer, &view, &lighting)) {
            window_wait_events(); /* minimised: sleep until something happens */
            continue;
        }
        if (posed) renderer_draw_model_posed(&renderer, &model, &pose, mat4_identity());
        else if (has_model) renderer_draw_model(&renderer, &model, mat4_identity());
        if (has_floor) renderer_draw_model(&renderer, &floor, floor_transform);
        else if (!has_model) demo_scene_draw(&renderer, &demo, t);
        renderer_end_frame(&renderer);

        ++frame_count;
        ++fps_frames;
        if (now - fps_timer >= 1.0) {
            char title[192], exposure[32] = "";
            if (lighting.auto_exposure) {
                snprintf(exposure, sizeof(exposure), " | exposure %+.1f EV", renderer.stats_exposure_stops);
            }
            snprintf(title, sizeof(title), "engine | %.0f fps | %u/%u drawn | %u lights%s | speed %.2f",
                     fps_frames / (now - fps_timer), renderer.stats_drawn, renderer.stats_total,
                     renderer.stats_lights, exposure, camera.move_speed);
            window_set_title(&window, title);
            fps_timer = now;
            fps_frames = 0;
        }
        if (opts.max_frames > 0 && frame_count >= opts.max_frames) break;
    }

    vkDeviceWaitIdle(renderer.ctx.device);
    if (posed) model_pose_free(&pose);
    if (has_floor) model_destroy(&renderer, &floor);
    if (has_model) model_destroy(&renderer, &model);
    else demo_scene_destroy(&renderer, &demo);
    renderer_shutdown(&renderer);
    window_shutdown(&window);
    LOG_INFO("Rendered %ld frames", frame_count);
    return EXIT_SUCCESS;
}
