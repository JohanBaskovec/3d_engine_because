#version 450
#extension GL_GOOGLE_include_directive : require

// Baking light probes (see probes.h): what a probe sees, lit by the sun and
// by the previous round of probes. All of it is in mesh.glsl.

#define PROBE
#include "mesh.glsl"
