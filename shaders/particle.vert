#version 450
#extension GL_GOOGLE_include_directive : require

// GPU particles (see particles.h): six vertices per particle, two triangles
// facing the camera. No vertex buffer: gl_VertexIndex says which particle
// and which corner.

#include "scene.glsl"

struct Particle {
    vec4 position_size; // xyz; w: diameter (0 = not alive)
    vec4 velocity_age;  // xyz; w: seconds since birth
    vec4 color;         // rgb: light sent to the camera; a: opacity
    vec4 life_seed;     // x: lifetime, y: lives so far, z: rotation, w: random 0..1
};
layout(set = 2, binding = 0) readonly buffer Particles { Particle particles[]; };

layout(push_constant) uniform Draw {
    vec4 draw; // x: stretch (seconds of motion); y: 1 = smoke (noise in particle.frag)
} pc;

layout(location = 0) out vec2 v_corner;        // -1..1 across the sprite
layout(location = 1) out vec4 v_color;         // light, opacity
layout(location = 2) flat out vec2 v_noise;    // x: 1 = smoke; y: the particle's random number
layout(location = 3) out float v_softness;     // the distance over which it fades into surfaces

void main() {
    Particle particle = particles[gl_VertexIndex / 6];
    // Corners 0..3 as bits (x, y); triangles (0, 1, 2) and (1, 2, 3). Worked
    // out rather than looked up (see "Shaders on phones" in CLAUDE.md).
    uint c = uint(gl_VertexIndex) % 6u;
    uint k = c < 3u ? c : c - 2u;
    vec2 corner = vec2(float(k & 1u), float(k >> 1u)) * 2.0 - 1.0;

    float radius = 0.5 * particle.position_size.w; // 0: all six corners meet, nothing is drawn
    float angle = particle.life_seed.z;
    vec2 cs = vec2(cos(angle), sin(angle));
    vec2 offset = vec2(cs.x * corner.x - cs.y * corner.y, cs.y * corner.x + cs.x * corner.y) * radius;
    vec3 center = particle.position_size.xyz;

    // Stretched along its motion on screen, the way a camera's exposure
    // smears a spark into a streak: its velocity in camera space, ignoring
    // the part towards or away from the camera.
    vec2 motion = (mat3(scene.view) * particle.velocity_age.xyz).xy * pc.draw.x;
    float streak = length(motion);
    if (streak > 1e-4) {
        vec2 along = motion / streak;
        vec2 across = vec2(-along.y, along.x);
        // The head stays at the particle, the tail trails behind.
        offset = along * (corner.x * (radius + 0.5 * streak) - 0.5 * streak) + across * corner.y * radius;
    }

    // The camera's right and up directions in world space: the first two
    // rows of the view matrix's rotation.
    vec3 right = vec3(scene.view[0][0], scene.view[1][0], scene.view[2][0]);
    vec3 up = vec3(scene.view[0][1], scene.view[1][1], scene.view[2][1]);
    gl_Position = scene.view_proj * vec4(center + right * offset.x + up * offset.y, 1.0);

    v_corner = corner;
    v_color = particle.color;
    v_noise = vec2(pc.draw.y, particle.life_seed.w);
    v_softness = max(radius, 1e-4);
}
