#ifndef ENGINE_DEMO_SCENE_H
#define ENGINE_DEMO_SCENE_H

#include "render/model.h"
#include "render/renderer.h"

/*
 * The built-in demo scene, shown when no model is loaded: a tiled floor,
 * spinning textured cubes, a grid of spheres showing how metallic and
 * roughness change a material, tinted glass panes that overlap each other
 * (blended, so drawn back to front), four coloured point lights circling the
 * centre cube and a spot light sweeping the floor.
 */
#define DEMO_POINT_LIGHTS 4
#define DEMO_LIGHTS (DEMO_POINT_LIGHTS + 1)

typedef struct DemoScene {
    Model floor;
    Model cube;
    Model spheres;
    Model glass;
    Model bulbs[DEMO_LIGHTS]; /* a small glowing sphere at each light */
} DemoScene;

void demo_scene_create(Renderer* r, DemoScene* scene);
/* Queues the scene as it is `t` seconds in. */
void demo_scene_draw(Renderer* r, const DemoScene* scene, float t);
void demo_scene_destroy(Renderer* r, DemoScene* scene);

/* A 40 m floor of grey checker tiles (also put under models with --floor). */
void demo_create_floor(Renderer* r, Model* out);

#endif
