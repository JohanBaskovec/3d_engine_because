#define _POSIX_C_SOURCE 200809L /* stat's nanoseconds */
#include "render/pipeline.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "core/array.h"
#include "core/file.h"
#include "core/log.h"

/* What it takes to make a pipeline again, for hot reload: the shaders' files
 * and when they were written, and the description it was made from, with
 * copies of the arrays it pointed to (the caller's are gone by then). The
 * layout isn't in it: a reload keeps the pipeline's. Every live pipeline's
 * recipe is in a list in the GpuContext. */
typedef struct PipelineRecipe {
    struct PipelineRecipe* next;
    struct PipelineRecipe* previous;
    Pipeline* owner;
    bool compute;
    uint32_t shader_count;
    char* shader_paths[2];   /* vertex and fragment, or compute */
    int64_t built_time[2];   /* each file's time when the pipeline was made */
    int64_t seen_time[2];    /* and at the last check */
    bool ready;              /* changed: to be made again */
    PipelineDesc desc;       /* graphics: its arrays point to the copies below */
    VkVertexInputBindingDescription* bindings;
    VkVertexInputAttributeDescription* attributes;
    VkSpecializationInfo specialization; /* the fragment or compute shader's */
    bool specialized;
} PipelineRecipe;

/* When a file was last written (nanoseconds; 0 if it can't be found, as
 * on Android, where the shaders are inside the APK). */
static int64_t file_time(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
#if defined(__linux__) || defined(__ANDROID__)
    return (int64_t)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec;
#else
    return (int64_t)st.st_mtime * 1000000000;
#endif
}

static char* copy_string(const char* text) {
    size_t size = strlen(text) + 1;
    char* copy = malloc(size);
    if (!copy) FATAL("Out of memory");
    memcpy(copy, text, size);
    return copy;
}

static void* copy_array(const void* data, size_t size) {
    if (!data || size == 0) return NULL;
    void* copy = malloc(size);
    if (!copy) FATAL("Out of memory");
    memcpy(copy, data, size);
    return copy;
}

static PipelineRecipe* recipe_new(GpuContext* ctx, Pipeline* owner, const VkSpecializationInfo* specialization) {
    PipelineRecipe* recipe = calloc(1, sizeof(*recipe));
    if (!recipe) FATAL("Out of memory");
    recipe->owner = owner;
    if (specialization) {
        recipe->specialized = true;
        recipe->specialization = (VkSpecializationInfo){
            .mapEntryCount = specialization->mapEntryCount,
            .pMapEntries = copy_array(specialization->pMapEntries,
                                      specialization->mapEntryCount * sizeof(VkSpecializationMapEntry)),
            .dataSize = specialization->dataSize,
            .pData = copy_array(specialization->pData, specialization->dataSize),
        };
    }
    recipe->next = ctx->pipelines;
    if (ctx->pipelines) ctx->pipelines->previous = recipe;
    ctx->pipelines = recipe;
    owner->recipe = recipe;
    return recipe;
}

static void recipe_add_shader(PipelineRecipe* recipe, const char* path) {
    uint32_t i = recipe->shader_count++;
    recipe->shader_paths[i] = copy_string(path);
    recipe->built_time[i] = recipe->seen_time[i] = file_time(path);
}

static void recipe_free(GpuContext* ctx, PipelineRecipe* recipe) {
    if (recipe->previous) recipe->previous->next = recipe->next;
    else ctx->pipelines = recipe->next;
    if (recipe->next) recipe->next->previous = recipe->previous;
    for (uint32_t i = 0; i < recipe->shader_count; ++i) free(recipe->shader_paths[i]);
    free(recipe->bindings);
    free(recipe->attributes);
    free((void*)recipe->specialization.pMapEntries);
    free((void*)recipe->specialization.pData);
    free(recipe);
}

/* Loads a SPIR-V file. Fatal when a pipeline is first made (the program
 * can't go on without it); on a reload, a file that can't be read or isn't
 * SPIR-V gives VK_NULL_HANDLE, and the old pipeline stays. */
