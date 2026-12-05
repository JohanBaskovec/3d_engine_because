#ifndef ENGINE_PIPELINE_H
#define ENGINE_PIPELINE_H

#include "render/gpu_context.h"

/* Which faces a mesh pipeline variant draws. Vulkan 1.1 bakes the cull mode
 * and front face into the pipeline, so a pipeline built with face_variants
 * exists four times over, one per combination:
 *   double-sided  no culling (glTF doubleSided materials), else back faces culled
 *   mirrored      the model transform flips handedness (negative scale), which
 *                 reverses the on-screen winding, so clockwise is the front
 * Double-sided variants still differ in the winding: shaders read it through
 * gl_FrontFacing to flip normals on back faces. */
#define PIPELINE_FACE_DOUBLE_SIDED 1u
#define PIPELINE_FACE_MIRRORED 2u
#define PIPELINE_FACE_VARIANTS 4

/* A pipeline is made once and then lives where it was made (in its
 * module's struct): hot reload (pipeline_reload_changed) swaps its handles in
 * place, so it must not be copied or moved, and nobody keeps a VkPipeline
 * from it longer than the recording of one frame. */
typedef struct Pipeline {
    /* The pipeline; with face variants, the single-sided, unmirrored one. */
    VkPipeline handle;
    /* With face variants: all four, indexed by PIPELINE_FACE_* bits. */
    VkPipeline faces[PIPELINE_FACE_VARIANTS];
    VkPipelineLayout layout;
    /* How it was made, to make it again (owned by pipeline.c). */
    struct PipelineRecipe* recipe;
} Pipeline;

typedef struct PipelineDesc {
    const char* vertex_shader_path;   /* SPIR-V */
    const char* fragment_shader_path; /* SPIR-V; NULL for depth-only pipelines */
    /* Values for the fragment shader's specialization constants (NULL: their
     * defaults). They are fixed when the pipeline is made, so the driver
     * compiles away the code they switch off. */
    const VkSpecializationInfo* fragment_specialization;

    const VkVertexInputBindingDescription* vertex_bindings;
    uint32_t vertex_binding_count;
    const VkVertexInputAttributeDescription* vertex_attributes;
    uint32_t vertex_attribute_count;

    const VkDescriptorSetLayout* set_layouts;
    uint32_t set_layout_count;
    const VkPushConstantRange* push_constant_ranges;
    uint32_t push_constant_range_count;

    /* What it draws into: any render pass with the same attachment formats. */
    VkRenderPass render_pass;
    bool has_color;        /* the pass has a colour attachment (blending state for it) */
    /* More than one: the pass has this many colour attachments, all written
     * the same way (blending, if any, is shared: per-attachment blending
     * needs the independentBlend feature, which phones don't all have). */
    uint32_t color_count;
    bool face_variants;    /* build the four PIPELINE_FACE_* variants; without, nothing is culled */
    bool depth_test;       /* compare against the depth buffer (LESS) */
    bool depth_equal_ok;   /* LESS_OR_EQUAL instead: redraw what a depth prepass laid down */
    bool depth_write;
    bool alpha_blend;      /* standard "over" blending: src * a + dst * (1 - a) */
    bool premultiplied_blend; /* the same with the colour already multiplied by alpha: src + dst * (1 - a) */
    /* Weighted blended OIT's accumulation (see oit.h): two colour attachments
     * whose colour channels add up (src + dst) and whose alpha channel
     * multiplies (dst * (1 - src alpha)). */
    bool oit_accumulate;
    /* Depth bias (both 0 = off): pushes depth away from the viewer by a
     * constant amount plus an amount growing with the triangle's slope. */
    float depth_bias_constant;
    float depth_bias_slope;
} PipelineDesc;

/* Viewport and scissor are dynamic state, set while recording, so pipelines
 * survive window resizes. Front faces are counter-clockwise on screen. */
void pipeline_create(GpuContext* ctx, const PipelineDesc* desc, Pipeline* out);
/* The same, made on a worker thread (see pipeline.c) while the frames go
 * on: the layout is there at once, the handles only once pipeline_poll has
 * found it built (`handle` stays VK_NULL_HANDLE until then; draw with
 * something else meanwhile). For pipelines whose first use can wait. */
void pipeline_create_async(GpuContext* ctx, const PipelineDesc* desc, Pipeline* out);
/* Hands the pipelines the worker has finished to their Pipelines. Called once
 * a frame, before recording; returns how many. */
uint32_t pipeline_poll(GpuContext* ctx);
/* Whether the worker has pipelines queued or being built. */
bool pipeline_busy(GpuContext* ctx);
/* The face variant of a pipeline built with face_variants. */
static inline VkPipeline pipeline_face_variant(const Pipeline* pipeline, bool double_sided, bool mirrored) {
    return pipeline->faces[(double_sided ? PIPELINE_FACE_DOUBLE_SIDED : 0u) | (mirrored ? PIPELINE_FACE_MIRRORED : 0u)];
}
/* Compute pipeline with the given descriptor sets and optional push constants. */
void pipeline_create_compute(GpuContext* ctx, const char* shader_path, const VkDescriptorSetLayout* set_layouts,
                             uint32_t set_layout_count, uint32_t push_constant_size, Pipeline* out);
/* The same with values for the shader's specialization constants. */
void pipeline_create_compute_specialized(GpuContext* ctx, const char* shader_path,
                                         const VkDescriptorSetLayout* set_layouts, uint32_t set_layout_count,
                                         uint32_t push_constant_size, const VkSpecializationInfo* specialization,
                                         Pipeline* out);
/* Also takes it from the worker (waiting if it's being built). */
void pipeline_destroy(GpuContext* ctx, Pipeline* pipeline);

/* Hot reload, for working on shaders on a desktop: makes again, in place,
 * every pipeline whose SPIR-V files changed since it was made (as `cmake
 * --build` writes them), keeping its layout. The files have to stay
 * unchanged between two calls before they're read (the build is done).
 * Waits for the GPU first if anything is to be rebuilt; a shader that can't
 * be read leaves its pipeline as it was. Returns how many were made again. */
uint32_t pipeline_reload_changed(GpuContext* ctx);

/* The pipeline cache (VkPipelineCache): what the driver compiled, kept in a
 * file in `dir` ("" or NULL: kept for this run only), so that the next run
 * skips the compiling. Data written by another device or driver is left
 * out. Every pipeline is made through it. */
void pipeline_cache_open(GpuContext* ctx, const char* dir);
/* Writes the cache to its file (with `only_if_grown`, only if it holds more
 * than when it was last read or written). */
void pipeline_cache_save(GpuContext* ctx, bool only_if_grown);
/* Stops the worker thread, then saves the cache and destroys it, before the
 * device (once every pipeline is destroyed). */
void pipeline_cache_close(GpuContext* ctx);

#endif
