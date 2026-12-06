#include "scene/navigation.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

const int8_t nav_direction_x[NAV_DIRECTIONS] = {1, 1, 0, -1, -1, -1, 0, 1};
const int8_t nav_direction_z[NAV_DIRECTIONS] = {0, 1, 1, 1, 0, -1, -1, -1};

#define NAV_MAX_COLUMNS (1u << 20)
#define NAV_MAX_SURFACES 16 /* surfaces a column's ray goes through, at most */

/* A floor found in a column while building: its height. */
typedef struct Floor {
    float y;
} Floor;

/* Whether a wall is within `radius` of point p (sideways, eight directions). */
static bool wall_near(CollisionMesh* mesh, Vec3 p, float radius) {
    for (int d = 0; d < NAV_DIRECTIONS; ++d) {
        Vec3 dir = vec3_normalize(vec3((float)nav_direction_x[d], 0.0f, (float)nav_direction_z[d]));
        float t;
        Vec3 normal;
        if (collision_raycast(mesh, p, dir, radius, &t, &normal)) return true;
    }
    return false;
}

/* The floors of the column whose middle is (x, z), highest first: every
 * surface a ray straight down meets, kept if it's flat enough, has room
 * above it (up to the surface met before it) and no wall too close. */
static uint32_t column_floors(CollisionMesh* mesh, const CharacterShape* shape, float x, float z, float top,
                              float bottom, Floor* out) {
    uint32_t count = 0;
    float above = INFINITY; /* the surface over the one found: the ceiling */
    float y = top;
    /* Just below a surface, to look for the next: small beside a body. */
    float nudge = 1e-3f * shape->height;
    /* Knee height (just over a step) and head height, for the walls. */
    float knee = shape->step_height + 0.1f * (shape->height - shape->step_height);
    float head = 0.9f * shape->height;
    for (int i = 0; i < NAV_MAX_SURFACES && y > bottom; ++i) {
        float t;
        Vec3 normal;
        if (!collision_raycast(mesh, vec3(x, y, z), vec3(0.0f, -1.0f, 0.0f), y - bottom, &t, &normal)) break;
        float hit = y - t;
        /* The normal is turned towards the ray's start: up, whichever way
         * the triangle faces. A floor seen from below (a slab's underside)
         * has the slab's top just above it: no room, so it's no floor. */
        bool flat = normal.y >= shape->max_slope;
        bool room = above - hit >= shape->height;
        if (flat && room && count < NAV_LAYERS) {
            Vec3 at = vec3(x, hit, z);
            bool clear = !wall_near(mesh, vec3_add(at, vec3(0.0f, knee, 0.0f)), shape->radius) &&
                         !wall_near(mesh, vec3_add(at, vec3(0.0f, head, 0.0f)), shape->radius);
            if (clear) out[count++] = (Floor){hit};
        }
        above = hit;
        y = hit - nudge;
    }
    return count;
}

/* Whether nothing stands between two floors' points just over a step above
 * the higher: anything lower is walked over, anything taller blocks. The
 * walls were looked for at knee height (wall_near), a little higher so a
 * step beside a floor doesn't count as one; this catches what's between
 * the two, like a kerb too thin for the rays down to meet. */
static bool passage_clear(CollisionMesh* mesh, const CharacterShape* shape, Vec3 a, Vec3 b) {
    float over = fmaxf(a.y, b.y) + shape->step_height + 0.05f * (shape->height - shape->step_height);
    Vec3 from = vec3(a.x, over, a.z), to = vec3(b.x, over, b.z);
    Vec3 d = vec3_sub(to, from);
    float length = vec3_length(d);
    if (length <= 0.0f) return true;
    float t;
    Vec3 normal;
    return !collision_raycast(mesh, from, vec3_scale(d, 1.0f / length), length, &t, &normal);
}

/* In column (x, z), the floor within a step of height y, nearest it; -1
 * if none. */
static int32_t floor_near(const NavGrid* g, int64_t x, int64_t z, float y, float step) {
    if (x < 0 || z < 0 || x >= (int64_t)g->nx || z >= (int64_t)g->nz) return -1;
    uint32_t i = (uint32_t)z * g->nx + (uint32_t)x;
    int32_t best = -1;
    float best_dy = step;
    for (uint32_t l = 0; l < g->column_count[i]; ++l) {
        uint32_t n = g->column_first[i] + l;
        float dy = fabsf(g->positions[n].y - y);
        if (dy <= best_dy) {
            best_dy = dy;
            best = (int32_t)n;
        }
    }
    return best;
}

