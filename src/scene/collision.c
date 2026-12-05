#include "scene/collision.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"

#define MAX_GRID_SIDE 1024u
/* About this many triangles per column, on average over the ground area
 * (columns with walls hold more). */
#define TRIANGLES_PER_CELL 16.0f

static void* checked_malloc(size_t size) {
    void* p = malloc(size ? size : 1);
    if (!p) FATAL("Out of memory");
    return p;
}

static uint32_t clamp_cell(float v, uint32_t n) {
    if (!(v > 0.0f)) return 0; /* also NaN */
    uint32_t i = (uint32_t)v;
    return i < n ? i : n - 1;
}

bool collision_mesh_build(CollisionMesh* m, const Vec3* positions, const uint32_t* indices, uint32_t index_count) {
    memset(m, 0, sizeof(*m));
    uint32_t capacity = index_count / 3;
    if (capacity == 0) return false;
    m->triangles = checked_malloc(sizeof(CollisionTriangle) * capacity);
    for (uint32_t i = 0; i + 2 < index_count; i += 3) {
        Vec3 a = positions[indices[i]], b = positions[indices[i + 1]], c = positions[indices[i + 2]];
        Vec3 n = vec3_cross(vec3_sub(b, a), vec3_sub(c, a));
        float length = vec3_length(n);
        if (!(length > 1e-12f)) continue; /* degenerate: no area, no normal */
        CollisionTriangle* t = &m->triangles[m->triangle_count++];
        *t = (CollisionTriangle){a, b, c, vec3_scale(n, 1.0f / length)};
        Vec3 corners[3] = {a, b, c};
        for (int k = 0; k < 3; ++k) {
            if (m->triangle_count == 1 && k == 0) m->bounds_min = m->bounds_max = a;
            m->bounds_min = vec3(fminf(m->bounds_min.x, corners[k].x), fminf(m->bounds_min.y, corners[k].y),
                                 fminf(m->bounds_min.z, corners[k].z));
            m->bounds_max = vec3(fmaxf(m->bounds_max.x, corners[k].x), fmaxf(m->bounds_max.y, corners[k].y),
                                 fmaxf(m->bounds_max.z, corners[k].z));
        }
    }
    if (m->triangle_count == 0) {
        collision_mesh_free(m);
        return false;
    }

    /* Columns sized for about TRIANGLES_PER_CELL triangles each, if they
     * were spread evenly over the ground. */
    float width = fmaxf(m->bounds_max.x - m->bounds_min.x, 1e-6f);
    float depth = fmaxf(m->bounds_max.z - m->bounds_min.z, 1e-6f);
    m->cell = sqrtf(width * depth * TRIANGLES_PER_CELL / (float)m->triangle_count);
    m->cell = fmaxf(m->cell, fmaxf(width, depth) / (float)MAX_GRID_SIDE);
    m->nx = (uint32_t)ceilf(width / m->cell);
    m->nz = (uint32_t)ceilf(depth / m->cell);
    m->nx = m->nx < 1 ? 1 : m->nx > MAX_GRID_SIDE ? MAX_GRID_SIDE : m->nx;
    m->nz = m->nz < 1 ? 1 : m->nz > MAX_GRID_SIDE ? MAX_GRID_SIDE : m->nz;
    uint32_t cells = m->nx * m->nz;

    /* Two passes: count each column's triangles, then (after a running sum
     * turns counts into starts) fill them in. */
    m->cell_start = calloc(cells + 1, sizeof(uint32_t));
    if (!m->cell_start) FATAL("Out of memory");
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t i = 0; i < m->triangle_count; ++i) {
            const CollisionTriangle* t = &m->triangles[i];
            float lo_x = fminf(t->a.x, fminf(t->b.x, t->c.x)), hi_x = fmaxf(t->a.x, fmaxf(t->b.x, t->c.x));
            float lo_z = fminf(t->a.z, fminf(t->b.z, t->c.z)), hi_z = fmaxf(t->a.z, fmaxf(t->b.z, t->c.z));
            uint32_t x0 = clamp_cell((lo_x - m->bounds_min.x) / m->cell, m->nx);
            uint32_t x1 = clamp_cell((hi_x - m->bounds_min.x) / m->cell, m->nx);
            uint32_t z0 = clamp_cell((lo_z - m->bounds_min.z) / m->cell, m->nz);
            uint32_t z1 = clamp_cell((hi_z - m->bounds_min.z) / m->cell, m->nz);
            for (uint32_t z = z0; z <= z1; ++z) {
                for (uint32_t x = x0; x <= x1; ++x) {
                    uint32_t cell = z * m->nx + x;
                    if (pass == 0) ++m->cell_start[cell + 1];
                    else m->cell_items[m->cell_start[cell]++] = i;
                }
            }
        }
        if (pass == 0) {
            for (uint32_t c = 0; c < cells; ++c) m->cell_start[c + 1] += m->cell_start[c];
            m->cell_items = checked_malloc(sizeof(uint32_t) * m->cell_start[cells]);
        } else {
            /* Filling moved each start to the next column's: shift back. */
            for (uint32_t c = cells; c > 0; --c) m->cell_start[c] = m->cell_start[c - 1];
            m->cell_start[0] = 0;
        }
    }
    m->stamps = calloc(m->triangle_count, sizeof(uint32_t));
    if (!m->stamps) FATAL("Out of memory");
    LOG_INFO("Collision mesh: %u triangles in %ux%u columns of %.3g", m->triangle_count, m->nx, m->nz, m->cell);
    return true;
}

