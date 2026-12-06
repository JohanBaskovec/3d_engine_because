#include "scene/character.h"

#include <ctype.h>
#include <math.h>
#include <string.h>

#define TURN_RADIANS_PER_SECOND (2.0f * VM_PI) /* a full turn takes a second */
#define ACCELERATION 1.5f                      /* times the run speed, per second */
#define DECELERATION 3.0f                      /* stopping is quicker than starting */
#define SLOWEST_WALK_RATE 0.5f                 /* slower than this, legs look like slow motion */
#define AIR_CONTROL 0.3f                       /* in the air, turning and changing speed are this much slower */
#define JUMP_BUFFER_SECONDS 0.15f              /* a jump pressed this long before landing still happens */
#define COYOTE_SECONDS 0.12f                   /* and one this long after running off a ledge */
#define FALL_AFTER_SECONDS 0.25f               /* off the ground longer than this is a fall, not a step down */
#define CLIP_FADE_SECONDS 0.15f                /* clips fade in and out over this */
#define TURN_ON_THE_SPOT 0.8f                  /* radians: a turn this big from standing plays a turn clip */
#define MAX_LEAN 0.35f                         /* radians */
#define LEAN_RATE 8.0f                         /* per second: how fast the lean follows the turn */
#define DIP_STIFFNESS 150.0f                   /* the landing spring, per second squared */
#define DIP_KICK 0.5f                          /* the spring starts down at this much of the landing speed */
#define MAX_DIP 0.12f                          /* times the height */

static const char* const ACTION_NAMES[CHARACTER_ACTION_COUNT] = {"none", "start", "stop", "turn left",
                                                                  "turn right", "jump", "fall", "land"};

const char* character_action_name(CharacterAction action) {
    return action < CHARACTER_ACTION_COUNT ? ACTION_NAMES[action] : "?";
}

/* Whether `text` contains `part`, ignoring case. */
static bool contains(const char* text, const char* part) {
    size_t n = strlen(part);
    for (; *text; ++text) {
        size_t i = 0;
        while (i < n && text[i] && tolower((unsigned char)text[i]) == tolower((unsigned char)part[i])) ++i;
        if (i == n) return true;
    }
    return false;
}

int32_t character_find_action(const Model* model, CharacterAction action) {
    if (action == CHARACTER_ACTION_TURN_LEFT || action == CHARACTER_ACTION_TURN_RIGHT) {
        const char* side = action == CHARACTER_ACTION_TURN_LEFT ? "left" : "right";
        for (uint32_t i = 0; i < model->animation_count; ++i) {
            const char* name = model->animations[i].name;
            if (contains(name, "turn") && contains(name, side)) return (int32_t)i;
        }
        return -1;
    }
    if (action == CHARACTER_ACTION_NONE || action >= CHARACTER_ACTION_COUNT) return -1;
    return model_find_animation(model, ACTION_NAMES[action]);
}