/* Numbers each island of linked floors (a flood fill). */
static void find_components(NavGrid* g) {
    uint32_t* stack = malloc(sizeof(uint32_t) * (g->node_count ? g->node_count : 1));
    for (uint32_t n = 0; n < g->node_count; ++n) g->component[n] = UINT32_MAX;
    g->component_count = 0;
    for (uint32_t seed = 0; stack && seed < g->node_count; ++seed) {
        if (g->component[seed] != UINT32_MAX) continue;
        uint32_t c = g->component_count++, top = 0;
        g->component[seed] = c;
        stack[top++] = seed;
        while (top > 0) {
            uint32_t n = stack[--top];
            for (int d = 0; d < NAV_DIRECTIONS; ++d) {
                int32_t m = g->links[n][d];
                if (m >= 0 && g->component[m] == UINT32_MAX) {
                    g->component[m] = c;
                    stack[top++] = (uint32_t)m;
                }
            }
        }
    }
    free(stack);
}

bool nav_grid_build(NavGrid* g, CollisionMesh* mesh, const CharacterShape* shape, float cell) {
    memset(g, 0, sizeof(*g));
    if (!mesh || mesh->triangle_count == 0 || cell <= 0.0f) return false;
    Vec3 size = vec3_sub(mesh->bounds_max, mesh->bounds_min);
    /* Not more than about a million columns: wider ones for a huge level. */
    while ((size.x / cell + 1.0f) * (size.z / cell + 1.0f) > (float)NAV_MAX_COLUMNS) cell *= 1.5f;
    g->cell = cell;
    g->origin = mesh->bounds_min;
    g->nx = (uint32_t)ceilf(size.x / cell) + 1;
    g->nz = (uint32_t)ceilf(size.z / cell) + 1;
    uint32_t columns = g->nx * g->nz;
    g->column_first = malloc(sizeof(uint32_t) * columns);
    g->column_count = calloc(columns, 1);
    Floor* floors = malloc(sizeof(Floor) * NAV_LAYERS * columns);
    if (!g->column_first || !g->column_count || !floors) {
        free(floors);
        nav_grid_free(g);
        return false;
    }
    /* 1. Each column's floors. */
    float top = mesh->bounds_max.y + shape->height, bottom = mesh->bounds_min.y - shape->height;
    for (uint32_t z = 0; z < g->nz; ++z) {
        for (uint32_t x = 0; x < g->nx; ++x) {
            uint32_t i = z * g->nx + x;
            float cx = g->origin.x + ((float)x + 0.5f) * cell, cz = g->origin.z + ((float)z + 0.5f) * cell;
            g->column_count[i] = (uint8_t)column_floors(mesh, shape, cx, cz, top, bottom, floors + NAV_LAYERS * i);
            g->column_first[i] = g->node_count;
            g->node_count += g->column_count[i];
        }
    }
    if (g->node_count == 0) {
        free(floors);
        nav_grid_free(g);
        return false;
    }
    g->positions = malloc(sizeof(Vec3) * g->node_count);
    g->links = malloc(sizeof(*g->links) * g->node_count);
    g->component = malloc(sizeof(uint32_t) * g->node_count);
    if (!g->positions || !g->links || !g->component) {
        free(floors);
        nav_grid_free(g);
        return false;
    }
    for (uint32_t z = 0; z < g->nz; ++z) {
        for (uint32_t x = 0; x < g->nx; ++x) {
            uint32_t i = z * g->nx + x;
            float cx = g->origin.x + ((float)x + 0.5f) * cell, cz = g->origin.z + ((float)z + 0.5f) * cell;
            for (uint32_t l = 0; l < g->column_count[i]; ++l) {
                g->positions[g->column_first[i] + l] = vec3(cx, floors[NAV_LAYERS * i + l].y, cz);
            }
        }
    }
    free(floors);

    /* 2. Links: the straight ones first, as the diagonals need them. */
    for (uint32_t n = 0; n < g->node_count; ++n) {
        for (int d = 0; d < NAV_DIRECTIONS; ++d) g->links[n][d] = -1;
    }
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t z = 0; z < g->nz; ++z) {
            for (uint32_t x = 0; x < g->nx; ++x) {
                uint32_t i = z * g->nx + x;
                for (uint32_t l = 0; l < g->column_count[i]; ++l) {
                    uint32_t n = g->column_first[i] + l;
                    Vec3 p = g->positions[n];
                    for (int d = pass; d < NAV_DIRECTIONS; d += 2) { /* pass 0: straight, 1: diagonal */
                        int64_t ox = (int64_t)x + nav_direction_x[d], oz = (int64_t)z + nav_direction_z[d];
                        int32_t m = floor_near(g, ox, oz, p.y, shape->step_height);
                        if (m < 0) continue;
                        if (pass == 1) {
                            /* Both straight neighbours, linked to this one and to m. */
                            int32_t a = g->links[n][(d + 7) % NAV_DIRECTIONS], b = g->links[n][(d + 1) % NAV_DIRECTIONS];
                            if (a < 0 || b < 0) continue;
                            if (g->links[a][(d + 1) % NAV_DIRECTIONS] != m || g->links[b][(d + 7) % NAV_DIRECTIONS] != m) {
                                continue;
                            }
                        }
                        if (passage_clear(mesh, shape, p, g->positions[m])) g->links[n][d] = m;
                    }
                }
            }
        }
    }
    /* A link is kept only if it goes both ways (a step down a hair more
     * than a step from one side, say, isn't half walkable). */
    for (uint32_t n = 0; n < g->node_count; ++n) {
        for (int d = 0; d < NAV_DIRECTIONS; ++d) {
            int32_t m = g->links[n][d];
            if (m >= 0 && g->links[m][(d + 4) % NAV_DIRECTIONS] != (int32_t)n) g->links[n][d] = -1;
        }
    }
    find_components(g);
    return true;
}

