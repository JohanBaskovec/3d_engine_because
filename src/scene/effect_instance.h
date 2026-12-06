#ifndef ENGINE_EFFECT_INSTANCE_H
#define ENGINE_EFFECT_INSTANCE_H

#include <stdbool.h>
#include <stdint.h>

#include "render/renderer.h"
#include "scene/effect.h"

/*
 * An effect (effect.h) standing somewhere in a scene: a particle system per
 * emitter, with the flipbooks they show. Systems point at the instance's
 * flipbooks, so like a Pipeline it must not be copied or moved once made.
 */
typedef struct EffectInstance {
    Effect effect;
    ParticleSystem systems[EFFECT_EMITTERS_MAX];
    ParticleFlipbook flipbooks[EFFECT_EMITTERS_MAX]; /* those it made; emitters with the same one share it */
    uint32_t count;
} EffectInstance;

/* Reads and parses an effect file; logs why if it can't. */
bool effect_read_file(const char* path, Effect* out);

/* Makes the systems, at `origin`, scaled by `scale`. Picture flipbooks are
 * found next to `effect_path` (the file the effect came from). */
void effect_instance_create(Renderer* r, const Effect* effect, const char* effect_path, Vec3 origin, float scale,
                            EffectInstance* out);
/* Moves it (between frames): new particles are born there, the ones in the
 * air carry on. */
void effect_instance_move(EffectInstance* instance, Vec3 origin, float scale);
void effect_instance_draw(Renderer* r, EffectInstance* instance);
/* Only once the GPU is done with it. */
void effect_instance_destroy(Renderer* r, EffectInstance* instance);

#endif
