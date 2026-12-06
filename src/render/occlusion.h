#ifndef ENGINE_OCCLUSION_H
#define ENGINE_OCCLUSION_H

#include <stdbool.h>
#include <stdint.h>

#include "math/vmath.h"
#include "render/gpu_resources.h"
#include "render/pipeline.h"

/*
 * Occlusion culling on the GPU: primitives hidden behind others aren't
 * drawn, though they're in view.
 *
 * Frustum culling (on the CPU) drops what is outside the view; in a room or
 * a street most of what is inside it is behind a wall. Whether it is
 * depends on what's drawn this frame, which only the GPU knows, so the GPU
 * decides: each draw becomes an indirect draw (vkCmdDrawIndexedIndirect),
 * whose instance count a compute shader sets to 0 or 1. Vulkan 1.1 without
 * optional features allows one draw per indirect call (no multiDrawIndirect)
 * starting at instance 0 (no drawIndirectFirstInstance), so the CPU still
 * records every draw, with its push constants, as before; only the GPU's
 * work for a hidden one goes away.
 *
 * The test: a *depth pyramid* (hierarchical Z) is a mip chain of the depth
 * buffer where each texel keeps the farthest depth under it. A box is
 * projected to the screen, the mip whose texels are as big as its rectangle
 * gives the farthest depth there in four reads, and if the box's nearest
 * point is behind that, everything drawn there is in front of it.
 *
 * Two phases, so that the picture is exactly what drawing everything gives:
 *   1. Before the depth prepass, the pyramid is built from last frame's
 *      depth buffer (still there), and each box is tested with last frame's
 *      camera: what was hidden then probably still is. The rest is drawn in
 *      the prepass (commands A).
 *   2. The pyramid is built again from the depth those draws made, and what
 *      phase 1 dropped is tested again, with this frame's camera. What it
 *      finds in view after all (the camera moved, something moved away) is
 *      drawn in a second prepass (commands B), into the same targets.
 * The passes after the prepass draw what either phase drew (FINAL). Nothing
 * is drawn late, and nothing that's left out could have been seen.
 */

#define OCCLUSION_FRAMES 2 /* = FRAMES_IN_FLIGHT, checked in renderer.c */
#define OCCLUSION_MAX_MIPS 13

/* A draw's indirect commands, in this order (as in occlusion_cull.comp).
 * The velocity prepass draws with a vertex offset of 0 (see
 * draw_queue_pass), so its phases have their own. */
typedef enum OcclusionCommand {
    OCCLUSION_COMMAND_A,
    OCCLUSION_COMMAND_A_VELOCITY,
    OCCLUSION_COMMAND_B,
    OCCLUSION_COMMAND_B_VELOCITY,
    OCCLUSION_COMMAND_FINAL,
    OCCLUSION_COMMANDS
} OcclusionCommand;

typedef struct OcclusionFrame {
    GpuBuffer boxes;    /* per draw: lowest corner, highest corner (vec4 each) */
    GpuBuffer commands; /* per draw: OCCLUSION_COMMANDS VkDrawIndexedIndirectCommands */
    uint32_t capacity;  /* draws they hold */
    uint32_t count;     /* draws written last time */
    bool culled;        /* the commands were culled (not all drawn) */
    uint8_t* in_view;   /* per draw: frustum culling kept it (for the stats) */
    VkDescriptorSet set;
} OcclusionFrame;

typedef struct Occlusion {
    VkDescriptorSetLayout chain_layout, cull_layout;
    VkDescriptorPool pool;
    VkDescriptorSet chain_sets[OCCLUSION_MAX_MIPS];
    Pipeline hiz_pipeline, cull_pipeline;
    GpuImage hiz; /* R32F, half the depth buffer's size and down to 1x1 */
    VkImageView hiz_views[OCCLUSION_MAX_MIPS];
    VkExtent2D depth_extent;
    OcclusionFrame frames[OCCLUSION_FRAMES];
} Occlusion;

void occlusion_create(GpuContext* ctx, Occlusion* out);
void occlusion_destroy(GpuContext* ctx, Occlusion* occ);
/* (Re)makes the pyramid for a depth buffer of this size, read through
 * `depth_view` (in DEPTH_STENCIL_READ_ONLY_OPTIMAL while it's read). */
void occlusion_resize(GpuContext* ctx, Occlusion* occ, VkExtent2D extent, VkImageView depth_view, VkSampler nearest);

/* What a draw's commands say, filled in by the CPU. */
typedef struct OcclusionDraw {
    Vec3 world_min, world_max;
    uint32_t index_count, first_index;
    int32_t vertex_offset;
    bool in_view; /* kept by frustum culling */
} OcclusionDraw;

/* Writes this frame's draws (their boxes and commands) for `frame`, whose
 * last use has finished. With `cull`, the instance counts are left to
 * occlusion_record_cull; without, every command draws. Returns how many of
 * the draws in view the frame's last use culled (for the stats). */
uint32_t occlusion_prepare(GpuContext* ctx, Occlusion* occ, uint32_t frame, const OcclusionDraw* draws,
                           uint32_t count, bool cull);
/* Builds the pyramid from the depth buffer, which is in
 * DEPTH_STENCIL_READ_ONLY_OPTIMAL and whose writes were made visible to
 * compute shaders. */
void occlusion_record_pyramid(VkCommandBuffer cmd, Occlusion* occ);
/* Phase 0 or 1 (see above) of `frame`'s draws, with the camera the pyramid
 * was drawn with; then the commands are ready for indirect draws. */
void occlusion_record_cull(VkCommandBuffer cmd, Occlusion* occ, uint32_t frame, Mat4 view_proj, uint32_t phase);
/* Where draw `index`'s command is in the frame's buffer. */
static inline VkDeviceSize occlusion_command_offset(uint32_t index, OcclusionCommand command) {
    return ((VkDeviceSize)index * OCCLUSION_COMMANDS + command) * sizeof(VkDrawIndexedIndirectCommand);
}

#endif
