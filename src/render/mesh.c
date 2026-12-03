#include "render/mesh.h"

#include <stddef.h>

#include "math/vmath.h"

const VkVertexInputBindingDescription k_vertex_binding = {
    .binding = 0,
    .stride = sizeof(Vertex),
    .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
};

const VkVertexInputAttributeDescription k_vertex_attributes[3] = {
    {.location = 0, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT, .offset = offsetof(Vertex, position)},
    {.location = 1, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT, .offset = offsetof(Vertex, normal)},
    {.location = 2, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT, .offset = offsetof(Vertex, color)},
};

void mesh_create(GpuContext* ctx, const Vertex* vertices, uint32_t vertex_count, const uint32_t* indices,
                 uint32_t index_count, Mesh* out) {
    gpu_buffer_create_device_local(ctx, vertices, sizeof(Vertex) * vertex_count, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                   &out->vertex_buffer);
    gpu_buffer_create_device_local(ctx, indices, sizeof(uint32_t) * index_count, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                   &out->index_buffer);
    out->index_count = index_count;
}

void mesh_destroy(GpuContext* ctx, Mesh* mesh) {
    gpu_buffer_destroy(ctx, &mesh->vertex_buffer);
    gpu_buffer_destroy(ctx, &mesh->index_buffer);
    mesh->index_count = 0;
}

void mesh_create_cube(GpuContext* ctx, Mesh* out) {
    /* Each face: outward normal n, and in-plane axes u, v with cross(u, v) == n,
     * so the corners below wind counter-clockwise when seen from outside. */
    static const struct { Vec3 n, u, v, color; } faces[6] = {
        {{ 1, 0, 0}, { 0, 0,-1}, {0, 1, 0}, {0.90f, 0.30f, 0.25f}}, /* +X red    */
        {{-1, 0, 0}, { 0, 0, 1}, {0, 1, 0}, {0.25f, 0.75f, 0.85f}}, /* -X cyan   */
        {{ 0, 1, 0}, { 1, 0, 0}, {0, 0,-1}, {0.35f, 0.85f, 0.35f}}, /* +Y green  */
        {{ 0,-1, 0}, { 1, 0, 0}, {0, 0, 1}, {0.85f, 0.35f, 0.85f}}, /* -Y purple */
        {{ 0, 0, 1}, { 1, 0, 0}, {0, 1, 0}, {0.30f, 0.45f, 0.95f}}, /* +Z blue   */
        {{ 0, 0,-1}, {-1, 0, 0}, {0, 1, 0}, {0.95f, 0.80f, 0.25f}}, /* -Z yellow */
    };
    static const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};

    Vertex vertices[24];
    uint32_t indices[36];
    for (uint32_t f = 0; f < 6; ++f) {
        for (uint32_t c = 0; c < 4; ++c) {
            Vec3 p = vec3_scale(faces[f].n, 0.5f);
            p = vec3_add(p, vec3_scale(faces[f].u, 0.5f * corners[c][0]));
            p = vec3_add(p, vec3_scale(faces[f].v, 0.5f * corners[c][1]));
            vertices[f * 4 + c] = (Vertex){
                .position = {p.x, p.y, p.z},
                .normal = {faces[f].n.x, faces[f].n.y, faces[f].n.z},
                .color = {faces[f].color.x, faces[f].color.y, faces[f].color.z},
            };
        }
        static const uint32_t quad[6] = {0, 1, 2, 2, 3, 0};
        for (uint32_t i = 0; i < 6; ++i) indices[f * 6 + i] = f * 4 + quad[i];
    }
    mesh_create(ctx, vertices, 24, indices, 36, out);
}
