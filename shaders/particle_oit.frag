#version 450
#extension GL_GOOGLE_include_directive : require

// GPU particles, into weighted blended OIT's targets (see oit.h):
// particle.glsl with OIT defined.

#define OIT
#include "particle.glsl"
