#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "math/vmath.h"
#include "platform/window.h"
#include "render/mesh.h"
#include "render/renderer.h"

typedef struct Options {
    bool validation;
    long max_frames; /* 0 = run until the window closes */
} Options;

static void print_usage(const char* exe) {
    printf("Usage: %s [--validation | --no-validation] [--frames N]\n"
           "  --validation      enable Vulkan validation layers (default in Debug builds)\n"
           "  --no-validation   disable them\n"
           "  --frames N        exit after N frames (useful for smoke tests)\n",
           exe);
}

static Options parse_options(int argc, char** argv) {
    Options opts = {
#ifdef NDEBUG
        .validation = false,
#else
        .validation = true,
#endif
        .max_frames = 0,
    };
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--validation") == 0) {
            opts.validation = true;
        } else if (strcmp(argv[i], "--no-validation") == 0) {
            opts.validation = false;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            opts.max_frames = strtol(argv[++i], NULL, 10);
        } else {
            print_usage(argv[0]);
            exit(strcmp(argv[i], "--help") == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
        }
    }
    return opts;
}

int main(int argc, char** argv) {
    Options opts = parse_options(argc, argv);

    Window window;
    window_init(&window, "engine", 1280, 720);

    Renderer renderer;
    renderer_init(&renderer, &window, opts.validation);

    Mesh cube;
    mesh_create_cube(&renderer.ctx, &cube);

    Camera camera = {
        .position = vec3(0.0f, 1.2f, 3.0f),
        .target = vec3(0.0f, 0.0f, 0.0f),
        .up = vec3(0.0f, 1.0f, 0.0f),
        .fov_y_radians = vm_radians(60.0f),
        .near_z = 0.1f,
        .far_z = 100.0f,
    };
    DirectionalLight sun = {
        .direction = vec3(0.5f, 1.0f, 0.7f),
        .color = vec3(1.0f, 0.97f, 0.9f),
        .intensity = 1.0f,
        .ambient = vec3(0.12f, 0.12f, 0.15f),
    };

    double start_time = window_time();
    double fps_timer = start_time;
    long frame_count = 0, fps_frames = 0;

    while (!window_should_close(&window)) {
        window_poll_events();
        if (window_key_down(&window, GLFW_KEY_ESCAPE)) break;

        double now = window_time();
        float t = (float)(now - start_time);

        if (!renderer_begin_frame(&renderer, &camera, &sun)) {
            window_wait_events(); /* minimised: sleep until something happens */
            continue;
        }
        Mat4 model = mat4_mul(mat4_rotate(vec3(0.0f, 1.0f, 0.0f), t * 0.8f),
                              mat4_rotate(vec3(1.0f, 0.0f, 0.3f), t * 0.5f));
        renderer_draw_mesh(&renderer, &cube, model);
        renderer_end_frame(&renderer);

        ++frame_count;
        ++fps_frames;
        if (now - fps_timer >= 1.0) {
            char title[64];
            snprintf(title, sizeof(title), "engine | %.0f fps", fps_frames / (now - fps_timer));
            glfwSetWindowTitle(window.handle, title);
            fps_timer = now;
            fps_frames = 0;
        }
        if (opts.max_frames > 0 && frame_count >= opts.max_frames) break;
    }

    vkDeviceWaitIdle(renderer.ctx.device);
    mesh_destroy(&renderer.ctx, &cube);
    renderer_shutdown(&renderer);
    window_shutdown(&window);
    LOG_INFO("Rendered %ld frames", frame_count);
    return EXIT_SUCCESS;
}
