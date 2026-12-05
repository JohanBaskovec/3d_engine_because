#include "render/light_clusters.h"

#include <math.h>
#include <string.h>

/* The fragment shader finds its cluster with floats too: its result may
 * differ from ours by a hair at a boundary. Ranges are grown by these
 * margins so that a fragment never lands just outside its light's range. */
#define DEPTH_MARGIN 1e-3f /* relative, on the depths */
#define IMAGE_MARGIN 1e-4f /* on the image, in normalised device coordinates */

static int clamp_int(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int light_cluster_slice(const ClusterView* view, float depth) {
    if (depth <= view->near_z) return 0;
    float s = logf(depth / view->near_z) / logf(view->far_z / view->near_z) * (float)CLUSTER_Z;
    return clamp_int((int)floorf(s), 0, CLUSTER_Z - 1);
}

bool light_cluster_range(const ClusterView* view, const ClusterLight* light, int lo[3], int hi[3]) {
    if (light->everywhere) {
        lo[0] = lo[1] = lo[2] = 0;
        hi[0] = CLUSTER_X - 1;
        hi[1] = CLUSTER_Y - 1;
        hi[2] = CLUSTER_Z - 1;
        return true;
    }
    Vec3 c = light->center;
    float r = light->radius;
    /* Depth along the view direction: the camera looks down -z. */
    float depth = -(MAT4_AT(view->view, 2, 0) * c.x + MAT4_AT(view->view, 2, 1) * c.y +
                    MAT4_AT(view->view, 2, 2) * c.z + MAT4_AT(view->view, 2, 3));
    float nearest = (depth - r) * (1.0f - DEPTH_MARGIN);
    float farthest = (depth + r) * (1.0f + DEPTH_MARGIN);
    if (farthest < view->near_z || nearest > view->far_z) return false;
    lo[2] = light_cluster_slice(view, nearest);
    hi[2] = light_cluster_slice(view, farthest);

    if (nearest <= view->near_z) {
        /* The sphere reaches the camera's plane: part of it can be anywhere on
         * the image (or behind it, where projecting means nothing). */
        lo[0] = lo[1] = 0;
        hi[0] = CLUSTER_X - 1;
        hi[1] = CLUSTER_Y - 1;
        return true;
    }
    /* The box around the sphere, lined up with the camera: its axes are the
     * view matrix's rows. All of it is in front of the camera, so the
     * corners' rectangle on the image holds the whole box's, and so the
     * sphere's. */
    Vec3 axes[3];
    for (int i = 0; i < 3; ++i) {
        axes[i] = vec3_scale(vec3(MAT4_AT(view->view, i, 0), MAT4_AT(view->view, i, 1), MAT4_AT(view->view, i, 2)), r);
    }
    float min_x = INFINITY, min_y = INFINITY, max_x = -INFINITY, max_y = -INFINITY;
    for (int k = 0; k < 8; ++k) {
        Vec3 p = c;
        for (int i = 0; i < 3; ++i) p = (k >> i) & 1 ? vec3_add(p, axes[i]) : vec3_sub(p, axes[i]);
        Vec4 clip = mat4_mul_vec4(view->view_proj, vec4_from_vec3(p, 1.0f));
        float x = clip.x / clip.w, y = clip.y / clip.w;
        min_x = fminf(min_x, x);
        max_x = fmaxf(max_x, x);
        min_y = fminf(min_y, y);
        max_y = fmaxf(max_y, y);
    }
    min_x -= IMAGE_MARGIN;
    min_y -= IMAGE_MARGIN;
    max_x += IMAGE_MARGIN;
    max_y += IMAGE_MARGIN;
    if (max_x < -1.0f || min_x > 1.0f || max_y < -1.0f || min_y > 1.0f) return false;
    /* -1..1 -> tiles, as the fragment shader does it (uv = ndc / 2 + 1/2). */
    lo[0] = clamp_int((int)floorf((min_x * 0.5f + 0.5f) * CLUSTER_X), 0, CLUSTER_X - 1);
    hi[0] = clamp_int((int)floorf((max_x * 0.5f + 0.5f) * CLUSTER_X), 0, CLUSTER_X - 1);
    lo[1] = clamp_int((int)floorf((min_y * 0.5f + 0.5f) * CLUSTER_Y), 0, CLUSTER_Y - 1);
    hi[1] = clamp_int((int)floorf((max_y * 0.5f + 0.5f) * CLUSTER_Y), 0, CLUSTER_Y - 1);
    return true;
}

static uint32_t cluster_index(int x, int y, int z) { return ((uint32_t)z * CLUSTER_Y + (uint32_t)y) * CLUSTER_X + (uint32_t)x; }

uint32_t light_clusters_build(LightClusters* c, const ClusterView* view, const ClusterLight* lights,
                              uint32_t light_count, uint32_t* out) {
    if (light_count > CLUSTER_MAX_LIGHTS) light_count = CLUSTER_MAX_LIGHTS;
    memset(c->counts, 0, sizeof(c->counts));
    c->dropped = 0;

    /* First count each cluster's lights, so that the lists can be laid out
     * one after the other... */
    for (uint32_t i = 0; i < light_count; ++i) {
        int lo[3], hi[3];
        int16_t* range = c->ranges[i];
        if (!light_cluster_range(view, &lights[i], lo, hi)) {
            range[0] = 1;
            range[3] = 0; /* empty */
            continue;
        }
        for (int k = 0; k < 3; ++k) {
            range[k] = (int16_t)lo[k];
            range[3 + k] = (int16_t)hi[k];
        }
        for (int z = lo[2]; z <= hi[2]; ++z) {
            for (int y = lo[1]; y <= hi[1]; ++y) {
                for (int x = lo[0]; x <= hi[0]; ++x) ++c->counts[cluster_index(x, y, z)];
            }
        }
    }
    /* ...where they start (a list that doesn't fit is cut short)... */
    uint32_t total = 0;
    for (uint32_t i = 0; i < CLUSTER_COUNT; ++i) {
        uint32_t count = c->counts[i];
        uint32_t room = CLUSTER_INDEX_CAPACITY - total;
        if (count > room) {
            c->dropped += count - room;
            count = room;
        }
        out[i] = total | (count << CLUSTER_OFFSET_BITS);
        total += count;
        c->counts[i] = 0;
    }
    /* ...then fill them, light by light, so each list is in light order. */
    uint32_t* lists = out + CLUSTER_COUNT;
    const uint32_t offset_mask = (1u << CLUSTER_OFFSET_BITS) - 1u;
    for (uint32_t i = 0; i < light_count; ++i) {
        const int16_t* range = c->ranges[i];
        if (range[0] > range[3]) continue;
        for (int z = range[2]; z <= range[5]; ++z) {
            for (int y = range[1]; y <= range[4]; ++y) {
                for (int x = range[0]; x <= range[3]; ++x) {
                    uint32_t index = cluster_index(x, y, z);
                    uint32_t header = out[index];
                    if (c->counts[index] < header >> CLUSTER_OFFSET_BITS) {
                        lists[(header & offset_mask) + c->counts[index]++] = i;
                    }
                }
            }
        }
    }
    return total;
}
