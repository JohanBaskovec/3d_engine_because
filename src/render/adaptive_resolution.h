#ifndef ENGINE_ADAPTIVE_RESOLUTION_H
#define ENGINE_ADAPTIVE_RESOLUTION_H

#include <stdint.h>

/*
 * Adaptive resolution: lowers the render scale when the GPU takes longer
 * than a target time per frame, and raises it again when there's room. Most
 * of a frame's GPU time is per pixel (lighting, SSAO, post-processing), and
 * the number of pixels goes with the square of the scale, so going from 1 to
 * 0.8 takes away about a third of that work.
 *
 * It is fed the GPU time averaged over about a second, and moves in steps
 * of 5%: changing the scale recreates the screen-sized targets, which stalls
 * the GPU for a frame, so it must change rarely. Hence:
 * - going down, it jumps straight to the step the measurement says fits;
 * - going up, one step at a time, and only once three measurements in a row
 *   predict that the step up would still leave 15% to spare, so it doesn't
 *   go up and straight back down;
 * - the measurement after a change is skipped (its frames are a mix of both
 *   scales, and one of them waited for the GPU);
 * - if a step down saved less than a third of what it was predicted to, the
 *   time isn't going into pixels (a scene with lots of shadow-casting
 *   geometry, say, or a CPU-bound software renderer): it stops going down,
 *   rather than blur the picture for nothing, until the time falls under the
 *   target or grows by a quarter.
 * It never goes above the scale it started from (the preset's, or the one
 * asked for), nor below half of it.
 *
 * CPU-side only, so it is unit-tested (tests/animation_test.c).
 */

typedef struct AdaptiveResolution {
    float target_ms;    /* GPU time a frame may take; 0 = off */
    uint32_t percent;   /* the render scale, in percent, a multiple of the step */
    uint32_t max_percent, min_percent;
    uint32_t calm;      /* measurements in a row with room for a step up */
    uint32_t skip;      /* measurements left to ignore */
    float down_from_ms; /* the measurement that made the last step down... */
    uint32_t down_from_percent; /* ...from this scale (0 once judged) */
    float stuck_ms;     /* > 0: steps down stopped paying off at this time */
} AdaptiveResolution;

#define ADAPTIVE_STEP_PERCENT 5u

/* Starts over at `max_scale` (0.25 to 1), aiming for `target_ms` (0 = off). */
void adaptive_resolution_reset(AdaptiveResolution* a, float target_ms, float max_scale);
/* Takes a measurement of the GPU's time per frame, in milliseconds, and
 * returns the render scale to use from now on. */
float adaptive_resolution_update(AdaptiveResolution* a, float gpu_ms);
float adaptive_resolution_scale(const AdaptiveResolution* a);

#endif
