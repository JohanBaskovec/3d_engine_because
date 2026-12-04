#version 450

// Volumetric fog, step 3 (see fog.h): drawn over the picture with
// premultiplied blending, out.rgb + behind * (1 - out.a), which with
// out.a = 1 - transmittance is behind * transmittance + scattered light.

layout(set = 0, binding = 0) uniform sampler2D fog; // rgb: scattered light; a: transmittance

layout(location = 0) out vec4 out_color;

void main() {
    vec4 f = texelFetch(fog, ivec2(gl_FragCoord.xy), 0);
    out_color = vec4(f.rgb, 1.0 - f.a);
}
