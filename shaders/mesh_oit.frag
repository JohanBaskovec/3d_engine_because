#version 450
#extension GL_GOOGLE_include_directive : require

// Transparent surfaces, into weighted blended OIT's targets (see oit.h):
// mesh.glsl with OIT defined.

#define OIT
#include "mesh.glsl"
