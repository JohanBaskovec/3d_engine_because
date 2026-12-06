#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "core/array.h"
#include "core/log.h"

static void print_usage(const char* exe) {
    printf("Usage: %s [options] [model.gltf | model.glb | scene.scene]...\n"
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
           "  --no-light-shadows  no shadows from spot and point lights\n"
           "  --no-shadow-cache   draw light shadows every frame, even where nothing moved\n"
           "  --no-occlusion-culling  draw everything in view, even what is hidden behind other things\n"
           "  --sun X,Y,Z       direction towards the sun\n"
           "  --smoke X,Y,Z     smoke rising from this point of the model (GPU particles)\n"
           "  --effect FILE     particle emitters from an effect file (see effects/), reloaded when it changes\n"
           "  --effect-at X,Y,Z[,SCALE]  where the effect stands (default: the middle of the ground)\n"
           "  --lights N        N small coloured lights wander over the scene (clustered lighting)\n"
           "  --ao-radius X     ambient occlusion radius in world units\n"
           "                    (default: fitted to the scene; 0 = off)\n"
           "  --ao-power X      ambient occlusion strength (default 2)\n"
           "  --show-ao         display the ambient occlusion buffer (debug view)\n"
           "  --bloom X         glow around bright areas (default 0.04; 0 = off)\n"
           "  --no-fxaa         disable anti-aliasing\n"
           "  --no-oit          sort transparent surfaces instead of order-independent\n"
           "                    transparency\n"
           "  --taa             temporal anti-aliasing instead of FXAA (T toggles it)\n"
           "  --ssr             screen-space reflections on smooth surfaces (R toggles them)\n"
           "  --quality Q       low, medium or high (default high; P cycles them)\n"
           "  --render-scale X  render at X times the window's resolution, 0.25 to 1\n"
           "                    (default: the quality preset's); the picture is scaled\n"
           "                    up to the window\n"
           "  --target-fps N    adaptive resolution: lower the render scale (down to half\n"
           "                    the preset's) while the GPU takes longer than 1/N s a frame\n"
           "  --stats           show frame rate and GPU time per pass over the picture\n"
           "  --floor           put a floor under the model\n"
           "  --animation N     play the model's animation N (default 0; -1 = rest pose)\n"
           "  --anim-time T     start the animation T seconds in\n"
           "  --anim-speed X    animation playback speed (default 1; 0 = frozen)\n"
           "  --blend A,B       start on a blend of cycles A and B (e.g. walk and run) at\n"
           "                    the same phase; without it, N reaches a blend of the\n"
           "                    animations named walk and run, if there are\n"
           "  --blend-weight X  how much of B, 0 to 1 (default: sweeps back and forth)\n"
           "  --additive N      add animation N on top, as a change from its first frame\n"
           "  --additive-node S only on node S and those below it\n"
           , exe);
    printf("  --fog AMOUNT      volumetric fog, about how many times light dims by e over\n"
           "                    the shadow distance (1: haze, 3: thick); F toggles it\n"
           "  --fog-anisotropy G  how much it scatters forwards, -1..1 (default 0.6)\n"
           "  --fog-height H    height fog: it thins by e every H times the scene's height\n"
           "                    above its ground (default 0: the same everywhere)\n"
           "  --fog-noise A     patchy fog, 0 to 1 (default 0: even)\n"
           "  --fog-wind S      how fast the patches drift (default 1; 0: still)\n"
           "  --no-probes       no light probes: indirect light from the environment map\n"
           "                    only (I toggles them)\n"
           "  --no-texture-compression  keep material textures RGBA8 instead of\n"
           "                    block-compressing them as they load (BC, ASTC or ETC2)\n"
           "  --astc-block N    ASTC's block for opaque textures: 4 (4x4, 8 bits a texel),\n"
           "                    5 (default, 5.1), 6 (3.6) or 8 (2); textures with alpha\n"
           "                    take 4x4\n"
           "  --no-astc         ETC2 instead of ASTC on a GPU that has both\n"
           "  --astc-check      also encode every texture to ASTC, decode it on the CPU and\n"
           "                    log how close it comes (PSNR), on any GPU\n"
           "  --no-texture-cache  compress textures every time instead of keeping them\n"
           "                    on disk for the next load\n"
           "  --no-background-textures  compress a model's textures before showing it,\n"
           "                    instead of showing it at once and compressing them over\n"
           "                    the next frames\n"
           "  --play            start in play mode: walk the model around (needs walk and\n"
           "                    run cycles; N reaches it after the blend)\n");
    /* In parts: C compilers need only take string literals up to 4095 characters. */
    printf("  --level FILE      a level (a glTF model) for the models to stand in and walk\n"
           "                    through in play mode, colliding with its walls and floors\n"
           "  --character-height H  in a level, scale models to this height (default 1.2)\n"
           "  --npcs N            in a level, N copies of the model wander by themselves (a scene's npcs = N)\n"
           "  --spawn X,Y,Z[,HEADING]  in a level, where models stand (default: its\n"
           "                    middle), facing HEADING degrees (0 = +Z, 90 = +X)\n"
           "  --no-foot-ik      in a level, don't put the feet on the ground (steps, slopes)\n"
           "  --clips LIST      play mode's action clips, e.g. jump=Leap,land=Survey (start, stop,\n"
           "                    turn, turn_left, turn_right, jump, fall, land; else found by name)\n"
           "\n"
           "Controls: hold right mouse to look, WASD to move, Space/E up, Ctrl/Q down,\n"
           "          Shift to go faster, mouse wheel to change speed, N for the next animation,\n"
           "          P for the next quality preset, F for fog, I for light probes, T for TAA,\n"
           "          M for the next model (the demo scene, then the models given), Tab for a menu\n"
           "          of them, F2 to edit a scene file's entities, Esc to quit. Drop a model file on\n"
           "          the window to open it.\n");
}