void collision_mesh_free(CollisionMesh* m) {
    free(m->triangles);
    free(m->cell_start);
    free(m->cell_items);
    free(m->stamps);
    memset(m, 0, sizeof(*m));
}

Vec3 collision_closest_point_on_triangle(Vec3 p, Vec3 a, Vec3 b, Vec3 c) {
    /* Which of the triangle's regions p projects into: a corner, an edge, or
     * the inside, from the signs of a few dot products. */
    Vec3 ab = vec3_sub(b, a), ac = vec3_sub(c, a), ap = vec3_sub(p, a);
    float d1 = vec3_dot(ab, ap), d2 = vec3_dot(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) return a;
    Vec3 bp = vec3_sub(p, b);
    float d3 = vec3_dot(ab, bp), d4 = vec3_dot(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) return b;
    float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) return vec3_add(a, vec3_scale(ab, d1 / (d1 - d3)));
    Vec3 cp = vec3_sub(p, c);
    float d5 = vec3_dot(ab, cp), d6 = vec3_dot(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) return c;
    float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) return vec3_add(a, vec3_scale(ac, d2 / (d2 - d6)));
    float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
        return vec3_add(b, vec3_scale(vec3_sub(c, b), (d4 - d3) / ((d4 - d3) + (d5 - d6))));
    }
    /* Inside: barycentric coordinates from the areas. */
    float denom = 1.0f / (va + vb + vc);
    return vec3_add(a, vec3_add(vec3_scale(ab, vb * denom), vec3_scale(ac, vc * denom)));
}

float collision_ray_triangle(Vec3 origin, Vec3 dir, float max_t, Vec3 a, Vec3 b, Vec3 c) {
    /* Solve origin + t dir = a + u (b - a) + v (c - a) with Cramer's rule. */
    Vec3 e1 = vec3_sub(b, a), e2 = vec3_sub(c, a);
    Vec3 p = vec3_cross(dir, e2);
    float det = vec3_dot(e1, p);
    if (fabsf(det) < 1e-12f) return -1.0f; /* the ray runs along the triangle's plane */
    float inv = 1.0f / det;
    Vec3 s = vec3_sub(origin, a);
    float u = vec3_dot(s, p) * inv;
    if (u < 0.0f || u > 1.0f) return -1.0f;
    Vec3 q = vec3_cross(s, e1);
    float v = vec3_dot(dir, q) * inv;
    if (v < 0.0f || u + v > 1.0f) return -1.0f;
    float t = vec3_dot(e2, q) * inv;
    return t >= 0.0f && t <= max_t ? t : -1.0f;
}

/* Tests the triangles of one column against the ray, keeping the nearest. */
static void ray_cell(CollisionMesh* m, uint32_t cell, Vec3 origin, Vec3 dir, float* best_t, int64_t* best) {
    for (uint32_t k = m->cell_start[cell]; k < m->cell_start[cell + 1]; ++k) {
        uint32_t i = m->cell_items[k];
        if (m->stamps[i] == m->query) continue;
        m->stamps[i] = m->query;
        const CollisionTriangle* t = &m->triangles[i];
        float hit = collision_ray_triangle(origin, dir, *best_t, t->a, t->b, t->c);
        if (hit >= 0.0f && hit <= *best_t) {
            *best_t = hit;
            *best = i;
        }
    }
}

