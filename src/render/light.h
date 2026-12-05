#ifndef ENGINE_LIGHT_H
#define ENGINE_LIGHT_H

#include "math/vmath.h"

/*
 * Lights besides the sun (which has its own settings in Lighting and is the
 * only one that casts shadows). They follow glTF's KHR_lights_punctual:
 *
 *   point        shines in every direction from a position
 *   spot         a point light limited to a cone around `direction`
 *   directional  parallel rays along `direction`, like a second sun
 *
 * Point and spot light falls off with the square of the distance, and
 * smoothly reaches zero at `range`. Their intensity is in candela: at 1 m a
 * light of intensity 1 lights a surface facing it as brightly as a
 * directional light of intensity 1, which is the scale the sun uses too.
 */
typedef enum LightType {
    LIGHT_DIRECTIONAL,
    LIGHT_POINT,
    LIGHT_SPOT,
} LightType;

typedef struct Light {
    LightType type;
    Vec3 position;   /* point, spot */
    Vec3 direction;  /* spot, directional: the way the light travels */
    Vec3 color;      /* linear RGB */
    float intensity; /* multiplies color */
    float range;     /* point, spot: no light beyond this; 0 = where it becomes negligible */
    float inner_cone; /* spot: angle from the axis (radians) up to which it is at full strength... */
    float outer_cone; /* ...and beyond which it gives no light */
    bool no_shadow;   /* point, spot: never given a shadow map (one of many small lights) */
} Light;

#endif