static AppOptions parse_options(int argc, char** argv, long* max_frames) {
    AppOptions opts = app_default_options();
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--validation") == 0) {
            opts.validation = true;
        } else if (strcmp(argv[i], "--no-validation") == 0) {
            opts.validation = false;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            *max_frames = strtol(argv[++i], NULL, 10);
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
        } else if (strcmp(argv[i], "--blend") == 0 && i + 1 < argc) {
            if (sscanf(argv[++i], "%d,%d", &opts.blend[0], &opts.blend[1]) != 2) {
                fprintf(stderr, "--blend expects A,B (two animation numbers)\n");
                exit(EXIT_FAILURE);
            }
        } else if (strcmp(argv[i], "--blend-weight") == 0 && i + 1 < argc) {
            opts.blend_weight = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--additive") == 0 && i + 1 < argc) {
            opts.additive = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--additive-node") == 0 && i + 1 < argc) {
            opts.additive_node = argv[++i];
        } else if (strcmp(argv[i], "--fog") == 0 && i + 1 < argc) {
            opts.fog = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--fog-anisotropy") == 0 && i + 1 < argc) {
            opts.fog_anisotropy = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--fog-height") == 0 && i + 1 < argc) {
            opts.fog_height = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--fog-noise") == 0 && i + 1 < argc) {
            opts.fog_noise = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--fog-wind") == 0 && i + 1 < argc) {
            opts.fog_wind = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--play") == 0) {
            opts.play = true;
        } else if (strcmp(argv[i], "--no-foot-ik") == 0) {
            opts.no_foot_ik = true;
        } else if (strcmp(argv[i], "--clips") == 0 && i + 1 < argc) {
            opts.clips = argv[++i];
        } else if (strcmp(argv[i], "--level") == 0 && i + 1 < argc) {
            opts.level_path = argv[++i];
        } else if (strcmp(argv[i], "--character-height") == 0 && i + 1 < argc) {
            opts.character_height = strtof(argv[++i], NULL);
            if (!(opts.character_height > 0.0f)) {
                fprintf(stderr, "--character-height expects a positive number\n");
                exit(EXIT_FAILURE);
            }
        } else if (strcmp(argv[i], "--npcs") == 0 && i + 1 < argc) {
            opts.npcs = atoi(argv[++i]);
            if (opts.npcs < 0 || opts.npcs > 64) {
                fprintf(stderr, "--npcs expects 0 to 64\n");
                exit(EXIT_FAILURE);
            }
        } else if (strcmp(argv[i], "--spawn") == 0 && i + 1 < argc) {
            Vec3* p = &opts.spawn;
            float heading = 0.0f;
            if (sscanf(argv[++i], "%f,%f,%f,%f", &p->x, &p->y, &p->z, &heading) < 3) {
                fprintf(stderr, "--spawn expects X,Y,Z or X,Y,Z,HEADING\n");
                exit(EXIT_FAILURE);
            }
            opts.spawn_heading = vm_radians(heading);
            opts.has_spawn = true;
        } else if (strcmp(argv[i], "--no-fxaa") == 0) {
            opts.no_fxaa = true;
        } else if (strcmp(argv[i], "--no-probes") == 0) {
            opts.no_probes = true;
        } else if (strcmp(argv[i], "--no-texture-compression") == 0) {
            opts.no_texture_compression = true;
        } else if (strcmp(argv[i], "--no-texture-cache") == 0) {
            opts.no_texture_cache = true;
        } else if (strcmp(argv[i], "--no-background-textures") == 0) {
            opts.no_background_textures = true;
        } else if (strcmp(argv[i], "--astc-block") == 0 && i + 1 < argc) {
            int side = atoi(argv[++i]);
            if (side < 4 || side > 8 || side == 7) {
                fprintf(stderr, "--astc-block takes 4, 5, 6 or 8\n");
                exit(EXIT_FAILURE);
            }
            opts.astc_block = (uint32_t)side;
        } else if (strcmp(argv[i], "--no-astc") == 0) {
            opts.no_astc = true;
        } else if (strcmp(argv[i], "--astc-check") == 0) {
            opts.astc_check = true;
        } else if (strcmp(argv[i], "--no-oit") == 0) {
            opts.no_oit = true;
        } else if (strcmp(argv[i], "--ssr") == 0) {
            opts.ssr = true;
        } else if (strcmp(argv[i], "--taa") == 0) {
            opts.taa = true;
        } else if (strcmp(argv[i], "--no-shadow-cache") == 0) {
            opts.no_shadow_cache = true;
        } else if (strcmp(argv[i], "--no-occlusion-culling") == 0) {
            opts.no_occlusion_culling = true;
        } else if (strcmp(argv[i], "--no-light-shadows") == 0) {
            opts.no_light_shadows = true;
        } else if (strcmp(argv[i], "--quality") == 0 && i + 1 < argc) {
            opts.quality = app_quality_from_name(argv[++i]);
            if (opts.quality == QUALITY_COUNT) {
                fprintf(stderr, "--quality expects low, medium or high\n");
                exit(EXIT_FAILURE);
            }
        } else if (strcmp(argv[i], "--stats") == 0) {
            opts.stats = true;
        } else if (strcmp(argv[i], "--render-scale") == 0 && i + 1 < argc) {
            opts.render_scale = strtof(argv[++i], NULL);
        } else if (strcmp(argv[i], "--target-fps") == 0 && i + 1 < argc) {
            opts.target_fps = strtof(argv[++i], NULL);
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
        } else if (strcmp(argv[i], "--lights") == 0 && i + 1 < argc) {
            opts.swarm = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--smoke") == 0 && i + 1 < argc) {
            Vec3* p = &opts.smoke_position;
            if (sscanf(argv[++i], "%f,%f,%f", &p->x, &p->y, &p->z) != 3) {
                fprintf(stderr, "--smoke expects X,Y,Z\n");
                exit(EXIT_FAILURE);
            }
            opts.has_smoke = true;
        } else if (strcmp(argv[i], "--effect") == 0 && i + 1 < argc) {
            opts.effect_path = argv[++i];
        } else if (strcmp(argv[i], "--effect-at") == 0 && i + 1 < argc) {
            Vec3* p = &opts.effect_at;
            int n = sscanf(argv[++i], "%f,%f,%f,%f", &p->x, &p->y, &p->z, &opts.effect_scale);
            if (n < 3 || opts.effect_scale <= 0.0f) {
                fprintf(stderr, "--effect-at expects X,Y,Z or X,Y,Z,SCALE (SCALE > 0)\n");
                exit(EXIT_FAILURE);
            }
            opts.has_effect_at = true;
        } else if (argv[i][0] != '-') {
            /* Model files: argv lives as long as the program. */
            static const char* paths[64];
            if (opts.model_count == ARRAY_COUNT(paths)) {
                fprintf(stderr, "Too many models (at most %zu)\n", ARRAY_COUNT(paths));
                exit(EXIT_FAILURE);
            }
            paths[opts.model_count++] = argv[i];
            opts.model_paths = paths;
        } else {
            print_usage(argv[0]);
            exit(strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
        }
    }
    return opts;
}

