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
    /* Root motion: this node's horizontal position (model-space x and z) is
     * held at pin_x, pin_z, so an animation that walks forward plays in
     * place, and whoever moves the model moves it instead. -1 = none. */
    int32_t pin_node;
    float pin_x, pin_z;
    /* Scratch space: each node's local transform as layers pile up (0), under
     * the layer being added (1) and at an additive layer's reference time
     * (2), and which nodes they animate; the same for morph weights. */
    Vec3* translation[3];
    Vec4* rotation[3];
    Vec3* scale[3];
    bool* animated[3];
    float* layer_weights;
    float* reference_weights;
} ModelPose;

/*
 * Layers: a pose made of several animations, applied in order on top of the
 * rest pose.
 *
 * - A MIX layer moves the pose so far towards its animation by its weight
 *   (lerp, slerp for rotations). At weight 1 it replaces it. A cross-fade is
 *   two MIX layers: the old animation at 1, the new one at the fade's progress.
 * - An ADDITIVE layer adds its animation's change since `reference_time` (its
 *   first frame, usually): an animation of a head turning, added on top of a
 *   walk, turns the walking head. Weight 1 adds all of it, 0.5 half.
 *
 * `node_mask` (one value per node, or NULL for all of them) scales the weight
 * node by node, to limit a layer to part of a skeleton: see model_node_mask.
 */
typedef enum AnimationLayerMode {
    ANIMATION_LAYER_MIX,
    ANIMATION_LAYER_ADDITIVE,
} AnimationLayerMode;

typedef struct AnimationLayer {
    int32_t animation; /* -1 for the rest pose */
    float time;        /* seconds into the animation (it loops) */
    float weight;      /* 0 to 1 */
    AnimationLayerMode mode;
    float reference_time;   /* ADDITIVE: the pose that counts as no change */
    const float* node_mask; /* per node, 0 to 1; NULL for every node */
} AnimationLayer;

/* Poses the model with these layers, applied in order. */
void model_pose_layers(const Model* model, ModelPose* pose, const AnimationLayer* layers, uint32_t layer_count);

/* Fills mask (node_count values) with 1 for `node` and everything below it
 * in the hierarchy, 0 elsewhere. */
void model_node_mask(const Model* model, uint32_t node, float* mask);

/* The node with this name, or -1. */
int32_t model_find_node(const Model* model, const char* name);

/* The first animation whose name contains `part`, ignoring case, or -1. */
int32_t model_find_animation(const Model* model, const char* part);

/*
 * Blending two cycles, such as a walk and a run: they only mix well if their
 * feet move together, so both play at the same phase (fraction of their
 * cycle), and the blended cycle takes the weighted mix of their durations.
 * Advances *phase by dt seconds of the blend at `weight` (0: all of a, 1:
 * all of b), and returns each animation's time at the new phase.
 */
void animation_sync_advance(const Model* model, int32_t a, int32_t b, float weight, float dt, float* phase,
                            float* time_a, float* time_b);

/* MIX layers apply one after the other, so mixing a blend of a and b (b at
 * `weight`) in at `fade` over the pose below, as
 * (1 - fade) * below + fade * ((1 - weight) * a + weight * b),
 * takes these two layer weights, for a then b. */
void animation_blend_layer_weights(float fade, float weight, float* weight_a, float* weight_b);

/* MIX layers apply one after the other: each moves the pose so far towards
 * its own. To end with `shares[i]` of each layer's animation (and what's
 * left of 1 for the pose below them all), layer i needs weight
 * shares[i] / (that remainder + shares[0..i]): every later layer scales it
 * down by 1 - its weight. */
void animation_mix_weights(const float* shares, uint32_t count, float* weights);

/* How a cycle (a walk, a run) moves over the ground. */
typedef struct Gait {
    float speed;       /* model units per second, along the model's forward (+Z), at normal speed; 0 = unknown */
    int32_t root_node; /* the node that travels if the animation moves itself forward (root motion), else -1 */
} Gait;

/* Measures a cycle's ground speed. If the animation moves the model forward
 * (its topmost translated node travels over a cycle), that travel is the
 * speed. If it walks in place, the feet tell: a foot on the ground moves
 * backwards, relative to the body, exactly as fast as the body moves over
 * the ground. At each moment the foot is the lowest joint that moves (of
 * those named like feet, if some are), when it is down near the ground. */
Gait animation_measure_gait(const Model* model, int32_t animation);

/*
 * Foot IK (inverse kinematics): moving a foot to a point by bending its leg,
 * for feet that stand on uneven ground instead of the flat plane the
 * animation was made on.
 *
 * A leg is a two-bone chain: hip, knee and foot joints. The triangle they
 * make has two sides of fixed length (the bones), so for the foot to be a
 * given distance from the hip, the law of cosines gives the angles at the
 * hip and the knee. The leg keeps bending in its plane (the knee points the
 * way it pointed), then the whole leg swings about the hip to the target.
 */
typedef struct LegChain {
    int32_t hip, knee, foot; /* nodes */
} LegChain;

/* The model's legs, from its walk (`animation`, sampled over a cycle; or the
 * rest pose if -1).
 * 1. Chains shaped like legs at some moment: a joint near the ground (in the
 *    lowest fifth of the skeleton's height: ankles and wrists sit a little
 *    above it), the top one of its kind (a paw rather than its toes), with
 *    its parent as the knee and its grandparent as the hip, which must stand
 *    well above it, more above than beside it (not a tail on the ground).
 * 2. With the walk's speed (gait_speed > 0, model units per second, see
 *    animation_measure_gait), only the feet that are planted for a quarter
 *    of the cycle or more: down near their lowest, sliding backwards at that
 *    speed (or still, with root_motion). Hands that hang as low swing.
 * Returns how many, up to max_legs. */
uint32_t model_find_legs(const Model* model, int32_t animation, float gait_speed, bool root_motion, LegChain* legs,
                         uint32_t max_legs);

/* Bends the leg so that its foot reaches `target` (model space), or points
 * at it as far as the leg reaches. Changes pose->node_world of the leg and
 * what hangs from it; call model_pose_refresh after the last leg. */
void model_pose_two_bone_ik(const Model* model, ModelPose* pose, const LegChain* leg, Vec3 target);

/* The joint matrices and bounds again, after node_world was changed. */
void model_pose_refresh(const Model* model, ModelPose* pose);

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
