#ifndef ENGINE_ENVIRONMENT_H
#define ENGINE_ENVIRONMENT_H

#include <stdbool.h>

#include "math/vmath.h"
#include "render/gpu_resources.h"

struct Renderer;

/* Cube map sizes. The skybox needs enough resolution to look sharp on
 * screen; the lighting maps are blurry by nature and can be small. */
#define ENVIRONMENT_CUBE_SIZE 1024
#define IRRADIANCE_CUBE_SIZE 32
#define PREFILTERED_CUBE_SIZE 128
#define PREFILTERED_MIP_COUNT 6 /* roughness 0, 0.2, ... 1.0 at 128, 64, ... 4 pixels */
#define BRDF_LUT_SIZE 256

/*
 * Everything image-based lighting needs from one environment. All of it is
 * baked on the GPU with compute shaders when the environment is created:
 *
 *   skybox       the environment as a cube map (with mips), drawn behind the scene
 *   irradiance   diffuse light arriving at a surface, per normal direction
 *   prefiltered  reflections blurred for increasing roughness, one per mip
 */
typedef struct Environment {
    GpuImage skybox;
    GpuImage irradiance;
    GpuImage prefiltered;
    /* For HDR panoramas: direction of the brightest pixel (usually the sun). */
    bool has_brightest_direction;
    Vec3 brightest_direction;
} Environment;

/* Procedural sky (gradient, horizon, ground, glow around the sun). */
void environment_create_sky(struct Renderer* r, Vec3 sun_direction, Environment* out);
/* Equirectangular (latitude/longitude) Radiance .hdr panorama. Returns false
 * (and logs why) on failure. */
bool environment_load_hdr(struct Renderer* r, const char* path, Environment* out);
void environment_destroy(GpuContext* ctx, Environment* env);
/* Temporary diagnostic for a black sky on one phone: reads the skybox and
 * reflection maps back at several mip levels, in three ways (through the
 * anisotropic sampler, the environment sampler, and texelFetch), and writes
 * the brightness found to `out`, for the stats overlay. Remove once solved. */
void environment_probe(struct Renderer* r, const Environment* env, char* out, size_t size);

/* The split-sum BRDF lookup table (scale and bias on F0 by NdotV and
 * roughness). Depends on nothing but the BRDF, so it is made once. */
void environment_create_brdf_lut(struct Renderer* r, GpuImage* out);

#endif
