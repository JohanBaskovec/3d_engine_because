#include "scene/npc.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define NPC_STUCK_SECONDS 3.0f  /* no nearer the corner for this long: plan again */
#define NPC_WAIT_MIN 1.0f       /* seconds it stands at a destination, at least... */
#define NPC_WAIT_MAX 4.0f       /* ...and at most */
#define NPC_RETRY_SECONDS 1.0f  /* after a plan that found no path */
#define NPC_NODES_MAX 8192      /* A*'s path, before it's straightened */
#define NPC_HORIZON 1.5f        /* seconds ahead it looks for collisions */

static float random_unit(uint32_t* rng) { return (float)(nav_random(rng) & 0xFFFFFF) / (float)0xFFFFFF; }

void npc_init(Npc* npc, const NavGrid* grid, int32_t start, float heading, float scale, uint32_t seed) {
    memset(npc, 0, sizeof(*npc));
    npc->character.position = grid->positions[start];
    npc->character.heading = heading;
    npc->character.scale = scale;
    npc->character.on_ground = true;
    npc->character.ground_body = -1;
    npc->character.clips[0].animation = npc->character.clips[1].animation = -1; /* no action clip playing */
    npc->rng = seed ? seed : 1;
    npc->component = grid->component[start];
    npc->pace = 0.7f + 0.4f * random_unit(&npc->rng); /* 0.7 to 1.1 of a walk */
    /* A short stand first, each its own, so they don't all set off at once. */
    npc->wait = NPC_WAIT_MAX * random_unit(&npc->rng);
}

/* Distance over the ground (x and z). */
static float flat_distance(Vec3 a, Vec3 b) {
    float dx = b.x - a.x, dz = b.z - a.z;
    return sqrtf(dx * dx + dz * dz);
}

bool npc_plan(Npc* npc, const NpcWorld* w) {
    const NavGrid* g = w->grid;
    npc->path_count = npc->next = 0;
    int32_t start = nav_nearest_node(g, npc->character.position, w->step_height, 3);
    if (start < 0) return false;
    npc->component = g->component[start];
    /* A destination worth walking to: of a few random ones, the first at
     * least 3 m (or 20 columns) away, else the farthest. */
    int32_t goal = -1;
    float far = fmaxf(3.0f, 20.0f * g->cell), best = -1.0f;
    for (int tries = 0; tries < 8; ++tries) {
        int32_t n = nav_random_node(g, npc->component, &npc->rng);
        if (n < 0) break;
        float d = flat_distance(g->positions[n], g->positions[start]);
        if (d > best) {
            best = d;
            goal = n;
        }
        if (d >= far) break;
    }
    if (goal < 0 || goal == start) return false;
    int32_t* nodes = malloc(sizeof(int32_t) * NPC_NODES_MAX);
    if (!nodes) return false;
    uint32_t count = nav_find_path(g, start, goal, nodes, NPC_NODES_MAX);
    if (count >= 2) npc->path_count = nav_smooth_path(g, nodes, count, w->step_height, npc->path, NPC_PATH_MAX);
    free(nodes);
    /* The first corner is where it started: walk to the second. */
    npc->next = 1;
    npc->stuck = 0.0f;
    npc->best = INFINITY;
    if (npc->path_count < 2) npc->path_count = 0;
    return npc->path_count > 0;
}

