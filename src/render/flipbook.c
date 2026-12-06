#include "render/flipbook.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"

FlipbookKind flipbook_kind_from_name(const char* name) {
    if (strcmp(name, "smoke") == 0) return FLIPBOOK_SMOKE;
    if (strcmp(name, "fire") == 0) return FLIPBOOK_FIRE;
    return FLIPBOOK_NONE;
}

/* Value noise: a random number at each corner of a grid (an integer hash),
 * blended smoothly in between. */
static float lattice(int32_t x, int32_t y, int32_t z) {
    uint32_t h = (uint32_t)x * 0x8DA6B343u ^ (uint32_t)y * 0xD8163841u ^ (uint32_t)z * 0xCB1AB31Fu;
    h = (h ^ (h >> 15)) * 0x2C1B3C6Du;
    h ^= h >> 12;
    return (float)(h & 0xFFFFu) / 65535.0f;
}

static float smooth(float t) { return t * t * (3.0f - 2.0f * t); }
static float mixf(float a, float b, float t) { return a + (b - a) * t; }

static float value_noise(float x, float y, float z) {
    float fx = floorf(x), fy = floorf(y), fz = floorf(z);
    int32_t ix = (int32_t)fx, iy = (int32_t)fy, iz = (int32_t)fz;
    float tx = smooth(x - fx), ty = smooth(y - fy), tz = smooth(z - fz);
    float c[2];
    for (int k = 0; k < 2; ++k) {
        float a = mixf(lattice(ix, iy, iz + k), lattice(ix + 1, iy, iz + k), tx);
        float b = mixf(lattice(ix, iy + 1, iz + k), lattice(ix + 1, iy + 1, iz + k), tx);
        c[k] = mixf(a, b, ty);
    }
    return mixf(c[0], c[1], tz);
}

/* Four octaves, each twice as fine and half as strong: billows within
 * billows. 0..1, mostly around the middle. */
static float fbm(float x, float y, float z) {
    float v = 0.0f, weight = 0.5f, total = 0.0f;
    for (int octave = 0; octave < 4; ++octave) {
        v += weight * value_noise(x, y, z);
        total += weight;
        x = 2.0f * x + 17.3f;
        y = 2.0f * y + 5.1f;
        z = 2.0f * z + 3.7f;
        weight *= 0.5f;
    }
    return v / total;
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static float smoothstepf(float e0, float e1, float v) { return smooth(clampf((v - e0) / (e1 - e0), 0.0f, 1.0f)); }

/* Linear 0..1 to an sRGB-encoded byte (the texture is read as sRGB). */
static uint8_t to_srgb(float linear) {
    linear = clampf(linear, 0.0f, 1.0f);
    float s = linear <= 0.0031308f ? 12.92f * linear : 1.055f * powf(linear, 1.0f / 2.4f) - 0.055f;
    return (uint8_t)(255.0f * s + 0.5f);
}

/* A puff at time t (0: born, 1: dying), at p (-1..1, y up). */
static void smoke_texel(float t, float px, float py, float* rgb, float* alpha) {
    float r = sqrtf(px * px + py * py);
    /* It grows, and its billows slow and spread as it does. */
    float scale = 2.2f - 0.6f * t;
    float n = fbm(px * scale + 3.0f, py * scale + 7.0f, 1.5f * t);
    float radius = 0.55f + 0.3f * t;
    float edge = (radius * (0.7f + 0.6f * n) - r) / radius;
    /* Thin at the rim, thickest in the middle, with clumps and gaps. */
    float density = smoothstepf(0.0f, 0.7f, edge) * (0.3f + 0.7f * n);
    /* Never reaching the frame's border, where it would be cut off. */
    density *= 1.0f - smoothstepf(0.85f, 0.98f, r);
    /* Lit from above: brighter on top, and in the bulges. */
    float light = clampf(0.55f + 0.3f * py + 0.5f * (n - 0.5f), 0.0f, 1.0f);
    float shade = 0.45f + 0.55f * light;
    rgb[0] = rgb[1] = rgb[2] = shade;
    *alpha = density;
}

/* A flame at time t (0: lit, 1: dying), at p (-1..1, y up). */
static void fire_texel(float t, float px, float py, float* rgb, float* alpha) {
    float h = 0.5f * (py + 1.0f); /* 0 at the bottom, 1 at the top */
    /* Noise rising through the flame: tongues that lick upwards. */
    float n = fbm(px * 3.0f, py * 2.5f - 4.0f * t, 2.0f * t);
    /* A teardrop, widest near the bottom, shrinking as it dies. */
    float width = 0.55f * powf(fmaxf(1.0f - h, 0.0f), 0.8f) * (1.0f - 0.45f * t) + 1e-3f;
    float edge = fabsf(px) / width + 0.9f * (n - 0.5f) + 0.25f * h;
    float core = clampf(1.0f - edge, 0.0f, 1.0f) * smoothstepf(0.02f, 0.18f, h);
    core *= 1.0f - smoothstepf(0.85f, 0.98f, fmaxf(fabsf(px), fabsf(py)));
    float heat = core * (1.0f - 0.5f * t);
    /* Black body, roughly: red, then orange, then yellow-white as it heats. */
    float red[3] = {0.9f, 0.12f, 0.02f}, orange[3] = {1.0f, 0.45f, 0.05f}, white[3] = {1.0f, 0.9f, 0.55f};
    for (int k = 0; k < 3; ++k) {
        rgb[k] = heat < 0.5f ? mixf(red[k], orange[k], heat * 2.0f) : mixf(orange[k], white[k], heat * 2.0f - 1.0f);
    }
    *alpha = smoothstepf(0.0f, 0.5f, core);
}

uint8_t* flipbook_make(FlipbookKind kind, uint32_t* width, uint32_t* height) {
    if (kind == FLIPBOOK_NONE) return NULL;
    uint32_t w = FLIPBOOK_COLUMNS * FLIPBOOK_FRAME_SIZE, h = FLIPBOOK_ROWS * FLIPBOOK_FRAME_SIZE;
    uint8_t* pixels = malloc((size_t)w * h * 4);
    if (!pixels) FATAL("Out of memory");
    const uint32_t frames = FLIPBOOK_COLUMNS * FLIPBOOK_ROWS;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t frame = (y / FLIPBOOK_FRAME_SIZE) * FLIPBOOK_COLUMNS + x / FLIPBOOK_FRAME_SIZE;
            float t = (float)frame / (float)(frames - 1);
            /* -1..1 across the frame, y up (rows go down). */
            float px = ((float)(x % FLIPBOOK_FRAME_SIZE) + 0.5f) / FLIPBOOK_FRAME_SIZE * 2.0f - 1.0f;
            float py = 1.0f - ((float)(y % FLIPBOOK_FRAME_SIZE) + 0.5f) / FLIPBOOK_FRAME_SIZE * 2.0f;
            float rgb[3], alpha;
            if (kind == FLIPBOOK_SMOKE) smoke_texel(t, px, py, rgb, &alpha);
            else fire_texel(t, px, py, rgb, &alpha);
            uint8_t* out = pixels + ((size_t)y * w + x) * 4;
            out[0] = to_srgb(rgb[0]);
            out[1] = to_srgb(rgb[1]);
            out[2] = to_srgb(rgb[2]);
            out[3] = (uint8_t)(255.0f * clampf(alpha, 0.0f, 1.0f) + 0.5f);
        }
    }
    *width = w;
    *height = h;
    return pixels;
}