static VkShaderModule load_shader_module(GpuContext* ctx, const char* path, bool fatal) {
    size_t size = 0;
    uint32_t* code = file_read_all(path, &size);
    const uint32_t spirv_magic = 0x07230203u;
    const char* problem = !code                                        ? "could not be read"
                          : size < 20 || size % 4 != 0 || code[0] != spirv_magic ? "is not valid SPIR-V"
                                                                                 : NULL;
    if (problem) {
        free(code);
        if (fatal) FATAL("Shader '%s' %s", path, problem);
        LOG_ERROR("Shader '%s' %s: its pipeline stays as it was", path, problem);
        return VK_NULL_HANDLE;
    }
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

/* The handles a build makes: one pipeline, or four face variants. */
typedef struct PipelineHandles {
    VkPipeline handle;
    VkPipeline faces[PIPELINE_FACE_VARIANTS];
} PipelineHandles;

static void destroy_handles(GpuContext* ctx, const PipelineHandles* h) {
    if (h->faces[0]) {
        for (uint32_t v = 0; v < PIPELINE_FACE_VARIANTS; ++v) vkDestroyPipeline(ctx->device, h->faces[v], NULL);
    } else if (h->handle) {
        vkDestroyPipeline(ctx->device, h->handle, NULL);
    }
}

/* Makes a graphics pipeline from its recipe, with `layout`. False (and
 * nothing made) if a shader couldn't be loaded and `fatal` is off. */
static bool build_graphics(GpuContext* ctx, const PipelineRecipe* recipe, VkPipelineLayout layout, bool fatal,
                           PipelineHandles* out) {
    const PipelineDesc* desc = &recipe->desc;
    double start = window_time();
    VkShaderModule vert = load_shader_module(ctx, recipe->shader_paths[0], fatal);
    VkShaderModule frag = recipe->shader_count > 1 ? load_shader_module(ctx, recipe->shader_paths[1], fatal)
                                                   : VK_NULL_HANDLE;
    if (!vert || (recipe->shader_count > 1 && !frag)) {
        if (vert) vkDestroyShaderModule(ctx->device, vert, NULL);
        if (frag) vkDestroyShaderModule(ctx->device, frag, NULL);
        return false;
    }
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
            .pSpecializationInfo = recipe->specialized ? &recipe->specialization : NULL,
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
        .layout = layout,
        .renderPass = desc->render_pass,
        .subpass = 0,
    };
    memset(out, 0, sizeof(*out));
    if (!desc->face_variants) {
        VK_CHECK(vkCreateGraphicsPipelines(ctx->device, ctx->pipeline_cache, 1, &info, NULL, &out->handle));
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
        VK_CHECK(vkCreateGraphicsPipelines(ctx->device, ctx->pipeline_cache, PIPELINE_FACE_VARIANTS, infos, NULL,
                                           out->faces));
        out->handle = out->faces[0];
    }

    /* Modules are only needed while the pipeline is being built. */
    vkDestroyShaderModule(ctx->device, vert, NULL);
    if (frag) vkDestroyShaderModule(ctx->device, frag, NULL);
    ctx->pipelines_built += desc->face_variants ? PIPELINE_FACE_VARIANTS : 1u;
    ctx->pipeline_seconds += window_time() - start;
    return true;
}

static void set_handles(Pipeline* pipeline, const PipelineHandles* h) {
    pipeline->handle = h->handle;
    memcpy(pipeline->faces, h->faces, sizeof(pipeline->faces));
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

    PipelineRecipe* recipe = recipe_new(ctx, out, desc->fragment_specialization);
    recipe_add_shader(recipe, desc->vertex_shader_path);
    if (desc->fragment_shader_path) recipe_add_shader(recipe, desc->fragment_shader_path);
    recipe->desc = *desc;
    recipe->bindings = copy_array(desc->vertex_bindings, desc->vertex_binding_count * sizeof(*desc->vertex_bindings));
    recipe->attributes =
        copy_array(desc->vertex_attributes, desc->vertex_attribute_count * sizeof(*desc->vertex_attributes));
    recipe->desc.vertex_bindings = recipe->bindings;
    recipe->desc.vertex_attributes = recipe->attributes;
    /* Only for the layout, which stays; the paths are in shader_paths. */
    recipe->desc.set_layouts = NULL;
    recipe->desc.push_constant_ranges = NULL;
    recipe->desc.vertex_shader_path = recipe->desc.fragment_shader_path = NULL;
    recipe->desc.fragment_specialization = NULL;

    PipelineHandles handles;
    build_graphics(ctx, recipe, out->layout, true, &handles);
    set_handles(out, &handles);
}

