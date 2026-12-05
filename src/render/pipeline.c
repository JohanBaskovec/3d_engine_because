#include "render/pipeline.h"

#include <stdlib.h>
#include <string.h>

#include "core/array.h"
#include "core/file.h"
#include "core/log.h"

static VkShaderModule load_shader_module(GpuContext* ctx, const char* path) {
    size_t size = 0;
    uint32_t* code = file_read_all(path, &size);
    if (!code) FATAL("Could not read shader '%s'", path);
    if (size == 0 || size % 4 != 0) FATAL("Shader '%s' is not valid SPIR-V (size %zu)", path, size);

    VkShaderModuleCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = size,
        .pCode = code,
    };
    VkShaderModule module;
    VK_CHECK(vkCreateShaderModule(ctx->device, &info, NULL, &module));
    free(code);
    return module;
}

void pipeline_create(GpuContext* ctx, const PipelineDesc* desc, Pipeline* out) {
    memset(out, 0, sizeof(*out));

    VkPipelineLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = desc->set_layout_count,
        .pSetLayouts = desc->set_layouts,
        .pushConstantRangeCount = desc->push_constant_range_count,
        .pPushConstantRanges = desc->push_constant_ranges,
    };
    VK_CHECK(vkCreatePipelineLayout(ctx->device, &layout_info, NULL, &out->layout));

    VkShaderModule vert = load_shader_module(ctx, desc->vertex_shader_path);
    VkShaderModule frag = desc->fragment_shader_path ? load_shader_module(ctx, desc->fragment_shader_path)
                                                     : VK_NULL_HANDLE;
    VkPipelineShaderStageCreateInfo stages[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = vert,
            .pName = "main",
        },
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = frag,
            .pName = "main",
            .pSpecializationInfo = desc->fragment_specialization,
        },
    };

    VkPipelineVertexInputStateCreateInfo vertex_input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = desc->vertex_binding_count,
        .pVertexBindingDescriptions = desc->vertex_bindings,
        .vertexAttributeDescriptionCount = desc->vertex_attribute_count,
        .pVertexAttributeDescriptions = desc->vertex_attributes,
    };
    VkPipelineInputAssemblyStateCreateInfo input_assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1,
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        /* Our projection flips Y, so counter-clockwise on screen = front
         * face, like OpenGL and glTF. Face variants override both below. */
        .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1.0f,
        .depthBiasEnable = desc->depth_bias_constant != 0.0f || desc->depth_bias_slope != 0.0f,
        .depthBiasConstantFactor = desc->depth_bias_constant,
        .depthBiasSlopeFactor = desc->depth_bias_slope,
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    VkPipelineDepthStencilStateCreateInfo depth = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = desc->depth_test,
        .depthWriteEnable = desc->depth_write,
        .depthCompareOp = desc->depth_equal_ok ? VK_COMPARE_OP_LESS_OR_EQUAL : VK_COMPARE_OP_LESS,
    };
    VkPipelineColorBlendAttachmentState blend_attachment = {
        .blendEnable = desc->alpha_blend || desc->premultiplied_blend,
        .srcColorBlendFactor = desc->premultiplied_blend ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_SRC_ALPHA,
        .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .alphaBlendOp = VK_BLEND_OP_ADD,
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                          VK_COLOR_COMPONENT_A_BIT,
    };
    /* OIT accumulation: colour channels add up, the alpha channel keeps the
     * product of every layer's (1 - alpha). Both attachments must blend the
     * same way: different blending per attachment needs the independentBlend
     * feature, which phones don't all have. (oit.h lays the sums out to fit.) */
    VkPipelineColorBlendAttachmentState oit_attachment = {
        .blendEnable = VK_TRUE,
        .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstColorBlendFactor = VK_BLEND_FACTOR_ONE,
        .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
        .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .alphaBlendOp = VK_BLEND_OP_ADD,
        .colorWriteMask = blend_attachment.colorWriteMask,
    };
    VkPipelineColorBlendAttachmentState oit_attachments[2] = {oit_attachment, oit_attachment};
    VkPipelineColorBlendAttachmentState plain_attachments[4] = {blend_attachment, blend_attachment, blend_attachment,
                                                               blend_attachment};
    if (desc->color_count > ARRAY_COUNT(plain_attachments)) FATAL("pipeline: too many colour attachments");
    VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = desc->oit_accumulate     ? 2u
                           : desc->color_count > 1 ? desc->color_count
                           : desc->has_color       ? 1u
                                                   : 0u,
        .pAttachments = desc->oit_accumulate ? oit_attachments : plain_attachments,
    };
    VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = sizeof(dynamic_states) / sizeof(dynamic_states[0]),
        .pDynamicStates = dynamic_states,
    };

    VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = frag ? 2u : 1u,
        .pStages = stages,
        .pVertexInputState = &vertex_input,
        .pInputAssemblyState = &input_assembly,
        .pViewportState = &viewport,
        .pRasterizationState = &raster,
        .pMultisampleState = &multisample,
        .pDepthStencilState = &depth,
        .pColorBlendState = &blend,
        .pDynamicState = &dynamic,
        .layout = out->layout,
        .renderPass = desc->render_pass,
        .subpass = 0,
    };
    if (!desc->face_variants) {
        VK_CHECK(vkCreateGraphicsPipelines(ctx->device, VK_NULL_HANDLE, 1, &info, NULL, &out->handle));
    } else {
        /* Same state four times, only the rasteriser's face handling differs.
         * They are created in one call, which lets the driver share work. */
        VkPipelineRasterizationStateCreateInfo rasters[PIPELINE_FACE_VARIANTS];
        VkGraphicsPipelineCreateInfo infos[PIPELINE_FACE_VARIANTS];
        for (uint32_t v = 0; v < PIPELINE_FACE_VARIANTS; ++v) {
            rasters[v] = raster;
            rasters[v].cullMode = (v & PIPELINE_FACE_DOUBLE_SIDED) ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
            rasters[v].frontFace =
                (v & PIPELINE_FACE_MIRRORED) ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
            infos[v] = info;
            infos[v].pRasterizationState = &rasters[v];
        }
        VK_CHECK(vkCreateGraphicsPipelines(ctx->device, VK_NULL_HANDLE, PIPELINE_FACE_VARIANTS, infos, NULL,
                                           out->faces));
        out->handle = out->faces[0];
    }

    /* Modules are only needed while the pipeline is being built. */
    vkDestroyShaderModule(ctx->device, vert, NULL);
    if (frag) vkDestroyShaderModule(ctx->device, frag, NULL);
}

