#version 450
#extension GL_GOOGLE_include_directive : require

// Surfaces that let light through (glass, water), in the transmission pass
// (see transmission.h): mesh.glsl with TRANSMISSION defined.

#define TRANSMISSION
#include "mesh.glsl"