int main(int argc, char** argv) {
    long max_frames = 0;
    AppOptions opts = parse_options(argc, argv, &max_frames);
    opts.play_hint = "WASD: walk, Shift: run, Space: jump, mouse: look, wheel: zoom";
    opts.model_hint = opts.model_count > 0 ? "M: next model, Tab: menu, or drop a file on the window" : NULL;

    Window window;
    window_init(&window, "engine", 1280, 720);
    App* app = malloc(sizeof(App)); /* big: keep it off the stack */
    if (!app) FATAL("Out of memory");
    app_init(app, &window, &opts);

    while (!window_should_close(&window)) {
        window_poll_events(&window);
        window.input.editor_open = app->editor.open;
        Controls controls;
        window_read_controls(&window, &controls);
        /* With the menu or the editor open, Esc closes it. */
        if (controls.quit && !app->menu.open && !app->editor.open) break;
        /* Shaders rebuilt with `cmake --build` take effect without a restart. */
        renderer_watch_shaders(&app->renderer);

        if (!app_frame(app, &controls)) {
            window_wait_events(); /* minimised: sleep until something happens */
            continue;
        }
        if (app->status_changed) {
            char title[sizeof(app->status) + 16];
            snprintf(title, sizeof(title), "engine | %s", app->status);
            window_set_title(&window, title);
            app->status_changed = false;
        }
        if (max_frames > 0 && app->frame_count >= max_frames) break;
    }

    app_shutdown(app);
    free(app);
    window_shutdown(&window);
    return EXIT_SUCCESS;
}
