#include "render/animation.h"

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"

static void* alloc_array(uint32_t count, size_t size) {
    void* p = malloc(size * (count ? count : 1));
    if (!p) FATAL("Out of memory");
    return p;
}

void model_pose_init(const Model* model, ModelPose* pose) {
    memset(pose, 0, sizeof(*pose));
    uint32_t nodes = model->node_count;
    pose->node_world = alloc_array(nodes, sizeof(Mat4));
    pose->joint_matrices = alloc_array(model->joint_count, sizeof(Mat4));
    pose->weights = alloc_array(model->weight_count, sizeof(float));
    pose->layer_weights = alloc_array(model->weight_count, sizeof(float));
    pose->reference_weights = alloc_array(model->weight_count, sizeof(float));
    pose->skin_min = alloc_array(model->skin_count, sizeof(Vec3));
    pose->skin_max = alloc_array(model->skin_count, sizeof(Vec3));
    for (int i = 0; i < 3; ++i) {
        pose->translation[i] = alloc_array(nodes, sizeof(Vec3));
        pose->rotation[i] = alloc_array(nodes, sizeof(Vec4));
        pose->scale[i] = alloc_array(nodes, sizeof(Vec3));
        pose->animated[i] = alloc_array(nodes, sizeof(bool));
    }
    pose->pin_node = -1;
    model_pose_update(model, pose, -1, 0.0f);
}

void model_pose_free(ModelPose* pose) {
    free(pose->node_world);
    free(pose->joint_matrices);
    free(pose->weights);
    free(pose->layer_weights);
    free(pose->reference_weights);
    free(pose->skin_min);
    free(pose->skin_max);
    for (int i = 0; i < 3; ++i) {
        free(pose->translation[i]);
        free(pose->rotation[i]);
        free(pose->scale[i]);
        free(pose->animated[i]);
    }
    memset(pose, 0, sizeof(*pose));
}