void pipeline_create_compute(GpuContext* ctx, const char* shader_path, const VkDescriptorSetLayout* set_layouts,
                             uint32_t set_layout_count, uint32_t push_constant_size, Pipeline* out) {
    pipeline_create_compute_specialized(ctx, shader_path, set_layouts, set_layout_count, push_constant_size, NULL,
                                        out);
}

static bool build_compute(GpuContext* ctx, const PipelineRecipe* recipe, VkPipelineLayout layout, bool fatal,
                          PipelineHandles* out) {
    double start = window_time();
    VkShaderModule module = load_shader_module(ctx, recipe->shader_paths[0], fatal);
    if (!module) return false;
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = module,
            .pName = "main",
            .pSpecializationInfo = recipe->specialized ? &recipe->specialization : NULL,
        },
        .layout = layout,
    };
    memset(out, 0, sizeof(*out));
    VK_CHECK(vkCreateComputePipelines(ctx->device, ctx->pipeline_cache, 1, &info, NULL, &out->handle));
    vkDestroyShaderModule(ctx->device, module, NULL);
    ctx->pipelines_built++;
    ctx->pipeline_seconds += window_time() - start;
    return true;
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

    PipelineRecipe* recipe = recipe_new(ctx, out, specialization);
    recipe->compute = true;
    recipe_add_shader(recipe, shader_path);
    PipelineHandles handles;
    build_compute(ctx, recipe, out->layout, true, &handles);
    set_handles(out, &handles);
}

void pipeline_destroy(GpuContext* ctx, Pipeline* pipeline) {
    PipelineHandles handles;
    handles.handle = pipeline->handle;
    memcpy(handles.faces, pipeline->faces, sizeof(handles.faces));
    destroy_handles(ctx, &handles);
    vkDestroyPipelineLayout(ctx->device, pipeline->layout, NULL);
    if (pipeline->recipe) recipe_free(ctx, pipeline->recipe);
    memset(pipeline, 0, sizeof(*pipeline));
}

uint32_t pipeline_reload_changed(GpuContext* ctx) {
    /* Which files changed since their pipeline was made. A build writes
     * them one after the other: while any file is still changing (its time
     * differs from the last check's), wait, then make them all at once. */
    bool any = false, settled = true;
    for (PipelineRecipe* r = ctx->pipelines; r; r = r->next) {
        r->ready = false;
        for (uint32_t i = 0; i < r->shader_count; ++i) {
            int64_t t = file_time(r->shader_paths[i]);
            if (t != r->seen_time[i]) settled = false;
            r->seen_time[i] = t;
            if (t != r->built_time[i]) r->ready = true;
        }
        any |= r->ready;
    }
    if (!any || !settled) return 0;

    /* The frames in flight may still use the old pipelines. */
    vkDeviceWaitIdle(ctx->device);
    uint32_t rebuilt = 0;
    for (PipelineRecipe* r = ctx->pipelines; r; r = r->next) {
        if (!r->ready) continue;
        /* Tried once per change of the files, whether it works or not. */
        memcpy(r->built_time, r->seen_time, sizeof(r->built_time));
        PipelineHandles fresh;
        bool ok = r->compute ? build_compute(ctx, r, r->owner->layout, false, &fresh)
                             : build_graphics(ctx, r, r->owner->layout, false, &fresh);
        if (!ok) continue;
        PipelineHandles old;
        old.handle = r->owner->handle;
        memcpy(old.faces, r->owner->faces, sizeof(old.faces));
        destroy_handles(ctx, &old);
        set_handles(r->owner, &fresh);
        ++rebuilt;
    }
    return rebuilt;
}

/* The start of the data vkGetPipelineCacheData gives (the Vulkan spec's
 * VkPipelineCacheHeaderVersionOne, read field by field: older headers, like
 * some NDKs', don't have the struct). */
