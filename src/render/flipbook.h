#ifndef ENGINE_FLIPBOOK_H
#define ENGINE_FLIPBOOK_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Flipbooks the engine draws itself, on the CPU, so effects need no picture
 * files: a grid of frames (see ParticleFlipbook in particles.h), each a
 * moment of a particle's life.
 *
 *   smoke  a puff that grows and billows, lit from above (darker
 *          underneath), grey: the particle's colour tints it
 *   fire   a flame that flickers upwards and dies down, its colour running
 *          from yellow-white at the core through orange to red at the edge
 *
 * Both come from value noise in three dimensions, the third being time: a
 * frame and the next are close slices of the same noise, so the animation is
 * smooth, and the shapes are carved out of it.
 */

typedef enum FlipbookKind {
    FLIPBOOK_NONE,
    FLIPBOOK_SMOKE,
    FLIPBOOK_FIRE,
} FlipbookKind;

#define FLIPBOOK_FRAME_SIZE 64 /* pixels */
#define FLIPBOOK_COLUMNS 8
#define FLIPBOOK_ROWS 8

/* "smoke" or "fire"; FLIPBOOK_NONE for anything else. */
FlipbookKind flipbook_kind_from_name(const char* name);

/* RGBA8 pixels (sRGB colour, linear alpha) of FLIPBOOK_COLUMNS x
 * FLIPBOOK_ROWS frames of FLIPBOOK_FRAME_SIZE, row by row from the top;
 * malloc'd, for the caller to free. NULL for FLIPBOOK_NONE. */
uint8_t* flipbook_make(FlipbookKind kind, uint32_t* width, uint32_t* height);

#endif
