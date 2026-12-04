#include "render/geometry.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"

static Vec3 v3(const float* f) { return vec3(f[0], f[1], f[2]); }
static void store3(float* f, Vec3 v) {
    f[0] = v.x;
    f[1] = v.y;
    f[2] = v.z;
}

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
                /* u increases along the face's u axis; the image's "up" is +v. */
                .tangent = {faces[f].u.x, faces[f].u.y, faces[f].u.z, 1.0f},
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
        {.position = {-h, 0, h}, .uv = {0, uv_repeat}},
        {.position = {h, 0, h}, .uv = {uv_repeat, uv_repeat}},
        {.position = {h, 0, -h}, .uv = {uv_repeat, 0}},
        {.position = {-h, 0, -h}, .uv = {0, 0}},
    };
    for (int i = 0; i < 4; ++i) {
        store3(vertices[i].normal, vec3(0, 1, 0));
        vertices[i].color[0] = vertices[i].color[1] = vertices[i].color[2] = vertices[i].color[3] = 1.0f;
        vertices[i].tangent[0] = 1.0f; /* u increases along +X */
        vertices[i].tangent[3] = 1.0f;
    }
    uint32_t indices[6] = {0, 1, 2, 2, 3, 0};
    return model_builder_add_primitive(b, vertices, 4, indices, 6, material);
}

uint32_t geometry_add_sphere(ModelBuilder* b, float radius, uint32_t segments, uint32_t rings, uint32_t material) {
    if (segments < 3) segments = 3;
    if (rings < 2) rings = 2;
    /* (segments + 1) columns: the seam column is duplicated so u can go 0..1. */
    uint32_t vertex_count = (segments + 1) * (rings + 1);
    uint32_t index_count = segments * rings * 6;
    Vertex* vertices = calloc(vertex_count, sizeof(Vertex));
    uint32_t* indices = malloc(sizeof(uint32_t) * index_count);
    if (!vertices || !indices) FATAL("Out of memory");

    for (uint32_t r = 0; r <= rings; ++r) {
        float v = (float)r / (float)rings;
        float theta = v * VM_PI; /* 0 at the north pole */
        for (uint32_t s = 0; s <= segments; ++s) {
            float u = (float)s / (float)segments;
            float phi = u * 2.0f * VM_PI;
            /* Seen from outside, u increases to the right (counter-clockwise from above). */
            Vec3 n = vec3(sinf(theta) * sinf(phi), cosf(theta), sinf(theta) * cosf(phi));
            Vertex* vert = &vertices[r * (segments + 1) + s];
            store3(vert->position, vec3_scale(n, radius));
            store3(vert->normal, n);
            vert->uv[0] = u;
            vert->uv[1] = v;
            vert->color[0] = vert->color[1] = vert->color[2] = vert->color[3] = 1.0f;
        }
    }
    uint32_t* idx = indices;
    for (uint32_t r = 0; r < rings; ++r) {
        for (uint32_t s = 0; s < segments; ++s) {
            uint32_t a = r * (segments + 1) + s; /* top-left */
            uint32_t c = a + segments + 1;        /* bottom-left */
            *idx++ = a; *idx++ = c; *idx++ = c + 1;
            *idx++ = c + 1; *idx++ = a + 1; *idx++ = a;
        }
    }
    geometry_compute_tangents(vertices, vertex_count, indices, index_count);
    uint32_t prim = model_builder_add_primitive(b, vertices, vertex_count, indices, index_count, material);
    free(vertices);
    free(indices);
    return prim;
}

