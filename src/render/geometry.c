#include "render/geometry.h"

uint32_t geometry_add_cube(ModelBuilder* b, float size, uint32_t material) {
    /* Each face: outward normal n and in-plane axes u, v with cross(u, v) == n,
     * so the corners below wind counter-clockwise when seen from outside. */
    static const struct { Vec3 n, u, v; } faces[6] = {
        {{ 1, 0, 0}, { 0, 0,-1}, {0, 1, 0}},
        {{-1, 0, 0}, { 0, 0, 1}, {0, 1, 0}},
        {{ 0, 1, 0}, { 1, 0, 0}, {0, 0,-1}},
        {{ 0,-1, 0}, { 1, 0, 0}, {0, 0, 1}},
        {{ 0, 0, 1}, { 1, 0, 0}, {0, 1, 0}},
        {{ 0, 0,-1}, {-1, 0, 0}, {0, 1, 0}},
    };
    /* Corner signs along u and v, and matching UVs (v points down in images). */
    static const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    static const float uvs[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};

    float h = size * 0.5f;
    Vertex vertices[24];
    uint32_t indices[36];
    for (uint32_t f = 0; f < 6; ++f) {
        for (uint32_t c = 0; c < 4; ++c) {
            Vec3 p = vec3_scale(faces[f].n, h);
            p = vec3_add(p, vec3_scale(faces[f].u, h * corners[c][0]));
            p = vec3_add(p, vec3_scale(faces[f].v, h * corners[c][1]));
            vertices[f * 4 + c] = (Vertex){
                .position = {p.x, p.y, p.z},
                .normal = {faces[f].n.x, faces[f].n.y, faces[f].n.z},
                .uv = {uvs[c][0], uvs[c][1]},
                .color = {1, 1, 1, 1},
            };
        }
        static const uint32_t quad[6] = {0, 1, 2, 2, 3, 0};
        for (uint32_t i = 0; i < 6; ++i) indices[f * 6 + i] = f * 4 + quad[i];
    }
    return model_builder_add_primitive(b, vertices, 24, indices, 36, material);
}

uint32_t geometry_add_plane(ModelBuilder* b, float size, float uv_repeat, uint32_t material) {
    float h = size * 0.5f;
    Vertex vertices[4] = {
        {.position = {-h, 0, h}, .normal = {0, 1, 0}, .uv = {0, uv_repeat}, .color = {1, 1, 1, 1}},
        {.position = {h, 0, h}, .normal = {0, 1, 0}, .uv = {uv_repeat, uv_repeat}, .color = {1, 1, 1, 1}},
        {.position = {h, 0, -h}, .normal = {0, 1, 0}, .uv = {uv_repeat, 0}, .color = {1, 1, 1, 1}},
        {.position = {-h, 0, -h}, .normal = {0, 1, 0}, .uv = {0, 0}, .color = {1, 1, 1, 1}},
    };
    uint32_t indices[6] = {0, 1, 2, 2, 3, 0};
    return model_builder_add_primitive(b, vertices, 4, indices, 6, material);
}
