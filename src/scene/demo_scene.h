#ifndef ENGINE_DEMO_SCENE_H
#define ENGINE_DEMO_SCENE_H

#include "render/model.h"
#include "render/renderer.h"

/*
 * The built-in demo scene, shown when no model is loaded: a tiled floor,
 * spinning textured cubes, a grid of spheres showing how metallic and
 * roughness change a material, tinted glass panes that overlap each other
 * (blended, so drawn back to front), four coloured point lights circling the
 * centre cube, a spot light sweeping the floor, smoke rising where the spot
 * light passes, and sparks thrown off the orange light, bouncing on the
 * floor (GPU particles, see particles.h).
 */
#define DEMO_POINT_LIGHTS 4
#define DEMO_LIGHTS (DEMO_POINT_LIGHTS + 1)

typedef struct DemoScene {
    Model floor;
    Model cube;
    Model spheres;
    Model glass;
    Model bulbs[DEMO_LIGHTS]; /* a small glowing sphere at each light */
    ParticleSystem smoke, sparks;
} DemoScene;

void demo_scene_create(Renderer* r, DemoScene* scene);
/* Queues the scene as it is `t` seconds in (the particles move on by the
 * time since the last frame). */
void demo_scene_draw(Renderer* r, DemoScene* scene, float t);
void demo_scene_destroy(Renderer* r, DemoScene* scene);

/* The demo's smoke, rising from `position`, `scale` times as big (and fast). */
ParticleEmitter demo_smoke_emitter(Vec3 position, float scale);

/* A 40 m floor of grey checker tiles (also put under models with --floor). */
void demo_create_floor(Renderer* r, Model* out);

#endif
