#ifndef ENGINE_LIGHT_CLUSTERS_H
#define ENGINE_LIGHT_CLUSTERS_H

#include <stdbool.h>
#include <stdint.h>

#include "math/vmath.h"

/*
 * Clustered light culling: which lights each part of the view needs.
 *
 * A fragment could add up every light in the scene, but with hundreds of
 * them most give nothing: a point or spot light reaches only as far as its
 * range. So the view is cut into clusters, a grid of CLUSTER_X x CLUSTER_Y
 * tiles over the image, each cut again into CLUSTER_Z slices along the view
 * depth, and each cluster gets the list of the lights whose sphere of reach
 * touches it. A fragment finds its cluster from where it is on the image
 * and how far from the camera, and adds up only that list's lights.
 *
 * The slices get thicker with distance (each is the same factor deeper than
 * the one before, between the camera's near and far planes): near the
 * camera, where lights cover many pixels, they're thin; far away a slice
 * holds a lot of depth but few pixels.
 *
 * It runs on the CPU every frame, light by light: a light's sphere is put
 * in a box facing the camera, the box's corners are projected onto the
 * image to give the tiles it covers, and its depth gives the slices. Every
 * cluster in that range gets the light. That is conservative (a cluster in
 * a corner of the range may miss the sphere), which only costs a fragment a
 * light that turns out to give nothing. Directional lights reach everywhere,
 * so every cluster lists them.
 *
 * The result is one array of uints, in the light buffer after the lights
 * (see scene.glsl): first a word per cluster, its list's start and length
 * (CLUSTER_OFFSET_BITS and the rest), then the lists, the light numbers of
 * each in increasing order, so that the lights add up in the same order
 * whatever cluster a fragment is in.
 */
#define CLUSTER_X 16
#define CLUSTER_Y 9
#define CLUSTER_Z 24
#define CLUSTER_COUNT (CLUSTER_X * CLUSTER_Y * CLUSTER_Z)
#define CLUSTER_INDEX_CAPACITY 131072 /* list entries over all the clusters (512 KB) */
#define CLUSTER_OFFSET_BITS 20       /* low bits: where a list starts; high bits: its length */
#define CLUSTER_WORDS (CLUSTER_COUNT + CLUSTER_INDEX_CAPACITY)
#define CLUSTER_MAX_LIGHTS 1024

/* The camera the clusters are built for. */
typedef struct ClusterView {
    Mat4 view;      /* world -> camera */
    Mat4 view_proj; /* world -> the image's clip space (what the fragments are drawn with) */
    float near_z, far_z;
} ClusterView;

/* A light's reach: a sphere, or everywhere (directional lights). */
typedef struct ClusterLight {
    Vec3 center;
    float radius;
    bool everywhere;
} ClusterLight;

/* The clusters a light can touch: tiles lo[0]..hi[0] across, lo[1]..hi[1]
 * down, slices lo[2]..hi[2] (all inclusive). False if none (the sphere is
 * behind the camera, beyond the far plane or off the image). */
bool light_cluster_range(const ClusterView* view, const ClusterLight* light, int lo[3], int hi[3]);

/* The slice holding view depth `depth` (distance along the view direction),
 * clamped to 0..CLUSTER_Z-1. */
int light_cluster_slice(const ClusterView* view, float depth);

typedef struct LightClusters {
    uint32_t counts[CLUSTER_COUNT];
    int16_t ranges[CLUSTER_MAX_LIGHTS][6]; /* each light's lo and hi, or lo > hi for none */
    uint32_t dropped; /* list entries that didn't fit in CLUSTER_INDEX_CAPACITY, last build */
} LightClusters;

/* Writes the clusters of `light_count` lights (at most CLUSTER_MAX_LIGHTS)
 * into `out` (CLUSTER_WORDS uints). Returns the number of list entries. */
uint32_t light_clusters_build(LightClusters* c, const ClusterView* view, const ClusterLight* lights,
                              uint32_t light_count, uint32_t* out);

#endif
