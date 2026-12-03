#ifndef ENGINE_PIPELINE_H
#define ENGINE_PIPELINE_H

#include "render/gpu_context.h"

typedef struct Pipeline {
    VkPipeline handle;
    VkPipelineLayout layout;
} Pipeline;

typedef struct PipelineDesc {
    const char* vertex_shader_path;   /* SPIR-V */
    const char* fragment_shader_path; /* SPIR-V; NULL for depth-only pipelines */

    const VkVertexInputBindingDescription* vertex_bindings;
    uint32_t vertex_binding_count;
    const VkVertexInputAttributeDescription* vertex_attributes;
    uint32_t vertex_attribute_count;

    const VkDescriptorSetLayout* set_layouts;
    uint32_t set_layout_count;
    const VkPushConstantRange* push_constant_ranges;
    uint32_t push_constant_range_count;

    VkFormat color_format; /* VK_FORMAT_UNDEFINED for no colour attachment */
    VkFormat depth_format; /* VK_FORMAT_UNDEFINED for no depth attachment */
    bool depth_test;       /* compare against the depth buffer (LESS) */
    bool depth_equal_ok;   /* LESS_OR_EQUAL instead: redraw what a depth prepass laid down */
    bool depth_write;
    bool alpha_blend;      /* standard "over" blending: src * a + dst * (1 - a) */
    /* Depth bias (both 0 = off): pushes depth away from the viewer by a
     * constant amount plus an amount growing with the triangle's slope. */
    float depth_bias_constant;
    float depth_bias_slope;
} PipelineDesc;

/* Dynamic state, set while recording: viewport and scissor (so pipelines
 * survive window resizes), cull mode and front face (so one pipeline serves
 * single- and double-sided materials and mirrored transforms). */
void pipeline_create(GpuContext* ctx, const PipelineDesc* desc, Pipeline* out);
/* Compute pipeline with the given descriptor sets and optional push constants. */
void pipeline_create_compute(GpuContext* ctx, const char* shader_path, const VkDescriptorSetLayout* set_layouts,
                             uint32_t set_layout_count, uint32_t push_constant_size, Pipeline* out);
void pipeline_destroy(GpuContext* ctx, Pipeline* pipeline);

#endif