Vec2 npc_follow(Npc* npc, const NpcWorld* w, float dt, float* speed) {
    *speed = 0.0f;
    if (npc->wait > 0.0f) {
        npc->wait -= dt;
        return (Vec2){0.0f, 0.0f};
    }
    if (npc->path_count == 0 && !npc_plan(npc, w)) {
        npc->wait = NPC_RETRY_SECONDS;
        return (Vec2){0.0f, 0.0f};
    }
    Vec3 p = npc->character.position;
    /* Close enough to a corner: on to the next. A little more than the
     * body's radius, or one it can't quite reach (a turn too tight for its
     * walking arc) holds it up. */
    float reach = fmaxf(1.5f * w->radius, 0.75f * w->grid->cell);
    while (npc->next < npc->path_count && flat_distance(p, npc->path[npc->next]) < reach) {
        ++npc->next;
        npc->best = INFINITY;
        npc->stuck = 0.0f;
    }
    if (npc->next >= npc->path_count) {
        npc->path_count = 0;
        npc->wait = NPC_WAIT_MIN + (NPC_WAIT_MAX - NPC_WAIT_MIN) * random_unit(&npc->rng);
        return (Vec2){0.0f, 0.0f};
    }
    Vec3 corner = npc->path[npc->next];
    float distance = flat_distance(p, corner);
    /* Getting nowhere: plan again from here. */
    if (distance < npc->best - 0.05f * w->radius) {
        npc->best = distance;
        npc->stuck = 0.0f;
    } else if ((npc->stuck += dt) > NPC_STUCK_SECONDS) {
        npc->path_count = 0;
        return (Vec2){0.0f, 0.0f};
    }
    /* Slowing down for the last corner, over a few body widths. */
    *speed = 1.0f;
    if (npc->next + 1 == npc->path_count) *speed = fminf(1.0f, fmaxf(0.3f, distance / (6.0f * w->radius)));
    if (distance <= 0.0f) return (Vec2){0.0f, 0.0f};
    return (Vec2){(corner.x - p.x) / distance, (corner.z - p.z) / distance};
}

Vec2 npc_avoid(Vec3 position, Vec3 velocity, Vec2 desired, const Vec3* positions, const Vec3* velocities,
               uint32_t count, float radius, float height) {
    Vec2 push = {0.0f, 0.0f};
    float touch = 2.0f * radius; /* two bodies' centres when they touch */
    float wide = 1.5f * touch;   /* passing nearer than this is too close */
    /* To the right of where it's going (x, z): forward (0, -1), looking down
     * -Z, has +X on its right; (x, z) turned a quarter right is (-z, x). */
    float length = sqrtf(desired.x * desired.x + desired.y * desired.y);
    Vec2 right = length > 1e-6f ? (Vec2){-desired.y / length, desired.x / length} : (Vec2){1.0f, 0.0f};
    for (uint32_t i = 0; i < count; ++i) {
        if (fabsf(positions[i].y - position.y) > height) continue; /* another floor */
        Vec2 rel = {positions[i].x - position.x, positions[i].z - position.z};
        float distance = sqrtf(rel.x * rel.x + rel.y * rel.y);
        /* Separation: overlapping, straight apart. */
        if (distance < touch) {
            Vec2 away = distance > 1e-6f ? (Vec2){-rel.x / distance, -rel.y / distance} : right;
            float amount = 2.0f * (1.0f - distance / touch);
            push.x += away.x * amount;
            push.y += away.y * amount;
        }
        /* When will the two be closest, keeping their velocities, and how
         * close: rel + rel_v t is smallest at t = -(rel . rel_v) / |rel_v|^2. */
        Vec2 rel_v = {velocities[i].x - velocity.x, velocities[i].z - velocity.z};
        float vv = rel_v.x * rel_v.x + rel_v.y * rel_v.y;
        if (vv < 1e-8f) continue; /* not getting any nearer */
        float t = -(rel.x * rel_v.x + rel.y * rel_v.y) / vv;
        if (t <= 0.0f || t > NPC_HORIZON) continue; /* moving apart, or not soon */
        Vec2 closest = {rel.x + rel_v.x * t, rel.y + rel_v.y * t};
        float miss = sqrtf(closest.x * closest.x + closest.y * closest.y);
        if (miss >= wide) continue;
        /* Away from where the other will be at that moment. Head on, that's
         * (nearly) straight ahead, no help: to the right instead. */
        Vec2 away = miss > 0.1f * radius ? (Vec2){-closest.x / miss, -closest.y / miss} : right;
        float urgency = (1.0f - t / NPC_HORIZON) * (1.0f - miss / wide);
        push.x += away.x * 1.5f * urgency;
        push.y += away.y * 1.5f * urgency;
    }
    Vec2 out = {desired.x + push.x, desired.y + push.y};
    float out_length = sqrtf(out.x * out.x + out.y * out.y);
    if (out_length > 1.0f) out = (Vec2){out.x / out_length, out.y / out_length};
    return out;
}