/* Index of the last keyframe at or before t (keys are sorted). */
static uint32_t find_key(const float* times, uint32_t count, float t) {
    uint32_t lo = 0, hi = count - 1;
    while (lo < hi) {
        uint32_t mid = (lo + hi + 1) / 2;
        if (times[mid] <= t) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

/* Evaluates a sampler at time t into out[0 .. components-1]. Rotations are
 * quaternions, interpolated on the sphere and kept unit length. */
static void sample(const AnimationSampler* s, float t, bool rotation, float* out) {
    uint32_t n = s->components;
    bool cubic = s->interpolation == ANIMATION_CUBIC;
    /* Cubic keys store (in-tangent, value, out-tangent); the value is the middle one. */
    uint32_t stride = cubic ? 3 * n : n;
    uint32_t value_offset = cubic ? n : 0;

    if (s->key_count == 1 || t <= s->times[0]) {
        memcpy(out, s->values + value_offset, sizeof(float) * n);
        return;
    }
    if (t >= s->times[s->key_count - 1]) {
        memcpy(out, s->values + (size_t)(s->key_count - 1) * stride + value_offset, sizeof(float) * n);
        return;
    }
    uint32_t k = find_key(s->times, s->key_count, t);
    float t0 = s->times[k], t1 = s->times[k + 1];
    float dt = t1 - t0;
    float u = dt > 0.0f ? (t - t0) / dt : 0.0f;
    const float* a = s->values + (size_t)k * stride;
    const float* b = s->values + (size_t)(k + 1) * stride;

    switch (s->interpolation) {
        case ANIMATION_STEP:
            memcpy(out, a, sizeof(float) * n);
            break;
        case ANIMATION_LINEAR:
            if (rotation) {
                Vec4 q = quat_slerp(vec4(a[0], a[1], a[2], a[3]), vec4(b[0], b[1], b[2], b[3]), u);
                out[0] = q.x, out[1] = q.y, out[2] = q.z, out[3] = q.w;
            } else {
                for (uint32_t c = 0; c < n; ++c) out[c] = a[c] + (b[c] - a[c]) * u;
            }
            break;
        case ANIMATION_CUBIC: {
            /* Hermite basis; tangents are scaled by the key interval (glTF spec, Appendix C). */
            float u2 = u * u, u3 = u2 * u;
            float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f, h10 = u3 - 2.0f * u2 + u;
            float h01 = -2.0f * u3 + 3.0f * u2, h11 = u3 - u2;
            for (uint32_t c = 0; c < n; ++c) {
                float p0 = a[n + c], m0 = a[2 * n + c] * dt; /* value and out-tangent of key k */
                float p1 = b[n + c], m1 = b[c] * dt;         /* value and in-tangent of key k+1 */
                out[c] = h00 * p0 + h10 * m0 + h01 * p1 + h11 * m1;
            }
            if (rotation) {
                Vec4 q = quat_normalize(vec4(out[0], out[1], out[2], out[3]));
                out[0] = q.x, out[1] = q.y, out[2] = q.z, out[3] = q.w;
            }
            break;
        }
    }
}

/* Local transforms and weights under one animation (or the rest pose):
 * start from the rest pose and let the animation's channels replace the
 * parts they drive. */
static void evaluate(const Model* model, int32_t animation, float time, Vec3* translation, Vec4* rotation,
                     Vec3* scale, float* weights, bool* animated) {
    for (uint32_t i = 0; i < model->node_count; ++i) {
        translation[i] = model->nodes[i].translation;
        rotation[i] = model->nodes[i].rotation;
        scale[i] = model->nodes[i].scale;
        animated[i] = false;
    }
    if (model->weight_count) memcpy(weights, model->rest_weights, sizeof(float) * model->weight_count);
    if (animation < 0 || (uint32_t)animation >= model->animation_count) return;

    const Animation* anim = &model->animations[animation];
    float t = anim->duration > 0.0f ? fmodf(time, anim->duration) : 0.0f;
    if (t < 0.0f) t += anim->duration;
    for (uint32_t c = 0; c < anim->channel_count; ++c) {
        const AnimationChannel* ch = &anim->channels[c];
        const AnimationSampler* s = &anim->samplers[ch->sampler];
        if (ch->path == ANIMATION_WEIGHTS) {
            /* The loader checked the sampler has exactly the node's weight count. */
            sample(s, t, false, weights + model->nodes[ch->node].first_weight);
            continue;
        }
        float v[4] = {0};
        sample(s, t, ch->path == ANIMATION_ROTATION, v);
        animated[ch->node] = true;
        switch (ch->path) {
            case ANIMATION_TRANSLATION: translation[ch->node] = vec3(v[0], v[1], v[2]); break;
            case ANIMATION_ROTATION: rotation[ch->node] = vec4(v[0], v[1], v[2], v[3]); break;
            case ANIMATION_SCALE: scale[ch->node] = vec3(v[0], v[1], v[2]); break;
            case ANIMATION_WEIGHTS: break;
        }
    }
}

static Vec3 vec3_lerp(Vec3 a, Vec3 b, float t) { return vec3_add(a, vec3_scale(vec3_sub(b, a), t)); }

static void expand(Vec3* lo, Vec3* hi, Vec3 a, Vec3 b) {
    *lo = vec3(fminf(lo->x, a.x), fminf(lo->y, a.y), fminf(lo->z, a.z));
    *hi = vec3(fmaxf(hi->x, b.x), fmaxf(hi->y, b.y), fmaxf(hi->z, b.z));
}

void model_morphed_bounds(const Model* model, const Primitive* prim, const float* weights, uint32_t weight_count,
                          Vec3* out_min, Vec3* out_max) {
    /* Each target moves every vertex by weight * its delta, which lies
     * within weight * the target's delta box. */
    Vec3 lo = prim->bounds_min, hi = prim->bounds_max;
    uint32_t n = weight_count < prim->morph_target_count ? weight_count : prim->morph_target_count;
    for (uint32_t t = 0; t < n; ++t) {
        float w = weights[t];
        if (w == 0.0f) continue;
        Vec3 a = vec3_scale(model->morph_target_min[prim->first_morph_target + t], w);
        Vec3 b = vec3_scale(model->morph_target_max[prim->first_morph_target + t], w);
        lo = vec3_add(lo, vec3(fminf(a.x, b.x), fminf(a.y, b.y), fminf(a.z, b.z)));
        hi = vec3_add(hi, vec3(fmaxf(a.x, b.x), fmaxf(a.y, b.y), fmaxf(a.z, b.z)));
    }
    *out_min = lo;
    *out_max = hi;
}

uint32_t model_draw_weights(const Model* model, const ModelPose* pose, const ModelDraw* draw, const float** out) {
    const Primitive* prim = &model->primitives[draw->primitive];
    if (prim->morph_target_count == 0 || draw->node == MODEL_NO_NODE) return 0;
    const ModelNode* node = &model->nodes[draw->node];
    *out = pose->weights + node->first_weight;
    return node->weight_count < prim->morph_target_count ? node->weight_count : prim->morph_target_count;
}

/* Adds one layer onto the pose so far (scratch set 0). */
static void apply_layer(const Model* model, ModelPose* pose, const AnimationLayer* layer) {
    Vec3* translation = pose->translation[0];
    Vec4* rotation = pose->rotation[0];
    Vec3* scale = pose->scale[0];
    bool* animated = pose->animated[0];
    float* weights = pose->weights;
    if (layer->weight <= 0.0f) return;
    if (layer->mode == ANIMATION_LAYER_MIX && layer->weight >= 1.0f && !layer->node_mask) {
        /* Replaces everything: no need to mix. */
        evaluate(model, layer->animation, layer->time, translation, rotation, scale, weights, animated);
        return;
    }
    evaluate(model, layer->animation, layer->time, pose->translation[1], pose->rotation[1], pose->scale[1],
             pose->layer_weights, pose->animated[1]);
    bool additive = layer->mode == ANIMATION_LAYER_ADDITIVE;
    if (additive) {
        evaluate(model, layer->animation, layer->reference_time, pose->translation[2], pose->rotation[2],
                 pose->scale[2], pose->reference_weights, pose->animated[2]);
    }
    for (uint32_t i = 0; i < model->node_count; ++i) {
        float w = layer->weight * (layer->node_mask ? layer->node_mask[i] : 1.0f);
        if (w <= 0.0f) continue;
        const ModelNode* node = &model->nodes[i];
        uint32_t w0 = node->first_weight, w1 = node->first_weight + node->weight_count;
        if (!additive) {
            if (w >= 1.0f) {
                translation[i] = pose->translation[1][i];
                rotation[i] = pose->rotation[1][i];
                scale[i] = pose->scale[1][i];
                animated[i] = pose->animated[1][i];
                for (uint32_t k = w0; k < w1; ++k) weights[k] = pose->layer_weights[k];
            } else {
                translation[i] = vec3_lerp(translation[i], pose->translation[1][i], w);
                rotation[i] = quat_slerp(rotation[i], pose->rotation[1][i], w);
                scale[i] = vec3_lerp(scale[i], pose->scale[1][i], w);
                animated[i] = animated[i] || pose->animated[1][i];
                for (uint32_t k = w0; k < w1; ++k) weights[k] += (pose->layer_weights[k] - weights[k]) * w;
            }
            continue;
        }
        /* Additive: the change from the reference pose to the animated one.
         * Morph weights and translations change by a difference, scales by a
         * ratio, and rotations by the turn that takes the reference rotation
         * to the animated one, applied in the node's own frame (after the
         * rotation so far), so it turns the bone the way it turned in the
         * animation, wherever the pose below has put it. */
        for (uint32_t k = w0; k < w1; ++k) weights[k] += (pose->layer_weights[k] - pose->reference_weights[k]) * w;
        if (!pose->animated[1][i]) continue; /* no change */
        Vec3 t = pose->translation[1][i], t_ref = pose->translation[2][i];
        translation[i] = vec3_add(translation[i], vec3_scale(vec3_sub(t, t_ref), w));
        Vec4 turn = quat_mul(quat_conjugate(quat_normalize(pose->rotation[2][i])), quat_normalize(pose->rotation[1][i]));
        rotation[i] = quat_normalize(quat_mul(rotation[i], quat_slerp(vec4(0.0f, 0.0f, 0.0f, 1.0f), turn, w)));
        Vec3 sc = pose->scale[1][i], sc_ref = pose->scale[2][i];
        Vec3 ratio = vec3(sc_ref.x != 0.0f ? sc.x / sc_ref.x : 1.0f, sc_ref.y != 0.0f ? sc.y / sc_ref.y : 1.0f,
                          sc_ref.z != 0.0f ? sc.z / sc_ref.z : 1.0f);
        Vec3 factor = vec3_lerp(vec3(1.0f, 1.0f, 1.0f), ratio, w);
        scale[i] = vec3(scale[i].x * factor.x, scale[i].y * factor.y, scale[i].z * factor.z);
        animated[i] = true;
    }
}

void model_pose_layers(const Model* model, ModelPose* pose, const AnimationLayer* layers, uint32_t layer_count) {
    /* Local transforms: set 0 ends up holding the result. */
    Vec3* translation = pose->translation[0];
    Vec4* rotation = pose->rotation[0];
    Vec3* scale = pose->scale[0];
    bool* animated = pose->animated[0];
    evaluate(model, -1, 0.0f, translation, rotation, scale, pose->weights, animated);
    for (uint32_t l = 0; l < layer_count; ++l) apply_layer(model, pose, &layers[l]);

    /* World (model-space) transforms; parents come first. A node keeps its
     * rest matrix unless something animates it (glTF nodes given as matrices
     * are never animated). */
    for (uint32_t i = 0; i < model->node_count; ++i) {
        const ModelNode* node = &model->nodes[i];
        Mat4 local = animated[i] ? mat4_from_trs(translation[i], rotation[i], scale[i]) : node->rest_local;
        pose->node_world[i] = node->parent >= 0 ? mat4_mul(pose->node_world[node->parent], local) : local;
        if ((int32_t)i == pose->pin_node) {
            MAT4_AT(pose->node_world[i], 0, 3) = pose->pin_x;
            MAT4_AT(pose->node_world[i], 2, 3) = pose->pin_z;
        }
    }
    model_pose_refresh(model, pose);
}

void model_pose_refresh(const Model* model, ModelPose* pose) {
    /* Joint matrices, and a box around each skin's deformed vertices: every
     * vertex is a weighted average of its joints' transforms of it, so it
     * lies within the boxes of those joints' vertices, transformed. */
    for (uint32_t s = 0; s < model->skin_count; ++s) {
        const Skin* skin = &model->skins[s];
        Vec3 lo = vec3(FLT_MAX, FLT_MAX, FLT_MAX), hi = vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
        for (uint32_t j = skin->first_joint; j < skin->first_joint + skin->joint_count; ++j) {
            pose->joint_matrices[j] = mat4_mul(pose->node_world[model->joint_nodes[j]], model->inverse_bind_matrices[j]);
            if (model->joint_bounds_min[j].x > model->joint_bounds_max[j].x) continue; /* moves no vertex */
            Vec3 jlo, jhi;
            aabb_transform(pose->joint_matrices[j], model->joint_bounds_min[j], model->joint_bounds_max[j], &jlo,
                           &jhi);
            expand(&lo, &hi, jlo, jhi);
        }
        if (lo.x > hi.x) lo = hi = vec3(0.0f, 0.0f, 0.0f);
        pose->skin_min[s] = lo;
        pose->skin_max[s] = hi;
    }

    /* The whole model. */
    Vec3 lo = vec3(FLT_MAX, FLT_MAX, FLT_MAX), hi = vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
    for (uint32_t d = 0; d < model->draw_count; ++d) {
        const ModelDraw* draw = &model->draws[d];
        const Primitive* prim = &model->primitives[draw->primitive];
        Vec3 dlo, dhi;
        if (draw->skin >= 0) {
            dlo = pose->skin_min[draw->skin];
            dhi = pose->skin_max[draw->skin];
        } else {
            Vec3 plo = prim->bounds_min, phi = prim->bounds_max;
            const float* weights;
            uint32_t weight_count = model_draw_weights(model, pose, draw, &weights);
            if (weight_count) model_morphed_bounds(model, prim, weights, weight_count, &plo, &phi);
            Mat4 m = draw->node != MODEL_NO_NODE ? pose->node_world[draw->node] : draw->transform;
            aabb_transform(m, plo, phi, &dlo, &dhi);
        }
        expand(&lo, &hi, dlo, dhi);
    }
    if (lo.x > hi.x) lo = hi = vec3(0.0f, 0.0f, 0.0f);
    pose->bounds_min = lo;
    pose->bounds_max = hi;
}

void model_pose_blend(const Model* model, ModelPose* pose, int32_t from, float from_time, int32_t to, float to_time,
                      float blend) {
    AnimationLayer layers[2] = {{.animation = from, .time = from_time, .weight = 1.0f},
                                {.animation = to, .time = to_time, .weight = blend}};
    model_pose_layers(model, pose, layers, 2);
}

void model_pose_update(const Model* model, ModelPose* pose, int32_t animation, float time) {
    AnimationLayer layer = {.animation = animation, .time = time, .weight = 1.0f};
    model_pose_layers(model, pose, &layer, 1);
}

void model_node_mask(const Model* model, uint32_t node, float* mask) {
    /* Parents come before children, so one pass finds every descendant. */
    for (uint32_t i = 0; i < model->node_count; ++i) {
        int32_t parent = model->nodes[i].parent;
        mask[i] = i == node || (parent >= 0 && mask[parent] > 0.0f) ? 1.0f : 0.0f;
    }
}

int32_t model_find_node(const Model* model, const char* name) {
    for (uint32_t i = 0; i < model->node_count; ++i) {
        if (strcmp(model->nodes[i].name, name) == 0) return (int32_t)i;
    }
    return -1;
}

static bool contains_ignoring_case(const char* text, const char* part) {
    size_t n = strlen(part);
    for (; *text; ++text) {
        size_t k = 0;
        while (k < n && text[k] && tolower((unsigned char)text[k]) == tolower((unsigned char)part[k])) ++k;
        if (k == n) return true;
    }
    return n == 0;
}

int32_t model_find_animation(const Model* model, const char* part) {
    for (uint32_t i = 0; i < model->animation_count; ++i) {
        if (contains_ignoring_case(model->animations[i].name, part)) return (int32_t)i;
    }
    return -1;
}

static float animation_duration(const Model* model, int32_t animation) {
    if (animation < 0 || (uint32_t)animation >= model->animation_count) return 0.0f;
    return model->animations[animation].duration;
}

void animation_sync_advance(const Model* model, int32_t a, int32_t b, float weight, float dt, float* phase,
                            float* time_a, float* time_b) {
    float da = animation_duration(model, a), db = animation_duration(model, b);
    float cycle = da + (db - da) * weight;
    if (cycle > 0.0f) {
        *phase += dt / cycle;
        *phase -= floorf(*phase); /* back into [0, 1) */
    }
    *time_a = *phase * da;
    *time_b = *phase * db;
}

void animation_mix_weights(const float* shares, uint32_t count, float* weights) {
    float total = 0.0f;
    for (uint32_t i = 0; i < count; ++i) total += shares[i];
    float sum = fmaxf(1.0f - total, 0.0f); /* the pose below every layer */
    for (uint32_t i = 0; i < count; ++i) {
        sum += shares[i];
        /* With nothing below it, sum == shares[i] and the weight is 1: it replaces. */
        weights[i] = shares[i] > 0.0f ? shares[i] / sum : 0.0f;
    }
}

void animation_blend_layer_weights(float fade, float weight, float* weight_a, float* weight_b) {
    float shares[2] = {fade * (1.0f - weight), fade * weight}, weights[2];
    animation_mix_weights(shares, 2, weights);
    *weight_a = weights[0];
    *weight_b = weights[1];
}

#define GAIT_SAMPLES 64

static Vec3 node_position(const ModelPose* pose, uint32_t node) {
    Mat4 m = pose->node_world[node];
    return vec3(MAT4_AT(m, 0, 3), MAT4_AT(m, 1, 3), MAT4_AT(m, 2, 3));
}

static int compare_floats(const void* a, const void* b) {
    float x = *(const float*)a, y = *(const float*)b;
    return (x > y) - (x < y);
}

Gait animation_measure_gait(const Model* model, int32_t animation) {
    Gait gait = {0.0f, -1};
    if (animation < 0 || (uint32_t)animation >= model->animation_count) return gait;
    const Animation* anim = &model->animations[animation];
    float duration = anim->duration;
    if (duration <= 0.0f) return gait;
    ModelPose pose;
    model_pose_init(model, &pose);
    /* Its size: the box around its meshes, or around its nodes in the
     * animation's first frame if bigger (a skeleton without meshes has an
     * empty box). */
    model_pose_update(model, &pose, animation, 0.0f);
    Vec3 lo = pose.bounds_min, hi = pose.bounds_max;
    for (uint32_t i = 0; i < model->node_count; ++i) {
        Vec3 p = node_position(&pose, i);
        lo = vec3(fminf(lo.x, p.x), fminf(lo.y, p.y), fminf(lo.z, p.z));
        hi = vec3(fmaxf(hi.x, p.x), fmaxf(hi.y, p.y), fmaxf(hi.z, p.z));
    }
    Vec3 size = vec3_sub(hi, lo);
    float extent = fmaxf(vec3_length(size), 1e-6f);

    /* Root motion: the translated node nearest the top of the hierarchy. */
    int32_t root = -1, root_depth = 0;
    for (uint32_t c = 0; c < anim->channel_count; ++c) {
        if (anim->channels[c].path != ANIMATION_TRANSLATION) continue;
        int32_t depth = 0;
        for (int32_t n = model->nodes[anim->channels[c].node].parent; n >= 0; n = model->nodes[n].parent) ++depth;
        if (root < 0 || depth < root_depth) {
            root = (int32_t)anim->channels[c].node;
            root_depth = depth;
        }
    }
    if (root >= 0) {
        /* Its travel from the first frame to (just before) the loop point. */
        const float end = 1.0f - 1e-3f;
        model_pose_update(model, &pose, animation, 0.0f);
        Vec3 start = node_position(&pose, (uint32_t)root);
        model_pose_update(model, &pose, animation, duration * end);
        Vec3 travel = vec3_scale(vec3_sub(node_position(&pose, (uint32_t)root), start), 1.0f / end);
        float horizontal = sqrtf(travel.x * travel.x + travel.z * travel.z);
        if (horizontal > 0.1f * extent) {
            gait.root_node = root;
            gait.speed = (travel.z > 0.0f ? travel.z : horizontal) / duration;
            model_pose_free(&pose);
            return gait;
        }
    }

    /* In place: watch the joints (every node, without skins) over a cycle. */
    uint32_t count = model->joint_count ? model->joint_count : model->node_count;
    Vec3* positions = malloc(sizeof(Vec3) * count * GAIT_SAMPLES);
    bool* moves = malloc(sizeof(bool) * count);
    float* speeds = malloc(sizeof(float) * count * GAIT_SAMPLES);
    if (!positions || !moves || !speeds) FATAL("Out of memory");
    for (uint32_t s = 0; s < GAIT_SAMPLES; ++s) {
        model_pose_update(model, &pose, animation, duration * (float)s / (float)GAIT_SAMPLES);
        for (uint32_t j = 0; j < count; ++j) {
            uint32_t node = model->joint_count ? model->joint_nodes[j] : j;
            positions[s * count + j] = node_position(&pose, node);
        }
    }
    /* Feet move: joints that stay put over the cycle (a root bone on the
     * ground, say) can't tell the speed. */
    float ground = FLT_MAX, top = -FLT_MAX;
    for (uint32_t i = 0; i < count * GAIT_SAMPLES; ++i) {
        ground = fminf(ground, positions[i].y);
        top = fmaxf(top, positions[i].y);
    }
    /* How tall it is: its box, or without meshes, how high its joints reach. */
    float height = fmaxf(fmaxf(size.y, top - ground), 1e-6f);
    for (uint32_t j = 0; j < count; ++j) {
        Vec3 low = positions[j], high = positions[j];
        for (uint32_t s = 1; s < GAIT_SAMPLES; ++s) {
            Vec3 p = positions[s * count + j];
            low = vec3(fminf(low.x, p.x), fminf(low.y, p.y), fminf(low.z, p.z));
            high = vec3(fmaxf(high.x, p.x), fmaxf(high.y, p.y), fmaxf(high.z, p.z));
        }
        moves[j] = vec3_length(vec3_sub(high, low)) > 0.01f * height;
    }
    /* If some joints are named like feet, only those: a long arm swinging
     * low, or a tail, would look like a foot to the test below. */
    static const char* const foot_names[] = {"foot", "toe", "ankle", "paw", "hoof"};
    bool named = false;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        for (uint32_t j = 0; j < count; ++j) {
            const char* name = model->nodes[model->joint_count ? model->joint_nodes[j] : j].name;
            bool foot = false;
            for (uint32_t k = 0; k < sizeof(foot_names) / sizeof(foot_names[0]); ++k) {
                foot = foot || contains_ignoring_case(name, foot_names[k]);
            }
            if (pass == 0) named = named || (foot && moves[j]);
            else if (named && !foot) moves[j] = false;
        }
    }
    float foot_ground = FLT_MAX;
    for (uint32_t i = 0; i < count * GAIT_SAMPLES; ++i) {
        if (moves[i % count]) foot_ground = fminf(foot_ground, positions[i].y);
    }

    /* At each moment, the lowest moving joint is the one on the ground (if
     * it's down there), and while planted it moves backwards at the speed
     * the body moves forwards. */
    float dt = duration / (float)GAIT_SAMPLES;
    uint32_t n = 0;
    for (uint32_t s = 0; s < GAIT_SAMPLES; ++s) {
        int32_t contact = -1;
        for (uint32_t j = 0; j < count; ++j) {
            if (moves[j] && (contact < 0 || positions[s * count + j].y < positions[s * count + (uint32_t)contact].y)) {
                contact = (int32_t)j;
            }
        }
        if (contact < 0 || positions[s * count + (uint32_t)contact].y > foot_ground + 0.03f * height) continue;
        /* Its forward speed, from the frames either side (the cycle loops). */
        float ahead = positions[((s + 1) % GAIT_SAMPLES) * count + (uint32_t)contact].z;
        float behind = positions[((s + GAIT_SAMPLES - 1) % GAIT_SAMPLES) * count + (uint32_t)contact].z;
        speeds[n++] = -(ahead - behind) / (2.0f * dt);
    }
    /* The median shrugs off the moments a foot lands or lifts. */
    if (n > 0) {
        qsort(speeds, n, sizeof(float), compare_floats);
        gait.speed = fmaxf(speeds[n / 2], 0.0f);
    }
    free(positions);
    free(moves);
    free(speeds);
    model_pose_free(&pose);
    return gait;
}

/* ---- Foot IK -------------------------------------------------------------- */

static Vec3 pose_position(const ModelPose* pose, int32_t node) {
    Mat4 m = pose->node_world[node];
    return vec3(MAT4_AT(m, 0, 3), MAT4_AT(m, 1, 3), MAT4_AT(m, 2, 3));
}

static bool is_joint(const Model* model, int32_t node) {
    for (uint32_t j = 0; j < model->joint_count; ++j) {
        if ((int32_t)model->joint_nodes[j] == node) return true;
    }
    return false;
}

/* The joints' height range in a pose. */
static float skeleton_height(const Model* model, const ModelPose* pose, float* lowest_out) {
    float lowest = FLT_MAX, highest = -FLT_MAX;
    for (uint32_t i = 0; i < model->node_count; ++i) {
        if (!is_joint(model, (int32_t)i)) continue;
        float y = pose_position(pose, (int32_t)i).y;
        lowest = fminf(lowest, y);
        highest = fmaxf(highest, y);
    }
    *lowest_out = lowest;
    return highest > lowest ? highest - lowest : 0.0f;
}

/* The chains shaped like legs in one pose (see model_find_legs). */
static uint32_t legs_in_pose(const Model* model, const ModelPose* pose, LegChain* legs, uint32_t max_legs) {
    float lowest;
    float height = skeleton_height(model, pose, &lowest);
    if (!(height > 0.0f)) return 0;
    float near_ground = lowest + 0.2f * height;
    uint32_t count = 0;
    for (uint32_t i = 0; i < model->node_count && count < max_legs; ++i) {
        int32_t foot = (int32_t)i;
        if (!is_joint(model, foot) || pose_position(pose, foot).y > near_ground) continue;
        int32_t knee = model->nodes[foot].parent;
        if (knee < 0 || !is_joint(model, knee)) continue;
        /* The top of the part near the ground (a paw, not its toes). */
        if (pose_position(pose, knee).y <= near_ground) continue;
        int32_t hip = model->nodes[knee].parent;
        if (hip < 0 || !is_joint(model, hip)) continue;
        /* A leg stands up from the foot, more down than across: a tail
         * trailing behind on the ground doesn't. */
        Vec3 down = vec3_sub(pose_position(pose, hip), pose_position(pose, foot));
        if (down.y < 0.25f * height || down.y < sqrtf(down.x * down.x + down.z * down.z)) continue;
        legs[count++] = (LegChain){hip, knee, foot};
    }
    return count;
}

#define LEG_SAMPLES 16
uint32_t model_find_legs(const Model* model, int32_t animation, float gait_speed, bool root_motion, LegChain* legs,
                         uint32_t max_legs) {
    if (model->node_count == 0 || model->joint_count == 0) return 0;
    float duration = animation >= 0 && animation < (int32_t)model->animation_count
                         ? model->animations[animation].duration : 0.0f;
    uint32_t samples = duration > 0.0f ? LEG_SAMPLES : 1;
    /* Every chain shaped like a leg at some moment, and where each foot is
     * at every moment. */
    LegChain found[LEG_SAMPLES];
    Vec3 feet[LEG_SAMPLES][LEG_SAMPLES]; /* [chain][moment] */
    uint32_t found_count = 0;
    ModelPose pose;
    model_pose_init(model, &pose);
    float lowest, height = skeleton_height(model, &pose, &lowest);
    for (uint32_t s = 0; s < samples; ++s) {
        model_pose_update(model, &pose, animation, duration * (float)s / (float)samples);
        LegChain chains[LEG_SAMPLES];
        uint32_t count = legs_in_pose(model, &pose, chains, LEG_SAMPLES);
        for (uint32_t k = 0; k < count; ++k) {
            bool known = false;
            for (uint32_t i = 0; i < found_count; ++i) known = known || found[i].foot == chains[k].foot;
            if (!known && found_count < LEG_SAMPLES) found[found_count++] = chains[k];
        }
    }
    for (uint32_t s = 0; s < samples; ++s) {
        model_pose_update(model, &pose, animation, duration * (float)s / (float)samples);
        for (uint32_t i = 0; i < found_count; ++i) feet[i][s] = pose_position(&pose, found[i].foot);
    }
    model_pose_free(&pose);

    /* A foot carries weight: while it's down, it slides backwards under the
     * body at the walk's speed (or stays put, if the walk moves itself
     * forward), as animation_measure_gait expects. A hand hanging as low
     * swings, and a tail drags. Keep the feet that move like that for a
     * quarter of the cycle or more. */
    uint32_t count = 0;
    for (uint32_t i = 0; i < found_count && count < max_legs; ++i) {
        if (gait_speed > 0.0f && samples > 1) {
            float low = FLT_MAX;
            for (uint32_t s = 0; s < samples; ++s) low = fminf(low, feet[i][s].y);
            float dt = duration / (float)samples, expected = root_motion ? 0.0f : -gait_speed;
            uint32_t planted = 0;
            for (uint32_t s = 0; s < samples; ++s) {
                Vec3 next = feet[i][(s + 1) % samples], previous = feet[i][(s + samples - 1) % samples];
                float speed = (next.z - previous.z) / (2.0f * dt);
                bool down = feet[i][s].y <= low + 0.05f * height;
                if (down && fabsf(speed - expected) <= 0.35f * gait_speed) ++planted;
            }
            if (4 * planted < samples) continue;
        }
        legs[count++] = found[i];
    }
    return count;
}

/* Whether `node` is `root` or below it. */
static bool in_subtree(const Model* model, int32_t node, int32_t root) {
    for (int32_t n = node; n >= 0; n = model->nodes[n].parent) {
        if (n == root) return true;
    }
    return false;
}

/* Turns the node `root` and everything below it by `angle` about `axis`,
 * through `pivot` (model space). */
static void rotate_subtree(const Model* model, ModelPose* pose, int32_t root, Vec3 pivot, Vec3 axis, float angle) {
    if (fabsf(angle) < 1e-7f) return;
    Mat4 turn = mat4_mul(mat4_translate(pivot), mat4_mul(mat4_rotate(axis, angle), mat4_translate(vec3_neg(pivot))));
    for (uint32_t i = 0; i < model->node_count; ++i) {
        if (in_subtree(model, (int32_t)i, root)) pose->node_world[i] = mat4_mul(turn, pose->node_world[i]);
    }
}

static float angle_between(Vec3 a, Vec3 b) {
    float d = vec3_dot(vec3_normalize(a), vec3_normalize(b));
    return acosf(fmaxf(-1.0f, fminf(1.0f, d)));
}

void model_pose_two_bone_ik(const Model* model, ModelPose* pose, const LegChain* leg, Vec3 target) {
    Vec3 a = pose_position(pose, leg->hip), b = pose_position(pose, leg->knee), c = pose_position(pose, leg->foot);
    float upper = vec3_length(vec3_sub(b, a)), lower = vec3_length(vec3_sub(c, b));
    if (!(upper > 0.0f) || !(lower > 0.0f)) return;
    /* As far as the leg reaches: just short of straight, and not folded flat. */
    float eps = 1e-3f * (upper + lower);
    float reach = fmaxf(fabsf(upper - lower) + eps, fminf(upper + lower - eps, vec3_length(vec3_sub(target, a))));

    /* The angles of the triangle hip-knee-foot now, and those it needs for
     * the foot to be `reach` from the hip (the law of cosines). */
    Vec3 ac = vec3_sub(c, a), ab = vec3_sub(b, a), ba = vec3_neg(ab), bc = vec3_sub(c, b), at = vec3_sub(target, a);
    float hip_now = angle_between(ac, ab), knee_now = angle_between(ba, bc);
    float hip_want = acosf(fmaxf(-1.0f, fminf(1.0f, (lower * lower - upper * upper - reach * reach) /
                                                        (-2.0f * upper * reach))));
    float knee_want = acosf(fmaxf(-1.0f, fminf(1.0f, (reach * reach - upper * upper - lower * lower) /
                                                         (-2.0f * upper * lower))));
    /* The leg bends in its own plane, the one through hip, knee and foot
     * (straight, it has none: then sideways, model-space x). */
    Vec3 bend = vec3_cross(ac, ab);
    if (vec3_length(bend) < 1e-6f * upper * upper) bend = vec3(1.0f, 0.0f, 0.0f);
    bend = vec3_normalize(bend);
    /* 1. Bend the knee and the hip in that plane, so the foot is at the
     *    right distance, along the same line from the hip as before. (A
     *    positive turn about ac x ab turns ac towards ab: at the hip it
     *    widens the hip's angle, at the knee it opens the knee.)
     * 2. Swing the whole leg about the hip from that line to the target. */
    rotate_subtree(model, pose, leg->knee, b, bend, knee_want - knee_now);
    rotate_subtree(model, pose, leg->hip, a, bend, hip_want - hip_now);
    Vec3 swing = vec3_cross(ac, at);
    if (vec3_length(swing) > 1e-9f) rotate_subtree(model, pose, leg->hip, a, swing, angle_between(ac, at));
}