void geometry_compute_normals(Vertex* vertices, uint32_t vertex_count, const uint32_t* indices,
                              uint32_t index_count) {
    for (uint32_t i = 0; i < vertex_count; ++i) memset(vertices[i].normal, 0, sizeof(vertices[i].normal));
    for (uint32_t i = 0; i + 2 < index_count; i += 3) {
        Vertex* v[3] = {&vertices[indices[i]], &vertices[indices[i + 1]], &vertices[indices[i + 2]]};
        Vec3 p0 = v3(v[0]->position), p1 = v3(v[1]->position), p2 = v3(v[2]->position);
        Vec3 n = vec3_cross(vec3_sub(p1, p0), vec3_sub(p2, p0)); /* length = 2x area */
        for (int k = 0; k < 3; ++k) store3(v[k]->normal, vec3_add(v3(v[k]->normal), n));
    }
    for (uint32_t i = 0; i < vertex_count; ++i) {
        Vec3 n = vec3_normalize(v3(vertices[i].normal));
        if (vec3_length(n) == 0.0f) n = vec3(0.0f, 1.0f, 0.0f);
        store3(vertices[i].normal, n);
    }
}

/* Any unit vector perpendicular to n. */
static Vec3 any_perpendicular(Vec3 n) {
    Vec3 axis = fabsf(n.x) < 0.9f ? vec3(1, 0, 0) : vec3(0, 1, 0);
    return vec3_normalize(vec3_cross(axis, n));
}

void geometry_compute_tangents(Vertex* vertices, uint32_t vertex_count, const uint32_t* indices,
                               uint32_t index_count) {
    /* Per vertex: summed dP/du (tangent) and dP/dv of the triangles around it. */
    Vec3* tan_u = calloc(vertex_count ? vertex_count : 1, sizeof(Vec3));
    Vec3* tan_v = calloc(vertex_count ? vertex_count : 1, sizeof(Vec3));
    if (!tan_u || !tan_v) FATAL("Out of memory");

    for (uint32_t i = 0; i + 2 < index_count; i += 3) {
        uint32_t i0 = indices[i], i1 = indices[i + 1], i2 = indices[i + 2];
        Vec3 e1 = vec3_sub(v3(vertices[i1].position), v3(vertices[i0].position));
        Vec3 e2 = vec3_sub(v3(vertices[i2].position), v3(vertices[i0].position));
        float du1 = vertices[i1].uv[0] - vertices[i0].uv[0], dv1 = vertices[i1].uv[1] - vertices[i0].uv[1];
        float du2 = vertices[i2].uv[0] - vertices[i0].uv[0], dv2 = vertices[i2].uv[1] - vertices[i0].uv[1];

        /* Solve e1 = du1*T + dv1*B, e2 = du2*T + dv2*B for T = dP/du, B = dP/dv. */
        float det = du1 * dv2 - du2 * dv1;
        if (fabsf(det) < 1e-12f) continue; /* degenerate UVs */
        float inv = 1.0f / det;
        Vec3 t = vec3_scale(vec3_sub(vec3_scale(e1, dv2), vec3_scale(e2, dv1)), inv);
        Vec3 bt = vec3_scale(vec3_sub(vec3_scale(e2, du1), vec3_scale(e1, du2)), inv);
        uint32_t tri[3] = {i0, i1, i2};
        for (int k = 0; k < 3; ++k) {
            tan_u[tri[k]] = vec3_add(tan_u[tri[k]], t);
            tan_v[tri[k]] = vec3_add(tan_v[tri[k]], bt);
        }
    }

    for (uint32_t i = 0; i < vertex_count; ++i) {
        Vec3 n = v3(vertices[i].normal);
        /* Gram-Schmidt: make the tangent perpendicular to the normal. */
        Vec3 t = vec3_sub(tan_u[i], vec3_scale(n, vec3_dot(n, tan_u[i])));
        t = vec3_length(t) > 1e-8f ? vec3_normalize(t) : any_perpendicular(n);
        /* glTF UVs have v pointing down the image, while normal maps store
         * +Y as "up" in the image. So the bitangent cross(n, t) should point
         * along -dP/dv; if it points along +dP/dv the UVs are mirrored. */
        float w = vec3_dot(vec3_cross(n, t), tan_v[i]) > 0.0f ? -1.0f : 1.0f;
        store3(vertices[i].tangent, t);
        vertices[i].tangent[3] = w;
    }
    free(tan_u);
    free(tan_v);
}