bool collision_raycast(CollisionMesh* m, Vec3 origin, Vec3 dir, float max_t, float* t_out, Vec3* normal_out) {
    if (m->triangle_count == 0 || !(max_t > 0.0f)) return false;
    ++m->query;
    /* The part of the ray over the grid (x and z only: columns are endless
     * upwards and downwards). */
    float t0 = 0.0f, t1 = max_t;
    float o[2] = {origin.x, origin.z}, d[2] = {dir.x, dir.z};
    float lo[2] = {m->bounds_min.x, m->bounds_min.z}, hi[2] = {m->bounds_max.x, m->bounds_max.z};
    for (int k = 0; k < 2; ++k) {
        if (fabsf(d[k]) < 1e-12f) {
            if (o[k] < lo[k] || o[k] > hi[k]) return false;
        } else {
            float a = (lo[k] - o[k]) / d[k], b = (hi[k] - o[k]) / d[k];
            t0 = fmaxf(t0, fminf(a, b));
            t1 = fminf(t1, fmaxf(a, b));
        }
    }
    if (t0 > t1) return false;

    /* Walk the columns the ray crosses in order (a 2D DDA, Amanatides and
     * Woo): each step moves to the neighbour across whichever column side,
     * x or z, the ray reaches first. Once a hit is nearer than where the ray
     * leaves the current column, nothing further on can beat it. */
    float start_x = (origin.x + dir.x * t0 - m->bounds_min.x) / m->cell;
    float start_z = (origin.z + dir.z * t0 - m->bounds_min.z) / m->cell;
    int32_t x = (int32_t)clamp_cell(start_x, m->nx), z = (int32_t)clamp_cell(start_z, m->nz);
    int32_t step_x = dir.x > 0.0f ? 1 : -1, step_z = dir.z > 0.0f ? 1 : -1;
    float next_x = fabsf(dir.x) < 1e-12f ? INFINITY
                                         : (m->bounds_min.x + (float)(x + (step_x > 0)) * m->cell - origin.x) / dir.x;
    float next_z = fabsf(dir.z) < 1e-12f ? INFINITY
                                         : (m->bounds_min.z + (float)(z + (step_z > 0)) * m->cell - origin.z) / dir.z;
    float delta_x = fabsf(dir.x) < 1e-12f ? INFINITY : m->cell / fabsf(dir.x);
    float delta_z = fabsf(dir.z) < 1e-12f ? INFINITY : m->cell / fabsf(dir.z);
    float best_t = max_t;
    int64_t best = -1;
    for (;;) {
        ray_cell(m, (uint32_t)z * m->nx + (uint32_t)x, origin, dir, &best_t, &best);
        float leave = fminf(next_x, next_z);
        if (best >= 0 && best_t <= leave) break;
        if (leave > t1) break;
        if (next_x < next_z) {
            x += step_x;
            next_x += delta_x;
        } else {
            z += step_z;
            next_z += delta_z;
        }
        if (x < 0 || z < 0 || x >= (int32_t)m->nx || z >= (int32_t)m->nz) break;
    }
    if (best < 0) return false;
    *t_out = best_t;
    Vec3 n = m->triangles[best].normal;
    *normal_out = vec3_dot(n, dir) > 0.0f ? vec3_neg(n) : n;
    return true;
}

/* Pushes a sphere (centre feet + up * height) sideways out of the triangles
 * it overlaps, moving *feet. */
