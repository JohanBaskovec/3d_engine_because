#ifndef ENGINE_ANIMATION_H
#define ENGINE_ANIMATION_H

#include "render/model.h"

/*
 * A model's pose: where every node is, for one point in one of its
 * animations. Each animated instance of a model needs its own pose; the
 * model itself (geometry, keyframes) is shared.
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
    Vec3 *skin_min, *skin_max; /* per skin: model-space box around the deformed vertices */
    Vec3 bounds_min, bounds_max; /* model-space box around everything */
    /* Scratch space: each node's local transform while it's being animated. */
    Vec3* translation;
    Vec4* rotation;
    Vec3* scale;
    bool* animated;
} ModelPose;

/* Allocates a pose and sets it to the rest pose. */
void model_pose_init(const Model* model, ModelPose* pose);
void model_pose_free(ModelPose* pose);

/* Poses the model at `time` seconds into an animation (looping), or in the
 * rest pose if `animation` is out of range (e.g. -1). */
void model_pose_update(const Model* model, ModelPose* pose, int32_t animation, float time);

#endif
