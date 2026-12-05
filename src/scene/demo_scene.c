#include "scene/demo_scene.h"

#include "render/geometry.h"

static const Vec3 k_demo_light_colors[DEMO_LIGHTS] = {
    {1.0f, 0.55f, 0.2f}, {0.2f, 0.7f, 1.0f}, {1.0f, 0.25f, 0.7f}, {0.4f, 1.0f, 0.3f}, {1.0f, 0.95f, 0.85f},
};

#define SPHERE_COLUMNS 7

/* A 40 m floor of grey checker tiles with bevelled edges from a normal map. */
void demo_create_floor(Renderer* r, Model* out) {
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

ParticleEmitter demo_smoke_emitter(Vec3 position, float scale) {
    /* Grey puffs drifting in a light breeze, growing and fading as they rise. */
    ParticleEmitter smoke = particle_emitter_default();
    smoke.position = position;
    smoke.radius = 0.25f * scale;
    smoke.velocity = vec3_scale(vec3(0.1f, 0.7f, 0.05f), scale);
    smoke.spread = 0.25f * scale;
    smoke.acceleration = vec3_scale(vec3(0.12f, 0.08f, 0.0f), scale);
    smoke.drag = 0.4f;
    smoke.life_min = 5.0f;
    smoke.life_max = 7.0f;
    smoke.size_start = 0.5f * scale;
    smoke.size_end = 2.4f * scale;
    smoke.color_start = vec4(0.5f, 0.5f, 0.52f, 0.35f);
    smoke.color_end = vec4(0.65f, 0.65f, 0.67f, 0.0f);
    smoke.count = 400;
    return smoke;
}

void demo_scene_create(Renderer* r, DemoScene* scene) {
    ModelBuilder b;
    demo_create_floor(r, &scene->floor);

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

    /* Smoke from a vent in the floor, on the circle the spot light sweeps:
     * lit by the sun (and shadowed by the cubes), by the coloured lights,
     * and brightly whenever the spot passes. */
    ParticleEmitter smoke = demo_smoke_emitter(vec3(3.5f, 0.15f, -3.5f), 1.0f);
    renderer_create_particles(r, &smoke, &scene->smoke);

    /* Sparks: tiny, glowing, falling under gravity and bouncing on the floor
     * (screen-space collisions), stretched into streaks by their speed. The
     * emitter follows the orange light (see demo_scene_draw). */
    ParticleEmitter sparks = particle_emitter_default();
    sparks.radius = 0.05f;
    sparks.spread = 1.8f;
    sparks.acceleration = vec3(0.0f, -9.8f, 0.0f);
    sparks.drag = 0.3f;
    sparks.life_min = 1.2f;
    sparks.life_max = 2.2f;
    sparks.size_start = 0.04f;
    sparks.size_end = 0.02f;
    sparks.color_start = vec4(1.0f, 0.42f, 0.1f, 1.0f);
    sparks.color_end = vec4(1.0f, 0.15f, 0.02f, 0.0f);
    sparks.emissive = 6.0f;
    sparks.bounce = 0.45f;
    sparks.spin = 0.0f;
    sparks.stretch = 0.04f;
    sparks.count = 600;
    renderer_create_particles(r, &sparks, &scene->sparks);
}

void demo_scene_draw(Renderer* r, DemoScene* scene, float t) {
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
            if (i == 0) {
                /* Sparks fly off it, carried along by its own motion (the
                 * derivative of its position: a turns at -0.5 rad/s) and
                 * thrown upwards. */
                float speed = 2.3f * 0.5f;
                scene->sparks.emitter.position = light.position;
                scene->sparks.emitter.velocity = vec3(speed * sinf(a), 1.5f, -speed * cosf(a));
            }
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
    renderer_draw_particles(r, &scene->smoke);
    renderer_draw_particles(r, &scene->sparks);
}

void demo_scene_destroy(Renderer* r, DemoScene* scene) {
    model_destroy(r, &scene->floor);
    model_destroy(r, &scene->cube);
    model_destroy(r, &scene->spheres);
    model_destroy(r, &scene->glass);
    for (int i = 0; i < DEMO_LIGHTS; ++i) model_destroy(r, &scene->bulbs[i]);
    renderer_destroy_particles(r, &scene->smoke);
    renderer_destroy_particles(r, &scene->sparks);
}
