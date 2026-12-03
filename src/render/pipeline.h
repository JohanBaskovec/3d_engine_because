#ifndef ENGINE_PIPELINE_H
#define ENGINE_PIPELINE_H

#include "render/gpu_context.h"

typedef struct Pipeline {
    VkPipeline handle;
    VkPipelineLayout layout;
} Pipeline;

typedef struct PipelineDesc {
    const char* vertex_shader_path;   /* SPIR-V */
    const char* fragment_shader_path; /* SPIR-V */

    const VkVertexInputBindingDescription* vertex_bindings;
    uint32_t vertex_binding_count;
    const VkVertexInputAttributeDescription* vertex_attributes;
    uint32_t vertex_attribute_count;

    const VkDescriptorSetLayout* set_layouts;
    uint32_t set_layout_count;
    const VkPushConstantRange* push_constant_ranges;
    uint32_t push_constant_range_count;

    VkFormat color_format;
    VkFormat depth_format; /* VK_FORMAT_UNDEFINED for no depth */
    VkCullModeFlags cull_mode;
} PipelineDesc;

/* Viewport and scissor are dynamic state, so a pipeline survives window resizes. */
void pipeline_create(GpuContext* ctx, const PipelineDesc* desc, Pipeline* out);
void pipeline_destroy(GpuContext* ctx, Pipeline* pipeline);

#endif