bool character_find_gaits(const Model* model, CharacterGaits* out) {
    *out = (CharacterGaits){.idle = -1, .walk = -1, .run = -1, .root_node = -1};
    for (uint32_t a = 0; a < CHARACTER_ACTION_COUNT; ++a) out->actions[a] = character_find_action(model, a);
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

void character_jump(Character* c) {
    c->jump_buffer = JUMP_BUFFER_SECONDS;
}

/* Starts an action: its clip (if the model has one) fades in from the
 * start, and the one playing before fades out from where it is. */
static void start_action(Character* c, const CharacterGaits* g, CharacterAction action) {
    c->action = action;
    int32_t animation = g->actions[action];
    if (animation < 0) {
        c->clips[0].active = false;
        return;
    }
    if (c->clips[0].animation >= 0 && c->clips[0].weight > c->clips[1].weight) c->clips[1] = c->clips[0];
    c->clips[1].active = false;
    c->clips[0] = (CharacterClip){.animation = animation,
                                  .loop = action == CHARACTER_ACTION_FALL,
                                  .hold = action == CHARACTER_ACTION_JUMP,
                                  .active = true};
}

static void end_action(Character* c) {
    c->action = CHARACTER_ACTION_NONE;
    c->clips[0].active = false;
}

/* Fades and advances the two clips. A clip that plays once fades out
 * before its end, and holds its last frame meanwhile; one that holds stays
 * on its last frame until its action ends. */
static void advance_clips(Character* c, const Model* model, float dt) {
    for (int i = 0; i < 2; ++i) {
        CharacterClip* clip = &c->clips[i];
        if (clip->animation < 0) continue;
        float duration = model->animations[clip->animation].duration;
        clip->time += dt;
        if (!clip->loop) clip->time = fminf(clip->time, duration);
        bool ending = !clip->loop && !clip->hold && clip->time >= duration - CLIP_FADE_SECONDS;
        float target = clip->active && !ending ? 1.0f : 0.0f;
        float step = dt / CLIP_FADE_SECONDS;
        clip->weight += fmaxf(-step, fminf(step, target - clip->weight));
        if (clip->weight <= 0.0f && target == 0.0f) *clip = (CharacterClip){.animation = -1};
    }
    /* The action is over once its clip has played out (the state the
     * clip showed is behind the character). */
    if (c->action != CHARACTER_ACTION_NONE && c->action != CHARACTER_ACTION_FALL) {
        const CharacterClip* clip = &c->clips[0];
        bool done = clip->animation < 0 || !clip->active ||
                    clip->time >= model->animations[clip->animation].duration - CLIP_FADE_SECONDS;
        if (done && c->action != CHARACTER_ACTION_JUMP) end_action(c);
    }
}

void character_update(Character* c, const CharacterGaits* gaits, const Model* model, Vec2 input, float target_speed,
                      float camera_yaw, float dt, CharacterBounds* bounds) {
    float gravity = bounds->shape.gravity;
    /* The box's floor is flat, at lo.y: on it is on the ground. */
    if (!bounds->world) c->on_ground = c->position.y <= bounds->lo.y && c->vertical_speed <= 0.0f;
    bool was_on_ground = c->on_ground;
    /* Coyote time counts from the moment it leaves the ground. */
    if (c->on_ground) c->coyote = COYOTE_SECONDS;
    float speed_before = c->speed, heading_before = c->heading;

    /* Standing on a moving body: it carries the character along, turns
     * included, before the character's own move. The vertical part is
     * taken as is (a lift); the horizontal part goes through the
     * collisions, so a platform can't carry it into a wall. */
    Vec3 carry = vec3(0.0f, 0.0f, 0.0f);
    CollisionWorld* world = bounds->world;
    if (world && c->on_ground && c->ground_body >= 0 && (uint32_t)c->ground_body < world->body_count) {
        Vec3 to = collision_body_carry(&world->bodies[c->ground_body], c->position, &c->heading);
        carry = vec3(to.x - c->position.x, 0.0f, to.z - c->position.z);
        float lift = to.y - c->position.y;
        c->position.y = to.y;
        c->carry_velocity = dt > 0.0f ? vec3_scale(vec3(carry.x, lift, carry.z), 1.0f / dt) : vec3(0.0f, 0.0f, 0.0f);
    } else if (c->on_ground) {
        c->carry_velocity = vec3(0.0f, 0.0f, 0.0f);
    }

    /* The push, turned from the camera's point of view into the world. */
    Vec3 forward = vec3(sinf(camera_yaw), 0.0f, -cosf(camera_yaw));
    Vec3 right = vec3(cosf(camera_yaw), 0.0f, sinf(camera_yaw));
    Vec3 push = vec3_add(vec3_scale(right, input.x), vec3_scale(forward, input.y));
    float amount = fminf(vec3_length(push), 1.0f);
    float control = c->on_ground ? 1.0f : AIR_CONTROL;

    /* Turn towards it, at a limited rate, so the character walks round in
     * an arc rather than snapping. */
    float turn = 0.0f;
    if (amount > 0.1f) {
        turn = angle_difference(c->heading, atan2f(push.x, push.z));
        float most = TURN_RADIANS_PER_SECOND * control * dt;
        c->heading += fmaxf(-most, fminf(most, turn));
        c->heading = fmodf(c->heading, 2.0f * VM_PI);
    }

    /* Speed up or slow down towards the speed asked for. */
    float wanted = amount * target_speed;
    float rate = (wanted > c->speed ? ACCELERATION : DECELERATION) * control * gaits->run_speed * dt;
    c->speed += fmaxf(-rate, fminf(rate, wanted - c->speed));
    if (c->speed < 1e-4f * gaits->run_speed) c->speed = 0.0f;

    /* A jump: pressed lately (the buffer), on the ground or only just off
     * it (coyote time). Fast enough to rise jump_height against gravity
     * (v^2 = 2 g h), plus whatever lifts the ground was giving it. */
    bool jumped = false;
    if (c->jump_buffer > 0.0f && (c->on_ground || c->coyote > 0.0f) && bounds->jump_height > 0.0f &&
        gravity > 0.0f) {
        c->vertical_speed = sqrtf(2.0f * gravity * bounds->jump_height) + fmaxf(0.0f, c->carry_velocity.y);
        c->on_ground = false;
        c->jump_buffer = 0.0f;
        c->coyote = 0.0f;
        jumped = true;
    }
    float falling_speed = -c->vertical_speed;

    /* Move along the heading, plus what carries it (the ground under it,
     * or in the air the momentum it left the ground with): through the
     * level, or kept inside the box. */
    Vec3 facing = vec3(sinf(c->heading), 0.0f, cosf(c->heading));
    Vec3 start = c->position;
    if (!c->on_ground) carry = vec3_scale(vec3(c->carry_velocity.x, 0.0f, c->carry_velocity.z), dt);
    Vec3 move = vec3_add(vec3_scale(facing, c->speed * dt), carry);
    Vec3 moved = vec3_add(start, move);
    if (world) {
        c->position = collision_move_character(world, &bounds->shape, start, move, c->heading, &c->vertical_speed, dt,
                                               &c->on_ground, &c->ground_body);
    } else {
        c->position.x = fmaxf(bounds->lo.x, fminf(bounds->hi.x, moved.x));
        c->position.z = fmaxf(bounds->lo.z, fminf(bounds->hi.z, moved.z));
        /* The box's floor is flat: a jump is a parabola back onto it. */
        if (!c->on_ground || c->vertical_speed > 0.0f) {
            c->vertical_speed -= gravity * dt;
            c->position.y += c->vertical_speed * dt;
        }
        c->on_ground = c->position.y <= bounds->lo.y;
        if (c->on_ground) {
            c->position.y = bounds->lo.y;
            c->vertical_speed = 0.0f;
        }
        c->ground_body = -1;
    }
    if (dt > 0.0f && (c->position.x != moved.x || c->position.z != moved.z)) {
        /* Against an edge or a wall: only as fast as it got forward, so its
         * legs don't keep walking on the spot. (Sliding along a wall still
         * counts what it gets forward.) */
        float progress = vec3_dot(vec3_sub(vec3_sub(c->position, start), carry), facing) / dt;
        c->speed = fmaxf(0.0f, fminf(c->speed, progress));
    }

    /* The timers: the jump buffer runs out, and coyote time off the ground. */
    c->jump_buffer = fmaxf(0.0f, c->jump_buffer - dt);
    if (!c->on_ground) c->coyote = fmaxf(0.0f, c->coyote - dt);
    float air_time = c->air_time;
    c->air_time = c->on_ground ? 0.0f : c->air_time + dt;

    /* Actions, from how the state changed. */
    const float slow = 0.1f * gaits->walk_speed;
    if (jumped) {
        start_action(c, gaits, CHARACTER_ACTION_JUMP);
    } else if (!c->on_ground) {
        /* A jump's clip near its end (the fall fades in as it fades out),
         * or a fall off a ledge, turns into the falling loop. Without a
         * falling clip, the jump's last frame holds until it lands. */
        bool jump_over = c->action == CHARACTER_ACTION_JUMP &&
                         (c->clips[0].animation < 0 ||
                          c->clips[0].time >= model->animations[c->clips[0].animation].duration - CLIP_FADE_SECONDS);
        bool fell = c->action != CHARACTER_ACTION_JUMP && c->action != CHARACTER_ACTION_FALL &&
                    c->air_time > FALL_AFTER_SECONDS;
        if ((jump_over && gaits->actions[CHARACTER_ACTION_FALL] >= 0) || fell) {
            start_action(c, gaits, CHARACTER_ACTION_FALL);
        }
    } else if (!was_on_ground) {
        /* Landing: a clip after a real fall (not running on, which the
         * cycles carry), and a dip in proportion to how hard it hit. */
        if (air_time > FALL_AFTER_SECONDS && c->speed < gaits->walk_speed) {
            start_action(c, gaits, CHARACTER_ACTION_LAND);
        } else {
            end_action(c);
        }
        c->dip_speed -= DIP_KICK * fmaxf(0.0f, falling_speed);
    } else if (speed_before == 0.0f && wanted > slow && fabsf(turn) < TURN_ON_THE_SPOT &&
               c->action == CHARACTER_ACTION_NONE) {
        start_action(c, gaits, CHARACTER_ACTION_START);
    } else if (speed_before > 0.9f * gaits->walk_speed && wanted == 0.0f &&
               (c->action == CHARACTER_ACTION_NONE || c->action == CHARACTER_ACTION_START)) {
        start_action(c, gaits, CHARACTER_ACTION_STOP);
    } else if (c->speed < slow && fabsf(turn) > TURN_ON_THE_SPOT && c->action == CHARACTER_ACTION_NONE) {
        start_action(c, gaits, turn > 0.0f ? CHARACTER_ACTION_TURN_LEFT : CHARACTER_ACTION_TURN_RIGHT);
    } else if ((c->action == CHARACTER_ACTION_START && wanted == 0.0f) ||
               (c->action == CHARACTER_ACTION_STOP && wanted > slow)) {
        end_action(c); /* changed its mind: the cycles take over again */
    }
    advance_clips(c, model, dt);

    /* Leaning into the turn, as a runner does: by the angle that balances
     * the turn's centripetal acceleration (speed times turn rate) against
     * gravity. Turning towards +X (the heading growing) leans that way. */
    float lean = 0.0f;
    if (dt > 0.0f && gravity > 0.0f && c->on_ground) {
        float turn_rate = angle_difference(heading_before, c->heading) / dt;
        lean = atanf(c->speed * turn_rate / gravity);
        lean = fmaxf(-MAX_LEAN, fminf(MAX_LEAN, lean));
    }
    c->lean += (lean - c->lean) * (1.0f - expf(-LEAN_RATE * dt));

    /* The dip: a critically damped spring back to 0 (no bounce). */
    float k = DIP_STIFFNESS, damping = 2.0f * sqrtf(DIP_STIFFNESS);
    c->dip_speed += (-k * c->dip - damping * c->dip_speed) * dt;
    c->dip += c->dip_speed * dt;
    float deepest = MAX_DIP * bounds->shape.height;
    if (c->dip < -deepest) {
        c->dip = -deepest;
        c->dip_speed = fmaxf(c->dip_speed, 0.0f);
    }

    /* The cycles advance by the blended cycle's length, times the rate; in
     * the air the legs hold their stride. */
    GaitMix mix = gait_mix(gaits, c->speed);
    float time_walk, time_run;
    float cycle_dt = c->on_ground ? dt * mix.rate : 0.0f;
    animation_sync_advance(model, gaits->walk, gaits->run, mix.run, cycle_dt, &c->phase, &time_walk, &time_run);
    c->idle_time += dt;
}

uint32_t character_shares(const Character* c, const CharacterGaits* gaits, const Model* model, int32_t* animations,
                          float* times, float* shares) {
    GaitMix mix = gait_mix(gaits, c->speed);
    /* The clips take their weights; the cycles share what's left. */
    float clip_total = 0.0f;
    for (int i = 0; i < 2; ++i) {
        if (c->clips[i].animation >= 0) clip_total += c->clips[i].weight;
    }
    float clip_scale = clip_total > 1.0f ? 1.0f / clip_total : 1.0f;
    float cycles = 1.0f - fminf(clip_total, 1.0f);
    animations[0] = gaits->idle;
    times[0] = c->idle_time;
    shares[0] = cycles * (1.0f - mix.walk);
    animations[1] = gaits->walk;
    times[1] = c->phase * model->animations[gaits->walk].duration;
    shares[1] = cycles * mix.walk * (1.0f - mix.run);
    animations[2] = gaits->run;
    times[2] = c->phase * model->animations[gaits->run].duration;
    shares[2] = cycles * mix.walk * mix.run;
    uint32_t n = 3;
    /* The older clip first: the newer one, fading in, goes over it. */
    for (int i = 1; i >= 0; --i) {
        const CharacterClip* clip = &c->clips[i];
        if (clip->animation < 0 || clip->weight <= 0.0f) continue;
        float duration = model->animations[clip->animation].duration;
        animations[n] = clip->animation;
        /* Animations loop: a clip that plays once is held just short of
         * its end, not wrapped round to its first frame. */
        times[n] = clip->loop ? clip->time : fminf(clip->time, duration * 0.9999f);
        shares[n] = clip->weight * clip_scale;
        ++n;
    }
    return n;
}

Mat4 character_transform(const Character* c) {
    Mat4 m = mat4_mul(mat4_translate(c->position), mat4_rotate(vec3(0.0f, 1.0f, 0.0f), c->heading));
    /* Leaning towards +X turns the model's up towards +X: about its
     * forward axis (+Z), by minus the lean. */
    if (c->lean != 0.0f) m = mat4_mul(m, mat4_rotate(vec3(0.0f, 0.0f, 1.0f), -c->lean));
    if (c->scale > 0.0f && c->scale != 1.0f) m = mat4_mul(m, mat4_scale(vec3(c->scale, c->scale, c->scale)));
    return m;
}
