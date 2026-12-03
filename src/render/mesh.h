#ifndef ENGINE_MESH_H
#define ENGINE_MESH_H

#include "render/gpu_resources.h"

typedef struct Vertex {
    float position[3];
    float normal[3];
    float color[3];
} Vertex;

typedef struct Mesh {
    GpuBuffer vertex_buffer;
    GpuBuffer index_buffer;
    uint32_t index_count;
} Mesh;

/* Vertex layout description for building pipelines that consume `Vertex`. */
extern const VkVertexInputBindingDescription k_vertex_binding;
extern const VkVertexInputAttributeDescription k_vertex_attributes[3];

void mesh_create(GpuContext* ctx, const Vertex* vertices, uint32_t vertex_count, const uint32_t* indices,
                 uint32_t index_count, Mesh* out);
void mesh_destroy(GpuContext* ctx, Mesh* mesh);

/* Unit cube centred on the origin with flat per-face normals and a colour per face. */
void mesh_create_cube(GpuContext* ctx, Mesh* out);

#endif
