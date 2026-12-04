#include "render/animation.h"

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
    pose->blend_weights = alloc_array(model->weight_count, sizeof(float));
    pose->skin_min = alloc_array(model->skin_count, sizeof(Vec3));
    pose->skin_max = alloc_array(model->skin_count, sizeof(Vec3));
    for (int i = 0; i < 2; ++i) {
        pose->translation[i] = alloc_array(nodes, sizeof(Vec3));
        pose->rotation[i] = alloc_array(nodes, sizeof(Vec4));
        pose->scale[i] = alloc_array(nodes, sizeof(Vec3));
        pose->animated[i] = alloc_array(nodes, sizeof(bool));
    }
    model_pose_update(model, pose, -1, 0.0f);
}

void model_pose_free(ModelPose* pose) {
    free(pose->node_world);
    free(pose->joint_matrices);
    free(pose->weights);
    free(pose->blend_weights);
    free(pose->skin_min);
    free(pose->skin_max);
    for (int i = 0; i < 2; ++i) {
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

void model_pose_blend(const Model* model, ModelPose* pose, int32_t from, float from_time, int32_t to, float to_time,
                      float blend) {
    /* Local transforms: set 0 ends up holding the result. */
    Vec3* translation = pose->translation[0];
    Vec4* rotation = pose->rotation[0];
    Vec3* scale = pose->scale[0];
    bool* animated = pose->animated[0];
    if (blend >= 1.0f) {
        evaluate(model, to, to_time, translation, rotation, scale, pose->weights, animated);
    } else {
        evaluate(model, from, from_time, translation, rotation, scale, pose->weights, animated);
        if (blend > 0.0f) {
            evaluate(model, to, to_time, pose->translation[1], pose->rotation[1], pose->scale[1],
                     pose->blend_weights, pose->animated[1]);
            for (uint32_t i = 0; i < model->node_count; ++i) {
                translation[i] = vec3_lerp(translation[i], pose->translation[1][i], blend);
                rotation[i] = quat_slerp(rotation[i], pose->rotation[1][i], blend);
                scale[i] = vec3_lerp(scale[i], pose->scale[1][i], blend);
                animated[i] = animated[i] || pose->animated[1][i];
            }
            for (uint32_t w = 0; w < model->weight_count; ++w) {
                pose->weights[w] += (pose->blend_weights[w] - pose->weights[w]) * blend;
            }
        }
    }

    /* World (model-space) transforms; parents come first. A node keeps its
     * rest matrix unless something animates it (glTF nodes given as matrices
     * are never animated). */
    for (uint32_t i = 0; i < model->node_count; ++i) {
        const ModelNode* node = &model->nodes[i];
        Mat4 local = animated[i] ? mat4_from_trs(translation[i], rotation[i], scale[i]) : node->rest_local;
        pose->node_world[i] = node->parent >= 0 ? mat4_mul(pose->node_world[node->parent], local) : local;
    }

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

void model_pose_update(const Model* model, ModelPose* pose, int32_t animation, float time) {
    model_pose_blend(model, pose, animation, time, -1, 0.0f, 0.0f);
}
