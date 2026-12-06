#ifndef ENGINE_PARTICLES_H
#define ENGINE_PARTICLES_H

#include <stdbool.h>
#include <stdint.h>

#include "math/vmath.h"
#include "render/gpu_resources.h"
#include "render/pipeline.h"

/*
 * GPU particles: smoke, sparks, dust. Thousands of small things that are
 * born, move, fade and die, too many to update one by one on the CPU and
 * send over every frame. They live in a storage buffer on the GPU instead,
 * and never leave it:
 *
 *   particles.comp   once a frame, after the depth prepass, one thread per
 *                    particle: brings it to life when its turn comes, moves
 *                    it (its velocity, a constant acceleration such as
 *                    gravity, air drag), bounces it off whatever the depth
 *                    buffer shows, and lights it, at its centre, the way the
 *                    fog lights a step of its march (volume_light.glsl): the
 *                    sun through its shadow map, the lights through theirs,
 *                    the sky or the light probes. The colour it ends up with
 *                    is stored with it, so drawing it costs nothing more.
 *   particle.vert    six vertices per particle, two triangles facing the
 *                    camera (a billboard), built from gl_VertexIndex alone:
 *                    no vertex buffer. Fast sparks are stretched along their
 *                    motion. A particle that isn't alive has size 0, so its
 *                    triangles cover nothing.
 *   particle.frag    a soft disc (smoke adds a little noise), or a frame of
 *                    a flipbook (below), faded where it
 *                    gets close to the surface behind it ("soft particles":
 *                    otherwise a sprite cutting into the floor shows a hard
 *                    line), then into weighted blended OIT's targets
 *                    (particle_oit.frag, see oit.h), where the order they're
 *                    drawn in doesn't matter: no sorting. On the low preset
 *                    (no OIT) they are blended over the picture unsorted,
 *                    which is wrong where they overlap, but cheap.
 *
 * Each particle has a lifetime; when it ends, the particle starts again at
 * the emitter with new random numbers (a hash of its index and how many
 * lives it has had). Their first births are spread over a lifetime, so a
 * system emits count / (average lifetime) particles a second from the start.
 *
 * Flipbooks: a sprite sheet, a grid of frames drawn the way an animated
 * cartoon is, read left to right and top to bottom: a puff of smoke
 * billowing out, a flame flickering. Each particle shows one frame, worked
 * out in particle.vert from its age (all the frames over its life, or at a
 * rate, starting on a random frame), and blends with the next frame by how
 * far it is between them, so a few frames play smoothly. The texture's
 * colour tints the particle's (its light, or its glow); its alpha is the
 * shape. The engine makes two itself (flipbook.c: smoke and fire), and
 * effect files can name a picture.
 *
 * Collisions are screen-space: a particle that moves behind the surface the
 * depth buffer shows at its position, by less than a small thickness, has
 * hit it, and bounces off along the prepass's normal. It costs two texel
 * reads, but only works for what is on screen: off screen, or behind
 * something else, particles fall through.
 */
#define PARTICLE_SYSTEMS_MAX 16
#define PARTICLE_COUNT_MAX 65536 /* per system */

/* Matches `Particle` in particles.comp and particle.vert (std430). */
typedef struct GpuParticle {
    Vec4 position_size; /* xyz; w: diameter (0 = not alive) */
    Vec4 velocity_age;  /* xyz; w: seconds since birth (< 0: not born yet) */
    Vec4 color;         /* rgb: light it sends to the camera (linear HDR); a: opacity */
    Vec4 life_seed;     /* x: lifetime (0 = never born), y: lives so far, z: rotation, w: random 0..1 */
} GpuParticle;

/* A sprite sheet on the GPU: `columns` x `rows` frames. */
typedef struct ParticleFlipbook {
    GpuImage image;
    uint32_t columns, rows;
} ParticleFlipbook;

/* Where and how a system's particles are born and behave. Units are those
 * of the scene (metres), seconds and radians. */
