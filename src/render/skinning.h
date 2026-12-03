#ifndef ENGINE_SKINNING_H
#define ENGINE_SKINNING_H

#include "math/vmath.h"
#include "render/gpu_resources.h"
#include "render/pipeline.h"

/*
 * GPU deformation: a compute shader applies morph targets and skinning to
 * primitives, writing posed copies into a per-frame vertex buffer before
 * any pass draws them, so the shadow, prepass and lighting pipelines need
 * no skinned or morphed variants.
 *
 * Each frame in flight has its own joint matrix and morph weight buffers
 * (host-visible) and posed vertex buffer, grown on demand.
 */

#define SKINNING_FRAMES 2 /* = FRAMES_IN_FLIGHT */

typedef struct SkinningFrame {
    GpuBuffer joints;   /* Mat4 per joint, written by the CPU */
    GpuBuffer weights;  /* morph target weights, written by the CPU */
    GpuBuffer vertices; /* posed Vertex output, read as a vertex buffer */
    uint32_t joint_capacity, weight_capacity, vertex_capacity;
    VkDescriptorSet set;
} SkinningFrame;

typedef struct Skinning {
    VkDescriptorSetLayout frame_set_layout; /* set 0: joints, posed vertices, weights */
    VkDescriptorSetLayout model_set_layout; /* set 1: source vertices, SkinVertex, MorphDelta (Model.skin_set) */
    VkDescriptorPool pool;
    Pipeline pipeline;
    SkinningFrame frames[SKINNING_FRAMES];
} Skinning;

/* Where one primitive's vertices come from and go to. */
typedef struct SkinningJob {
    uint32_t first_source_vertex;
    uint32_t first_skin_vertex;
    uint32_t first_joint;
    uint32_t first_posed_vertex;
    uint32_t vertex_count;
    uint32_t first_morph_delta;
    uint32_t morph_target_count; /* 0 = no morphing */
    uint32_t first_weight;
    uint32_t skinned;            /* 0 = no skinning */
} SkinningJob;

void skinning_create(GpuContext* ctx, Skinning* out);
void skinning_destroy(GpuContext* ctx, Skinning* skinning);

/* Grows the frame's buffers to hold this many joints, weights and posed
 * vertices, and returns the mapped joint and weight arrays to fill. Only
 * call while that frame isn't in flight. */
void skinning_begin(GpuContext* ctx, Skinning* skinning, uint32_t frame, uint32_t joint_count, uint32_t weight_count,
                    uint32_t vertex_count, Mat4** out_joints, float** out_weights);

/* Records one dispatch. */
void skinning_dispatch(Skinning* skinning, VkCommandBuffer cmd, uint32_t frame, VkDescriptorSet model_set,
                       const SkinningJob* job);

/* Makes the posed vertices visible to vertex input. */
void skinning_end(VkCommandBuffer cmd);

#endif
