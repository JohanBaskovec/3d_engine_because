#ifndef ENGINE_EFFECT_H
#define ENGINE_EFFECT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "render/particles.h"

/*
 * Effects as data: a text file of particle emitters, so a campfire or a
 * fountain is tuned by editing numbers, without recompiling (the engine
 * reloads the file when it changes). Each `[emitter]` starts an emitter
 * with particle_emitter_default's values; the lines after it change them:
 *
 *   # a comment
 *   [emitter]
 *   count = 300
 *   position = 0 0.2 0          # relative to where the effect is placed
 *   velocity = 0 1.5 0
 *   life = 0.6 1.2              # shortest and longest
 *   size = 0.5 0.2              # at birth and at death
 *   color_start = 1 1 1 1
 *   emissive = 8
 *   flipbook = fire             # built in (smoke, fire), or: flipbook = sheet.png 8 8
 *   flipbook_fps = 0            # 0: all the frames over each particle's life
 *
 * Keys: position, radius, velocity, spread, acceleration, drag, life, size,
 * color_start, color_end, emissive, bounce, anisotropy, spin, stretch,
 * count, flipbook, flipbook_fps (see ParticleEmitter). Numbers are in metres,
 * seconds and radians, and the whole effect is scaled where it's placed.
 */

#define EFFECT_EMITTERS_MAX 8
#define EFFECT_NAME_MAX 256

typedef struct EffectEmitter {
    ParticleEmitter emitter;         /* its flipbook pointer is left NULL: see `flipbook` */
    char flipbook[EFFECT_NAME_MAX];  /* "" (none), "smoke", "fire", or a picture's path */
    uint32_t columns, rows;          /* a picture's frames */
} EffectEmitter;

typedef struct Effect {
    EffectEmitter emitters[EFFECT_EMITTERS_MAX];
    uint32_t count;
} Effect;

/* Reads an effect from its text. False, with what's wrong and on which line
 * in `error`, if it can't. */
bool effect_parse(const char* text, Effect* out, char* error, size_t error_size);

/* The emitter scaled by `scale` about the effect's origin, which is moved to
 * `origin`: positions, sizes, speeds and accelerations scale; times don't. */
ParticleEmitter effect_place(const EffectEmitter* e, float x, float y, float z, float scale);

#endif
