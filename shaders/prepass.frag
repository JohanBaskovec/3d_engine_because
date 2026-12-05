#version 450
#extension GL_GOOGLE_include_directive : require

// Depth prepass: depth and normals (see prepass.glsl). Uses mesh.vert.

#include "prepass.glsl"

void main() { write_prepass(); }
