#include "render/adaptive_resolution.h"

#include <math.h>

#define CALM_NEEDED 3     /* measurements in a row before a step up */
#define UP_HEADROOM 0.85f /* a step up must be predicted to take at most this much of the target */
#define DOWN_AIM 0.95f    /* going down, aim this far under the target */

static uint32_t round_to_step(float percent) {
    uint32_t steps = (uint32_t)(percent / (float)ADAPTIVE_STEP_PERCENT + 0.5f);
    return steps * ADAPTIVE_STEP_PERCENT;
}

void adaptive_resolution_reset(AdaptiveResolution* a, float target_ms, float max_scale) {
    uint32_t max_percent = round_to_step(max_scale * 100.0f);
    if (max_percent < 25) max_percent = 25;
    if (max_percent > 100) max_percent = 100;
    uint32_t min_percent = round_to_step((float)max_percent * 0.5f);
    if (min_percent < 25) min_percent = 25;
    *a = (AdaptiveResolution){
        .target_ms = target_ms > 0.0f ? target_ms : 0.0f,
        .percent = max_percent,
        .max_percent = max_percent,
        .min_percent = min_percent,
        .skip = 2, /* the first seconds have the start-up (or the preset change) in them */
    };
}

float adaptive_resolution_scale(const AdaptiveResolution* a) { return (float)a->percent / 100.0f; }

float adaptive_resolution_update(AdaptiveResolution* a, float gpu_ms) {
    if (a->target_ms <= 0.0f || !(gpu_ms > 0.0f)) return adaptive_resolution_scale(a);
    if (a->skip > 0) {
        --a->skip;
        return adaptive_resolution_scale(a);
    }
    float scale = (float)a->percent;
    if (a->down_from_percent) {
        /* Judge the last step down: what it saved against the prediction. */
        float before = (float)a->down_from_percent;
        float predicted_saving = a->down_from_ms * (1.0f - (scale * scale) / (before * before));
        if (a->down_from_ms - gpu_ms < predicted_saving / 3.0f) a->stuck_ms = gpu_ms;
        a->down_from_percent = 0;
    }
    if (a->stuck_ms > 0.0f && (gpu_ms <= a->target_ms || gpu_ms > 1.25f * a->stuck_ms)) a->stuck_ms = 0.0f;
    if (gpu_ms > a->target_ms) {
        if (a->stuck_ms > 0.0f) {
            a->calm = 0;
            return adaptive_resolution_scale(a);
        }
        /* Time goes with the pixel count, the scale squared. Not all of it
         * does (shadow maps don't), so this lands a little high: the next
         * measurement then takes another step. */
        float fit = scale * sqrtf(DOWN_AIM * a->target_ms / gpu_ms);
        /* Rounded down: aiming under the target, that is always at least a
         * step below the current scale. */
        uint32_t percent = (uint32_t)(fit / (float)ADAPTIVE_STEP_PERCENT) * ADAPTIVE_STEP_PERCENT;
        if (percent < a->min_percent) percent = a->min_percent;
        a->calm = 0;
        if (percent != a->percent) {
            a->down_from_ms = gpu_ms;
            a->down_from_percent = a->percent;
            a->percent = percent;
            a->skip = 1;
        }
        return adaptive_resolution_scale(a);
    }
    if (a->percent >= a->max_percent) {
        a->calm = 0;
        return adaptive_resolution_scale(a);
    }
    float up = scale + (float)ADAPTIVE_STEP_PERCENT;
    float predicted = gpu_ms * (up * up) / (scale * scale);
    if (predicted > UP_HEADROOM * a->target_ms) {
        a->calm = 0;
    } else if (++a->calm >= CALM_NEEDED) {
        a->percent += ADAPTIVE_STEP_PERCENT;
        a->calm = 0;
        a->skip = 1;
    }
    return adaptive_resolution_scale(a);
}