void nav_grid_free(NavGrid* g) {
    free(g->column_first);
    free(g->column_count);
    free(g->positions);
    free(g->links);
    free(g->component);
    memset(g, 0, sizeof(*g));
}

int32_t nav_node_at(const NavGrid* g, Vec3 p, float reach) {
    if (g->node_count == 0) return -1;
    float fx = (p.x - g->origin.x) / g->cell, fz = (p.z - g->origin.z) / g->cell;
    if (fx < 0.0f || fz < 0.0f || fx >= (float)g->nx || fz >= (float)g->nz) return -1;
    uint32_t i = (uint32_t)fz * g->nx + (uint32_t)fx;
    if (g->column_count[i] == 0) return -1;
    /* Highest first: the first no higher than p + reach is the one under p. */
    for (uint32_t l = 0; l < g->column_count[i]; ++l) {
        uint32_t n = g->column_first[i] + l;
        if (g->positions[n].y <= p.y + reach) return (int32_t)n;
    }
    return (int32_t)(g->column_first[i] + g->column_count[i] - 1);
}

int32_t nav_nearest_node(const NavGrid* g, Vec3 p, float reach, uint32_t rings) {
    int32_t found = nav_node_at(g, p, reach);
    if (found >= 0) return found;
    float best = INFINITY;
    for (uint32_t r = 1; r <= rings && found < 0; ++r) {
        for (int32_t dz = -(int32_t)r; dz <= (int32_t)r; ++dz) {
            for (int32_t dx = -(int32_t)r; dx <= (int32_t)r; ++dx) {
                if (abs(dx) != (int32_t)r && abs(dz) != (int32_t)r) continue; /* the ring only */
                Vec3 q = vec3(p.x + (float)dx * g->cell, p.y, p.z + (float)dz * g->cell);
                int32_t n = nav_node_at(g, q, reach);
                if (n < 0) continue;
                Vec3 d = vec3_sub(g->positions[n], p);
                float distance = vec3_dot(d, d);
                if (distance < best) {
                    best = distance;
                    found = n;
                }
            }
        }
    }
    return found;
}

/* ---- A* ---- */

/* The open set: a binary heap of nodes ordered by f = g + h, smallest on top. */
typedef struct Heap {
    uint32_t* items;
    uint32_t count;
    const float* f;
} Heap;

static void heap_push(Heap* h, uint32_t n) {
    uint32_t i = h->count++;
    h->items[i] = n;
    while (i > 0) {
        uint32_t parent = (i - 1) / 2;
        if (h->f[h->items[parent]] <= h->f[h->items[i]]) break;
        uint32_t t = h->items[parent];
        h->items[parent] = h->items[i];
        h->items[i] = t;
        i = parent;
    }
}

static uint32_t heap_pop(Heap* h) {
    uint32_t top = h->items[0];
    h->items[0] = h->items[--h->count];
    uint32_t i = 0;
    for (;;) {
        uint32_t l = 2 * i + 1, r = l + 1, least = i;
        if (l < h->count && h->f[h->items[l]] < h->f[h->items[least]]) least = l;
        if (r < h->count && h->f[h->items[r]] < h->f[h->items[least]]) least = r;
        if (least == i) break;
        uint32_t t = h->items[least];
        h->items[least] = h->items[i];
        h->items[i] = t;
        i = least;
    }
    return top;
}