void pipeline_create_compute(GpuContext* ctx, const char* shader_path, const VkDescriptorSetLayout* set_layouts,
                             uint32_t set_layout_count, uint32_t push_constant_size, Pipeline* out) {
    pipeline_create_compute_specialized(ctx, shader_path, set_layouts, set_layout_count, push_constant_size, NULL,
                                        out);
}

void pipeline_create_compute_specialized(GpuContext* ctx, const char* shader_path,
                                         const VkDescriptorSetLayout* set_layouts, uint32_t set_layout_count,
                                         uint32_t push_constant_size, const VkSpecializationInfo* specialization,
                                         Pipeline* out) {
    memset(out, 0, sizeof(*out));
    VkPushConstantRange push = {
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        .offset = 0,
        .size = push_constant_size,
    };
    VkPipelineLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = set_layout_count,
        .pSetLayouts = set_layouts,
        .pushConstantRangeCount = push_constant_size ? 1u : 0u,
        .pPushConstantRanges = &push,
    };
    VK_CHECK(vkCreatePipelineLayout(ctx->device, &layout_info, NULL, &out->layout));

    VkShaderModule module = load_shader_module(ctx, shader_path);
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = module,
            .pName = "main",
            .pSpecializationInfo = specialization,
        },
        .layout = out->layout,
    };
    VK_CHECK(vkCreateComputePipelines(ctx->device, VK_NULL_HANDLE, 1, &info, NULL, &out->handle));
    vkDestroyShaderModule(ctx->device, module, NULL);
}

void pipeline_destroy(GpuContext* ctx, Pipeline* pipeline) {
    if (pipeline->faces[0]) {
        for (uint32_t v = 0; v < PIPELINE_FACE_VARIANTS; ++v) vkDestroyPipeline(ctx->device, pipeline->faces[v], NULL);
    } else {
        vkDestroyPipeline(ctx->device, pipeline->handle, NULL);
    }
    vkDestroyPipelineLayout(ctx->device, pipeline->layout, NULL);
    memset(pipeline, 0, sizeof(*pipeline));
}
