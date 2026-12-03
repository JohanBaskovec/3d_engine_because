#include "render/animation.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"

void model_pose_init(const Model* model, ModelPose* pose) {
    memset(pose, 0, sizeof(*pose));
    uint32_t nodes = model->node_count ? model->node_count : 1;
    uint32_t joints = model->joint_count ? model->joint_count : 1;
    uint32_t skins = model->skin_count ? model->skin_count : 1;
    pose->node_world = malloc(sizeof(Mat4) * nodes);
    pose->joint_matrices = malloc(sizeof(Mat4) * joints);
    pose->skin_min = malloc(sizeof(Vec3) * skins);
    pose->skin_max = malloc(sizeof(Vec3) * skins);
    pose->translation = malloc(sizeof(Vec3) * nodes);
    pose->rotation = malloc(sizeof(Vec4) * nodes);
    pose->scale = malloc(sizeof(Vec3) * nodes);
    pose->animated = malloc(sizeof(bool) * nodes);
    if (!pose->animated || !pose->node_world || !pose->joint_matrices || !pose->skin_min || !pose->skin_max || !pose->translation ||
        !pose->rotation || !pose->scale) {
        FATAL("Out of memory");
    }
    model_pose_update(model, pose, -1, 0.0f);
}

void model_pose_free(ModelPose* pose) {
    free(pose->node_world);
    free(pose->joint_matrices);
    free(pose->skin_min);
    free(pose->skin_max);
    free(pose->translation);
    free(pose->rotation);
    free(pose->scale);
    free(pose->animated);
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

/* Evaluates a sampler at time t into out[components]. */
static void sample(const AnimationSampler* s, float t, float* out) {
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
            if (n == 4) {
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
            if (n == 4) {
                Vec4 q = quat_normalize(vec4(out[0], out[1], out[2], out[3]));
                out[0] = q.x, out[1] = q.y, out[2] = q.z, out[3] = q.w;
            }
            break;
        }
    }
}

static void expand(Vec3* lo, Vec3* hi, Vec3 a, Vec3 b) {
    *lo = vec3(fminf(lo->x, a.x), fminf(lo->y, a.y), fminf(lo->z, a.z));
    *hi = vec3(fmaxf(hi->x, b.x), fmaxf(hi->y, b.y), fmaxf(hi->z, b.z));
}

void model_pose_update(const Model* model, ModelPose* pose, int32_t animation, float time) {
    const Animation* anim =
        animation >= 0 && (uint32_t)animation < model->animation_count ? &model->animations[animation] : NULL;

    /* Local transforms: start from the rest pose, let the animation's
     * channels replace parts of it. A node keeps its rest matrix unless a
     * channel touches it (glTF nodes given as matrices are never animated). */
    bool* animated = pose->animated;
    for (uint32_t i = 0; i < model->node_count; ++i) {
        animated[i] = false;
        pose->translation[i] = model->nodes[i].translation;
        pose->rotation[i] = model->nodes[i].rotation;
        pose->scale[i] = model->nodes[i].scale;
    }
    if (anim) {
        float t = anim->duration > 0.0f ? fmodf(time, anim->duration) : 0.0f;
        if (t < 0.0f) t += anim->duration;
        for (uint32_t c = 0; c < anim->channel_count; ++c) {
            const AnimationChannel* ch = &anim->channels[c];
            const AnimationSampler* s = &anim->samplers[ch->sampler];
            float v[4] = {0};
            sample(s, t, v);
            animated[ch->node] = true;
            switch (ch->path) {
                case ANIMATION_TRANSLATION: pose->translation[ch->node] = vec3(v[0], v[1], v[2]); break;
                case ANIMATION_ROTATION: pose->rotation[ch->node] = vec4(v[0], v[1], v[2], v[3]); break;
                case ANIMATION_SCALE: pose->scale[ch->node] = vec3(v[0], v[1], v[2]); break;
            }
        }
    }

    /* World (model-space) transforms; parents come first. */
    for (uint32_t i = 0; i < model->node_count; ++i) {
        const ModelNode* node = &model->nodes[i];
        Mat4 local = animated[i] ? mat4_from_trs(pose->translation[i], pose->rotation[i], pose->scale[i])
                                             : node->rest_local;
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
            Mat4 m = draw->node != MODEL_NO_NODE ? pose->node_world[draw->node] : draw->transform;
            aabb_transform(m, prim->bounds_min, prim->bounds_max, &dlo, &dhi);
        }
        expand(&lo, &hi, dlo, dhi);
    }
    if (lo.x > hi.x) lo = hi = vec3(0.0f, 0.0f, 0.0f);
    pose->bounds_min = lo;
    pose->bounds_max = hi;
}