uint32_t nav_find_path(const NavGrid* g, int32_t start, int32_t goal, int32_t* out, uint32_t max) {
    if (start < 0 || goal < 0 || (uint32_t)start >= g->node_count || (uint32_t)goal >= g->node_count || max == 0) {
        return 0;
    }
    if (g->component[start] != g->component[goal]) return 0; /* different islands: no need to search */
    uint32_t n = g->node_count;
    float* cost = malloc(sizeof(float) * n);   /* g: the shortest way found from the start */
    float* f = malloc(sizeof(float) * n);      /* g + h, h the straight distance to the goal */
    int32_t* from = malloc(sizeof(int32_t) * n);
    uint8_t* closed = calloc(n, 1);
    /* A node can be pushed again when a shorter way to it is found (the old
     * entry is skipped when popped, as it's closed by then): at most once
     * per link. */
    Heap heap = {malloc(sizeof(uint32_t) * (n * NAV_DIRECTIONS + 1)), 0, f};
    uint32_t length = 0;
    if (!cost || !f || !from || !closed || !heap.items) goto done;
    for (uint32_t i = 0; i < n; ++i) cost[i] = INFINITY;
    Vec3 target = g->positions[goal];
    cost[start] = 0.0f;
    f[start] = vec3_length(vec3_sub(target, g->positions[start]));
    from[start] = -1;
    heap_push(&heap, (uint32_t)start);
    bool found = false;
    while (heap.count > 0) {
        uint32_t current = heap_pop(&heap);
        if (closed[current]) continue;
        if (current == (uint32_t)goal) {
            found = true;
            break;
        }
        closed[current] = 1;
        for (int d = 0; d < NAV_DIRECTIONS; ++d) {
            int32_t next = g->links[current][d];
            if (next < 0 || closed[next]) continue;
            float through = cost[current] + vec3_length(vec3_sub(g->positions[next], g->positions[current]));
            if (through < cost[next]) {
                cost[next] = through;
                /* The straight line never overestimates what's left (it's
                 * admissible): the first path to reach the goal is shortest. */
                f[next] = through + vec3_length(vec3_sub(target, g->positions[next]));
                from[next] = (int32_t)current;
                heap_push(&heap, (uint32_t)next);
            }
        }
    }
    if (found) {
        uint32_t steps = 0;
        for (int32_t at = goal; at >= 0; at = from[at]) ++steps;
        if (steps <= max) {
            length = steps;
            uint32_t i = steps;
            for (int32_t at = goal; at >= 0; at = from[at]) out[--i] = at;
        }
    }
done:
    free(cost), free(f), free(from), free(closed), free(heap.items);
    return length;
}

/* ---- Straight lines ---- */

/* Whether node m is n or linked to it. */
static bool linked(const NavGrid* g, int32_t n, int32_t m) {
    if (n == m) return true;
    for (int d = 0; d < NAV_DIRECTIONS; ++d) {
        if (g->links[n][d] == m) return true;
    }
    return false;
}

bool nav_line_clear(const NavGrid* g, int32_t a, int32_t b, float step_height) {
    Vec3 p = g->positions[a], q = g->positions[b];
    float dx = q.x - p.x, dz = q.z - p.z;
    float length = sqrtf(dx * dx + dz * dz);
    /* Samples a quarter of a cell apart: none skips a column the line
     * crosses by more than a corner, and every step lands in the same
     * column or a neighbour, which must be linked. */
    uint32_t steps = (uint32_t)ceilf(length / (0.25f * g->cell));
    int32_t at = a;
    for (uint32_t s = 1; s <= steps; ++s) {
        float t = (float)s / (float)steps;
        float x = p.x + dx * t, z = p.z + dz * t;
        int64_t cx = (int64_t)floorf((x - g->origin.x) / g->cell);
        int64_t cz = (int64_t)floorf((z - g->origin.z) / g->cell);
        int32_t next = floor_near(g, cx, cz, g->positions[at].y, step_height);
        if (next < 0 || !linked(g, at, next)) return false;
        at = next;
    }
    return at == b;
}

uint32_t nav_smooth_path(const NavGrid* g, const int32_t* path, uint32_t count, float step_height, Vec3* out,
                         uint32_t max) {
    if (count == 0 || max == 0) return 0;
    uint32_t n = 0;
    out[n++] = g->positions[path[0]];
    uint32_t i = 0;
    while (i + 1 < count && n < max) {
        /* The farthest point a straight walk from point i reaches. The next
         * point always does (it's linked). */
        uint32_t j = i + 1;
        for (uint32_t k = count - 1; k > i + 1; --k) {
            if (nav_line_clear(g, path[i], path[k], step_height)) {
                j = k;
                break;
            }
        }
        out[n++] = g->positions[path[j]];
        i = j;
    }
    return n;
}

uint32_t nav_random(uint32_t* state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *state = x;
}

int32_t nav_random_node(const NavGrid* g, uint32_t component, uint32_t* rng) {
    if (g->node_count == 0) return -1;
    /* A few random tries, then a walk from a random place: an island can
     * be a small part of the level. */
    for (int tries = 0; tries < 32; ++tries) {
        uint32_t n = nav_random(rng) % g->node_count;
        if (g->component[n] == component) return (int32_t)n;
    }
    uint32_t start = nav_random(rng) % g->node_count;
    for (uint32_t k = 0; k < g->node_count; ++k) {
        uint32_t n = (start + k) % g->node_count;
        if (g->component[n] == component) return (int32_t)n;
    }
    return -1;
}