static bool cache_header_matches(const GpuContext* ctx, const uint8_t* data, size_t size) {
    if (size < 16 + VK_UUID_SIZE) return false;
    uint32_t length, version, vendor, device;
    memcpy(&length, data, 4);
    memcpy(&version, data + 4, 4);
    memcpy(&vendor, data + 8, 4);
    memcpy(&device, data + 12, 4);
    return length >= 16 + VK_UUID_SIZE && version == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
           vendor == ctx->properties.vendorID && device == ctx->properties.deviceID &&
           memcmp(data + 16, ctx->properties.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

/* Beyond this, the file is mostly leftovers of shaders since changed (a
 * cache only grows): it's started afresh. */
#define PIPELINE_CACHE_MAX_BYTES (64u * 1024u * 1024u)

void pipeline_cache_open(GpuContext* ctx, const char* dir) {
    ctx->pipeline_cache_path[0] = '\0';
    if (dir && dir[0]) {
        snprintf(ctx->pipeline_cache_path, sizeof(ctx->pipeline_cache_path), "%s/pipeline_cache.bin", dir);
    }
    size_t size = 0;
    uint8_t* data = ctx->pipeline_cache_path[0] ? file_read_all(ctx->pipeline_cache_path, &size) : NULL;
    /* Drivers are meant to check the data themselves, but some have crashed
     * on another device's: the header is checked here first. */
    if (data && (size > PIPELINE_CACHE_MAX_BYTES || !cache_header_matches(ctx, data, size))) {
        LOG_INFO("Pipeline cache: %s is from another device or driver, or too big: starting afresh",
                 ctx->pipeline_cache_path);
        free(data);
        data = NULL;
        size = 0;
    } else if (data) {
        LOG_INFO("Pipeline cache: %zu bytes from %s", size, ctx->pipeline_cache_path);
    } else if (ctx->pipeline_cache_path[0]) {
        LOG_INFO("Pipeline cache: none yet (%s)", ctx->pipeline_cache_path);
    }
    VkPipelineCacheCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
        .initialDataSize = data ? size : 0,
        .pInitialData = data,
    };
    VK_CHECK(vkCreatePipelineCache(ctx->device, &info, NULL, &ctx->pipeline_cache));
    free(data);
    ctx->pipeline_cache_saved_size = size;
}

void pipeline_cache_save(GpuContext* ctx, bool only_if_grown) {
    if (!ctx->pipeline_cache || !ctx->pipeline_cache_path[0]) return;
    size_t size = 0;
    if (vkGetPipelineCacheData(ctx->device, ctx->pipeline_cache, &size, NULL) != VK_SUCCESS || size == 0) return;
    if (only_if_grown && size <= ctx->pipeline_cache_saved_size) return;
    void* data = malloc(size);
    if (!data) return;
    /* VK_INCOMPLETE if it grew in between: what fits is still valid. */
    VkResult result = vkGetPipelineCacheData(ctx->device, ctx->pipeline_cache, &size, data);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
        free(data);
        return;
    }
    /* Written next to it, then renamed over it: a run that stops halfway
     * leaves the old file whole. */
    char temporary[sizeof(ctx->pipeline_cache_path) + 8];
    snprintf(temporary, sizeof(temporary), "%s.tmp", ctx->pipeline_cache_path);
    FILE* file = fopen(temporary, "wb");
    bool written = file && fwrite(data, 1, size, file) == size;
    if (file && fclose(file) != 0) written = false;
    free(data);
    if (!written || rename(temporary, ctx->pipeline_cache_path) != 0) {
        remove(temporary);
        LOG_WARN("Pipeline cache: could not write %s", ctx->pipeline_cache_path);
        return;
    }
    ctx->pipeline_cache_saved_size = size;
    LOG_INFO("Pipeline cache: saved %zu bytes", size);
}

void pipeline_cache_close(GpuContext* ctx) {
    if (!ctx->pipeline_cache) return;
    pipeline_cache_save(ctx, true);
    vkDestroyPipelineCache(ctx->device, ctx->pipeline_cache, NULL);
    ctx->pipeline_cache = VK_NULL_HANDLE;
}
