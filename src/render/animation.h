#ifndef ENGINE_ANIMATION_H
#define ENGINE_ANIMATION_H

#include "render/model.h"

/*
 * A model's pose: where every node is, and its morph target weights, for
 * one point in one of its animations (or a cross-fade between two). Each
 * animated instance of a model needs its own pose; the model itself
 * (geometry, keyframes) is shared.
 *
 *   ModelPose pose;
 *   model_pose_init(&model, &pose);
 *   ...each frame:
 *   model_pose_update(&model, &pose, animation_index, time_in_seconds);
 *   renderer_draw_model_posed(&renderer, &model, &pose, transform);
 */
typedef struct ModelPose {
    Mat4* node_world;     /* per node, in model space */
    Mat4* joint_matrices; /* per joint: bind-pose model space -> posed model space */
    float* weights;       /* morph target weights, laid out like Model.rest_weights */
    Vec3 *skin_min, *skin_max;   /* per skin: model-space box around the deformed vertices */
    Vec3 bounds_min, bounds_max; /* model-space box around everything */
    /* Scratch space: each node's local transform under the two animations
     * being blended, and which nodes they animate. */
    Vec3* translation[2];
    Vec4* rotation[2];
    Vec3* scale[2];
    bool* animated[2];
    float* blend_weights;
} ModelPose;

/* Allocates a pose and sets it to the rest pose. */
void model_pose_init(const Model* model, ModelPose* pose);
void model_pose_free(ModelPose* pose);

/* Poses the model at `time` seconds into an animation (looping), or in the
 * rest pose if `animation` is out of range (e.g. -1). */
void model_pose_update(const Model* model, ModelPose* pose, int32_t animation, float time);

/* Cross-fade: animation `from` at from_time mixed with `to` at to_time;
 * blend 0 is all `from`, 1 all `to`. Either may be -1 for the rest pose. */
void model_pose_blend(const Model* model, ModelPose* pose, int32_t from, float from_time, int32_t to, float to_time,
                      float blend);

/* Box around a primitive's vertices once morphed with these weights (in
 * the primitive's own space). */
void model_morphed_bounds(const Model* model, const Primitive* prim, const float* weights, uint32_t weight_count,
                          Vec3* out_min, Vec3* out_max);

/* The weights that morph a draw's primitive in this pose, and how many
 * (0 if it has no morph targets). */
uint32_t model_draw_weights(const Model* model, const ModelPose* pose, const ModelDraw* draw, const float** out);

#endif