static void push_sphere_out(CollisionMesh* m, const CharacterShape* s, Vec3* feet, float height) {
    float r = s->radius;
    Vec3 center = vec3_add(*feet, vec3(0.0f, height, 0.0f));
    uint32_t x0 = clamp_cell((center.x - r - m->bounds_min.x) / m->cell, m->nx);
    uint32_t x1 = clamp_cell((center.x + r - m->bounds_min.x) / m->cell, m->nx);
    uint32_t z0 = clamp_cell((center.z - r - m->bounds_min.z) / m->cell, m->nz);
    uint32_t z1 = clamp_cell((center.z + r - m->bounds_min.z) / m->cell, m->nz);
    if (center.x + r < m->bounds_min.x || center.x - r > m->bounds_max.x || center.z + r < m->bounds_min.z ||
        center.z - r > m->bounds_max.z) {
        return; /* off the mesh */
    }
    ++m->query;
    for (uint32_t z = z0; z <= z1; ++z) {
        for (uint32_t x = x0; x <= x1; ++x) {
            uint32_t cell = z * m->nx + x;
            for (uint32_t k = m->cell_start[cell]; k < m->cell_start[cell + 1]; ++k) {
                uint32_t i = m->cell_items[k];
                if (m->stamps[i] == m->query) continue;
                m->stamps[i] = m->query;
                const CollisionTriangle* t = &m->triangles[i];
                Vec3 q = collision_closest_point_on_triangle(center, t->a, t->b, t->c);
                Vec3 d = vec3_sub(center, q);
                float distance2 = vec3_dot(d, d);
                if (distance2 >= r * r) continue;
                /* Ground it can step onto is the floor ray's business. Flat
                 * surfaces higher up (a table's top or underside, a ledge)
                 * block it like walls. */
                if (fabsf(t->normal.y) >= s->max_slope && q.y <= feet->y + s->step_height) continue;
                /* Out along the way from the triangle to the centre, kept
                 * level; right on the triangle, along its normal. */
                Vec3 away = vec3(d.x, 0.0f, d.z);
                float level = vec3_length(away);
                if (level < 1e-6f) {
                    away = vec3(t->normal.x, 0.0f, t->normal.z);
                    level = vec3_length(away);
                    if (level < 1e-6f) continue;
                }
                float depth = r - sqrtf(distance2);
                Vec3 push = vec3_scale(away, depth / level);
                *feet = vec3_add(*feet, push);
                center = vec3_add(center, push);
            }
        }
    }
}

Vec3 collision_move_character(CollisionMesh* m, const CharacterShape* s, Vec3 feet, Vec3 move,
                              float* vertical_speed, float dt, bool* on_ground) {
    move.y = 0.0f;
    float r = s->radius;
    /* The spheres: the lowest just above step_height, then every radius up
     * to the top. */
    float lowest = s->step_height + r, highest = fmaxf(lowest, s->height - r);
    int spheres = 1 + (int)ceilf((highest - lowest) / r);
    int steps = (int)ceilf(vec3_length(move) / (0.5f * r));
    steps = steps < 1 ? 1 : steps > 32 ? 32 : steps;
    Vec3 step = vec3_scale(move, 1.0f / (float)steps);
    for (int i = 0; i < steps; ++i) {
        feet = vec3_add(feet, step);
        /* A few rounds: pushing out of one wall can push into another (in a
         * corner). */
        for (int round = 0; round < 3; ++round) {
            for (int k = 0; k < spheres; ++k) {
                float h = spheres > 1 ? lowest + (highest - lowest) * (float)k / (float)(spheres - 1) : lowest;
                push_sphere_out(m, s, &feet, h);
            }
        }
    }

    /* The floor. Standing, it follows the ground down to step_height below;
     * falling, as far as it falls this frame. */
    bool standing = *vertical_speed == 0.0f;
    float speed = *vertical_speed - s->gravity * dt;
    float drop = fmaxf(0.0f, -speed * dt);
    float below = fmaxf(standing ? s->step_height : 0.0f, drop);
    for (int attempt = 0; attempt < 3; ++attempt) {
        Vec3 origin = vec3_add(feet, vec3(0.0f, s->step_height, 0.0f));
        float t;
        Vec3 n;
        if (!collision_raycast(m, origin, vec3(0.0f, -1.0f, 0.0f), s->step_height + below, &t, &n)) break;
        float ground = origin.y - t;
        if (n.y >= s->max_slope) {
            feet.y = ground;
            *vertical_speed = 0.0f;
            *on_ground = true;
            return feet;
        }
        Vec3 downhill = vec3(n.x, 0.0f, n.z);
        float level = vec3_length(downhill);
        downhill = level > 1e-6f ? vec3_scale(downhill, 1.0f / level) : vec3(0.0f, 0.0f, 0.0f);
        if (ground > feet.y && attempt < 2) {
            /* A steep slope over the feet: they poke into its foot (the
             * spheres keep the body out, but start above step_height). Step
             * back out downhill, at least as far as it rises, and look
             * again. */
            feet = vec3_add(feet, vec3_scale(downhill, ground - feet.y));
            continue;
        }
        /* On a slope too steep to stand on: slide down it, falling, without
         * sinking in. */
        feet = vec3_add(feet, vec3_scale(downhill, drop));
        feet.y = fmaxf(feet.y - drop, ground);
        *vertical_speed = speed;
        *on_ground = false;
        return feet;
    }
    feet.y -= drop;
    *vertical_speed = speed;
    *on_ground = false;
    return feet;
}
