#include "scene/character.h"

#include <math.h>

#define TURN_RADIANS_PER_SECOND (2.0f * VM_PI) /* a full turn takes a second */
#define ACCELERATION 1.5f                      /* times the run speed, per second */
#define DECELERATION 3.0f                      /* stopping is quicker than starting */
#define SLOWEST_WALK_RATE 0.5f                 /* slower than this, legs look like slow motion */

bool character_find_gaits(const Model* model, CharacterGaits* out) {
    *out = (CharacterGaits){.idle = -1, .walk = -1, .run = -1, .root_node = -1};
    out->walk = model_find_animation(model, "walk");
    out->run = model_find_animation(model, "run");
    if (out->walk < 0 || out->run < 0 || out->walk == out->run) return false;
    const char* idle_names[] = {"idle", "survey", "stand"};
    for (uint32_t i = 0; i < sizeof(idle_names) / sizeof(idle_names[0]) && out->idle < 0; ++i) {
        out->idle = model_find_animation(model, idle_names[i]);
    }
    Gait walk = animation_measure_gait(model, out->walk);
    Gait run = animation_measure_gait(model, out->run);
    out->walk_speed = walk.speed;
    out->run_speed = run.speed;
    out->root_node = walk.root_node >= 0 ? walk.root_node : run.root_node;
    /* If the feet couldn't be measured, guess from the model's size: a walk
     * covers about its length a second, and a run more than twice that. */
    if (out->walk_speed <= 0.0f) {
        Vec3 size = vec3_sub(model->bounds_max, model->bounds_min);
        out->walk_speed = fmaxf(fmaxf(size.x, size.z), 1e-3f);
    }
    if (out->run_speed <= out->walk_speed * 1.2f) out->run_speed = out->walk_speed * 2.5f;
    return true;
}

/* Where the character is between its gaits: `walk` is how much walk (vs
 * idle) below the walk speed, `run` how much run (vs walk) above it, and
 * `rate` how fast the cycles play so the feet match the ground. */
typedef struct GaitMix {
    float walk, run, rate;
} GaitMix;

static GaitMix gait_mix(const CharacterGaits* g, float speed) {
    if (speed <= 0.0f) return (GaitMix){0.0f, 0.0f, 0.0f};
    if (speed < g->walk_speed) {
        /* Fading in from idle: playing the walk at speed / walk_speed would
         * keep the feet planted, but looks like slow motion, so not below
         * half speed (while it is mostly idle, the slip doesn't show). */
        float a = speed / g->walk_speed;
        return (GaitMix){a, 0.0f, fmaxf(a, SLOWEST_WALK_RATE)};
    }
    if (speed < g->run_speed) {
        /* The blend in step covers lerp(walk, run, w) per second at normal rate. */
        return (GaitMix){1.0f, (speed - g->walk_speed) / (g->run_speed - g->walk_speed), 1.0f};
    }
    return (GaitMix){1.0f, 1.0f, speed / g->run_speed};
}

/* The shorter way from angle a to angle b, in -pi..pi. */
static float angle_difference(float a, float b) {
    float d = fmodf(b - a, 2.0f * VM_PI);
    if (d > VM_PI) d -= 2.0f * VM_PI;
    if (d < -VM_PI) d += 2.0f * VM_PI;
    return d;
}

void character_update(Character* c, const CharacterGaits* gaits, const Model* model, Vec2 input, float target_speed,
                      float camera_yaw, float dt, CharacterBounds* bounds) {
    /* The push, turned from the camera's point of view into the world. */
    Vec3 forward = vec3(sinf(camera_yaw), 0.0f, -cosf(camera_yaw));
    Vec3 right = vec3(cosf(camera_yaw), 0.0f, sinf(camera_yaw));
    Vec3 push = vec3_add(vec3_scale(right, input.x), vec3_scale(forward, input.y));
    float amount = fminf(vec3_length(push), 1.0f);

    /* Turn towards it, at a limited rate, so the character walks round in
     * an arc rather than snapping. */
    if (amount > 0.1f) {
        float turn = angle_difference(c->heading, atan2f(push.x, push.z));
        float most = TURN_RADIANS_PER_SECOND * dt;
        c->heading += fmaxf(-most, fminf(most, turn));
        c->heading = fmodf(c->heading, 2.0f * VM_PI);
    }

    /* Speed up or slow down towards the speed asked for. */
    float wanted = amount * target_speed;
    float rate = (wanted > c->speed ? ACCELERATION : DECELERATION) * gaits->run_speed * dt;
    c->speed += fmaxf(-rate, fminf(rate, wanted - c->speed));
    if (c->speed < 1e-4f * gaits->run_speed) c->speed = 0.0f;

    /* Move along the heading: through the level, or kept inside the box. */
    Vec3 facing = vec3(sinf(c->heading), 0.0f, cosf(c->heading));
    Vec3 start = c->position;
    Vec3 move = vec3_scale(facing, c->speed * dt);
    Vec3 moved = vec3_add(start, move);
    if (bounds->level) {
        c->position = collision_move_character(bounds->level, &bounds->shape, start, move, &c->vertical_speed, dt,
                                               &c->on_ground);
    } else {
        c->position.x = fmaxf(bounds->lo.x, fminf(bounds->hi.x, moved.x));
        c->position.z = fmaxf(bounds->lo.z, fminf(bounds->hi.z, moved.z));
        c->on_ground = true;
    }
    if (dt > 0.0f && (c->position.x != moved.x || c->position.z != moved.z)) {
        /* Against an edge or a wall: only as fast as it got forward, so its
         * legs don't keep walking on the spot. (Sliding along a wall still
         * counts what it gets forward.) */
        float progress = vec3_dot(vec3_sub(c->position, start), facing) / dt;
        c->speed = fmaxf(0.0f, fminf(c->speed, progress));
    }

    /* The cycles advance by the blended cycle's length, times the rate. */
    GaitMix mix = gait_mix(gaits, c->speed);
    float time_walk, time_run;
    animation_sync_advance(model, gaits->walk, gaits->run, mix.run, dt * mix.rate, &c->phase, &time_walk, &time_run);
    c->idle_time += dt;
}

uint32_t character_shares(const Character* c, const CharacterGaits* gaits, const Model* model, int32_t* animations,
                          float* times, float* shares) {
    GaitMix mix = gait_mix(gaits, c->speed);
    animations[0] = gaits->idle;
    times[0] = c->idle_time;
    shares[0] = 1.0f - mix.walk;
    animations[1] = gaits->walk;
    times[1] = c->phase * model->animations[gaits->walk].duration;
    shares[1] = mix.walk * (1.0f - mix.run);
    animations[2] = gaits->run;
    times[2] = c->phase * model->animations[gaits->run].duration;
    shares[2] = mix.walk * mix.run;
    return 3;
}

Mat4 character_transform(const Character* c) {
    Mat4 m = mat4_mul(mat4_translate(c->position), mat4_rotate(vec3(0.0f, 1.0f, 0.0f), c->heading));
    if (c->scale > 0.0f && c->scale != 1.0f) m = mat4_mul(m, mat4_scale(vec3(c->scale, c->scale, c->scale)));
    return m;
}