typedef struct ParticleEmitter {
    Vec3 position;       /* born anywhere in a ball of `radius` around it */
    float radius;
    Vec3 velocity;       /* at birth... */
    float spread;        /* ...plus up to this much speed in a random direction */
    Vec3 acceleration;   /* constant: gravity (0, -9.8, 0), or warm smoke rising */
    float drag;          /* fraction of the velocity the air takes away per second */
    float life_min, life_max;   /* seconds */
    float size_start, size_end; /* diameter, from birth to death */
    Vec4 color_start, color_end; /* rgb: how much light it reflects (lit) or its glow; a: opacity */
    float emissive;      /* 0: lit by the scene; > 0: glows with color * emissive, unlit */
    float bounce;        /* < 0: no collisions; else the fraction of its speed it bounces back with */
    float anisotropy;    /* lit: how much light carries on forwards, -1..1 (see volume_light.glsl) */
    float spin;          /* radians per second, alternately one way and the other */
    float stretch;       /* seconds of motion a sprite is stretched over (0 = round) */
    uint32_t count;      /* particles, at most PARTICLE_COUNT_MAX */
    const ParticleFlipbook* flipbook; /* NULL: a soft disc. Like count, fixed once the system exists */
    float flipbook_fps;  /* frames a second, from a random one; 0: all of them over each particle's life */
} ParticleEmitter;

/* A ready-to-fill emitter: a puff of grey smoke at the origin. */
static inline ParticleEmitter particle_emitter_default(void) {
    return (ParticleEmitter){
        .radius = 0.2f,
        .velocity = {0.0f, 0.6f, 0.0f},
        .spread = 0.3f,
        .acceleration = {0.0f, 0.15f, 0.0f},
        .drag = 0.3f,
        .life_min = 4.0f,
        .life_max = 6.0f,
        .size_start = 0.4f,
        .size_end = 1.6f,
        .color_start = {0.55f, 0.55f, 0.55f, 0.5f},
        .color_end = {0.6f, 0.6f, 0.6f, 0.0f},
        .bounce = -1.0f,
        .anisotropy = 0.3f,
        .spin = 0.4f,
        .count = 512,
    };
}

typedef struct ParticleSystem {
    ParticleEmitter emitter; /* may change between frames, except `count` */
    GpuBuffer buffer;        /* `count` GpuParticles, device local */
    VkDescriptorSet set;
    uint32_t count;
    uint32_t steps;          /* simulation steps so far */
} ParticleSystem;

/* What every system shares. */
typedef struct Particles {
    VkDescriptorSetLayout screen_layout; /* set 1: depth, normals */
    VkDescriptorSetLayout system_layout; /* set 2: one system's particles and its flipbook */
    VkSampler flipbook_sampler;
    ParticleFlipbook blank;              /* one white texel: what a system without a flipbook binds */
    VkDescriptorPool pool;               /* the screen set, and one set per system */
    VkDescriptorSet screen_set;
    Pipeline simulate_pipeline;
    Pipeline oit_pipeline, blend_pipeline;
    uint32_t system_count;
} Particles;

void particles_create(GpuContext* ctx, VkDescriptorSetLayout scene_set_layout, Particles* out);
void particles_destroy(GpuContext* ctx, Particles* p);
/* The drawing pipelines: into the OIT targets, or blended in the lighting pass. */
void particles_create_pipelines(GpuContext* ctx, Particles* p, VkDescriptorSetLayout scene_set_layout,
                                VkRenderPass oit_pass, VkRenderPass lighting_pass);
void particles_destroy_pipelines(GpuContext* ctx, Particles* p);
/* Points the screen set at the depth buffer and the prepass normals (both
 * in their read-only layouts); `sampler` must filter with nearest. */
void particles_resize(GpuContext* ctx, Particles* p, VkImageView depth_view, VkImageView normal_view,
                      VkSampler sampler);

/* A flipbook from RGBA8 pixels (sRGB colour, linear alpha), width x height,
 * cut into columns x rows frames. Not during a frame. */
void particle_flipbook_create(GpuContext* ctx, const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t columns,
                              uint32_t rows, ParticleFlipbook* out);
void particle_flipbook_destroy(GpuContext* ctx, ParticleFlipbook* flipbook);

/* Not during a frame: waits for nothing, so destroy only once the GPU is idle. */
void particle_system_create(GpuContext* ctx, Particles* p, const ParticleEmitter* emitter, ParticleSystem* out);
void particle_system_destroy(GpuContext* ctx, Particles* p, ParticleSystem* system);

/* Moves the systems on by `dt` seconds (compute; expects depth and normals
 * readable by compute shaders). `density` (0..1) simulates and draws only
 * that fraction of each system's particles. */
void particles_simulate(Particles* p, VkCommandBuffer cmd, VkDescriptorSet scene_set, ParticleSystem* const* systems,
                        uint32_t count, float dt, float density);
/* Draws them, inside the OIT accumulation pass (`oit`) or the lighting pass. */
void particles_draw(Particles* p, VkCommandBuffer cmd, VkDescriptorSet scene_set, ParticleSystem* const* systems,
                    uint32_t count, bool oit, float density);

#endif
