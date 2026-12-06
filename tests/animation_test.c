/* Unit tests for animation playback (animation.c): keyframe interpolation,
 * the node hierarchy, skinned bounds, layers (mixed, masked, additive) and
 * synchronised cycles, gait measurement, the walking character
 * (character.c), its collision with a level (collision.c) and foot IK. Runs on the CPU
 * only. */

#define _DEFAULT_SOURCE /* mkdtemp */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "render/adaptive_resolution.h"
#include "render/animation.h"
#include "core/array.h"
#include "render/astc.h"
#include "platform/gyro.h"
#include "render/flipbook.h"
#include "render/menu.h"
#include "render/light_clusters.h"
#include "render/texture_cache.h"
#include "scene/character.h"
#include "scene/effect.h"
#include "scene/entity.h"
#include "scene/navigation.h"
#include "scene/npc.h"
#include "scene/scene_edit.h"

static int failures = 0;

static void check(bool ok, const char* what, float got, float want) {
    if (!ok) {
        printf("FAIL: %s: got %f, want %f\n", what, got, want);
        ++failures;
    }
}

static void check_near(const char* what, float got, float want) {
    check(fabsf(got - want) < 1e-4f, what, got, want);
}

/* Position of a node in model space. */
static Vec3 node_position(const ModelPose* pose, uint32_t node) {
    Mat4 m = pose->node_world[node];
    return vec3(MAT4_AT(m, 0, 3), MAT4_AT(m, 1, 3), MAT4_AT(m, 2, 3));
}

static ModelNode rest_node(int32_t parent) {
    ModelNode n = {.parent = parent, .rotation = {0.0f, 0.0f, 0.0f, 1.0f}, .scale = {1.0f, 1.0f, 1.0f}};
    n.rest_local = mat4_identity();
    return n;
}

/* One animation with one channel moving node 0. */
static float s_times[8], s_values[32];
static AnimationSampler s_sampler;
static AnimationChannel s_channel;
static Animation s_animation;
static ModelNode s_nodes[2];
static Model s_model;

static void setup_single(AnimationPath path, AnimationInterpolation interp, const float* times, uint32_t keys,
                         const float* values, uint32_t components) {
    uint32_t per_key = components * (interp == ANIMATION_CUBIC ? 3 : 1);
    memcpy(s_times, times, sizeof(float) * keys);
    memcpy(s_values, values, sizeof(float) * keys * per_key);
    s_sampler = (AnimationSampler){s_times, s_values, keys, components, interp};
    s_channel = (AnimationChannel){0, path, 0};
    s_animation = (Animation){.duration = times[keys - 1], .samplers = &s_sampler, .sampler_count = 1,
                              .channels = &s_channel, .channel_count = 1};
    s_nodes[0] = rest_node(-1);
    s_model = (Model){.nodes = s_nodes, .node_count = 1, .animations = &s_animation, .animation_count = 1};
}

static void test_step_and_linear(void) {
    const float times[3] = {0.0f, 1.0f, 2.0f};
    const float values[9] = {0, 0, 0, 1, 0, 0, 3, 0, 0};
    ModelPose pose;

    setup_single(ANIMATION_TRANSLATION, ANIMATION_STEP, times, 3, values, 3);
    model_pose_init(&s_model, &pose);
    model_pose_update(&s_model, &pose, 0, 0.5f);
    check_near("step holds the previous key", node_position(&pose, 0).x, 0.0f);
    model_pose_update(&s_model, &pose, 0, 1.5f);
    check_near("step after the second key", node_position(&pose, 0).x, 1.0f);
    model_pose_free(&pose);

    setup_single(ANIMATION_TRANSLATION, ANIMATION_LINEAR, times, 3, values, 3);
    model_pose_init(&s_model, &pose);
    model_pose_update(&s_model, &pose, 0, 0.25f);
    check_near("linear in the first interval", node_position(&pose, 0).x, 0.25f);
    model_pose_update(&s_model, &pose, 0, 1.5f);
    check_near("linear in the second interval", node_position(&pose, 0).x, 2.0f);
    model_pose_update(&s_model, &pose, 0, 2.5f); /* loops: same as 0.5 */
    check_near("looping", node_position(&pose, 0).x, 0.5f);
    model_pose_update(&s_model, &pose, -1, 1.0f);
    check_near("rest pose", node_position(&pose, 0).x, 0.0f);
    model_pose_free(&pose);
}

static void test_clamp_before_first_key(void) {
    const float times[2] = {1.0f, 2.0f};
    const float values[6] = {5, 0, 0, 7, 0, 0};
    ModelPose pose;
    setup_single(ANIMATION_TRANSLATION, ANIMATION_LINEAR, times, 2, values, 3);
    model_pose_init(&s_model, &pose);
    model_pose_update(&s_model, &pose, 0, 0.5f);
    check_near("before the first key holds it", node_position(&pose, 0).x, 5.0f);
    model_pose_free(&pose);
}

static void test_slerp(void) {
    /* Identity to 90 degrees around Y: halfway is 45 degrees. */
    float s = sinf(VM_PI / 4.0f), c = cosf(VM_PI / 4.0f);
    const float times[2] = {0.0f, 1.0f};
    const float values[8] = {0, 0, 0, 1, 0, s, 0, c};
    ModelPose pose;
    setup_single(ANIMATION_ROTATION, ANIMATION_LINEAR, times, 2, values, 4);
    model_pose_init(&s_model, &pose);
    model_pose_update(&s_model, &pose, 0, 0.5f);
    /* Rotating +X by 45 degrees around +Y gives (cos 45, 0, -sin 45). */
    Mat4 m = pose.node_world[0];
    check_near("slerp x axis, x", MAT4_AT(m, 0, 0), cosf(VM_PI / 4.0f));
    check_near("slerp x axis, z", MAT4_AT(m, 2, 0), -sinf(VM_PI / 4.0f));
    model_pose_free(&pose);
}

static void test_cubic(void) {
    /* Keys 2 s apart, values 0 and 2, tangents of 1 unit per second: the
     * spline is the straight line x = t. Tangents must be scaled by the key
     * interval, or this bends. Each key: in-tangent, value, out-tangent. */
    const float times[2] = {0.0f, 2.0f};
    const float values[18] = {1, 0, 0, 0, 0, 0, 1, 0, 0, /* key 0 */
                              1, 0, 0, 2, 0, 0, 1, 0, 0}; /* key 1 */
    ModelPose pose;
    setup_single(ANIMATION_TRANSLATION, ANIMATION_CUBIC, times, 2, values, 3);
    model_pose_init(&s_model, &pose);
    model_pose_update(&s_model, &pose, 0, 0.5f);
    check_near("cubic straight line at 0.5 s", node_position(&pose, 0).x, 0.5f);
    model_pose_update(&s_model, &pose, 0, 1.5f);
    check_near("cubic straight line at 1.5 s", node_position(&pose, 0).x, 1.5f);

    /* Flat tangents: smoothstep from 0 to 2, so a quarter of the way in time
     * is 2 * (3u^2 - 2u^3) = 0.3125. */
    float flat[18] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0};
    setup_single(ANIMATION_TRANSLATION, ANIMATION_CUBIC, times, 2, flat, 3);
    model_pose_update(&s_model, &pose, 0, 0.5f);
    check_near("cubic with flat tangents", node_position(&pose, 0).x, 0.3125f);
    model_pose_free(&pose);
}

static void test_hierarchy_and_skin(void) {
    /* Parent at (1,0,0) rotated 90 degrees around Z; child 1 unit up in the
     * parent's space ends up at (1,0,0) + rot(0,1,0) = (0,0,0). */
    float s = sinf(VM_PI / 4.0f), c = cosf(VM_PI / 4.0f);
    ModelNode nodes[2] = {rest_node(-1), rest_node(0)};
    nodes[0].translation = vec3(1, 0, 0);
    nodes[0].rotation = vec4(0, 0, s, c);
    nodes[0].rest_local = mat4_from_trs(nodes[0].translation, nodes[0].rotation, nodes[0].scale);
    nodes[1].translation = vec3(0, 1, 0);
    nodes[1].rest_local = mat4_translate(nodes[1].translation);

    /* A skin with the child as its only joint, bound where the child rests
     * when the parent isn't rotated, at (1,1,0); it moves a unit box around
     * that point. */
    Skin skin = {.first_joint = 0, .joint_count = 1};
    uint32_t joint_nodes[1] = {1};
    Mat4 inverse_bind[1] = {mat4_translate(vec3(-1, -1, 0))};
    Vec3 jmin[1] = {vec3(0.5f, 0.5f, -0.5f)}, jmax[1] = {vec3(1.5f, 1.5f, 0.5f)};
    Primitive prim = {.bounds_min = jmin[0], .bounds_max = jmax[0], .first_skin_vertex = 0};
    ModelDraw draw = {.transform = mat4_identity(), .primitive = 0, .node = 1, .skin = 0};
    Model model = {.nodes = nodes, .node_count = 2, .skins = &skin, .skin_count = 1, .joint_nodes = joint_nodes,
                   .inverse_bind_matrices = inverse_bind, .joint_bounds_min = jmin, .joint_bounds_max = jmax,
                   .joint_count = 1, .primitives = &prim, .primitive_count = 1, .draws = &draw, .draw_count = 1};

    ModelPose pose;
    model_pose_init(&model, &pose);
    Vec3 p = node_position(&pose, 1);
    check_near("child x", p.x, 0.0f);
    check_near("child y", p.y, 0.0f);
    /* The box (centred on the bind position) now surrounds the child's new position. */
    check_near("skin box min x", pose.skin_min[0].x, -0.5f);
    check_near("skin box max y", pose.skin_max[0].y, 0.5f);
    check_near("model box max x", pose.bounds_max.x, 0.5f);
    model_pose_free(&pose);
}

static void test_weights_and_morph_bounds(void) {
    /* Four morph targets: four values per key, which must be lerped one by
     * one (not mistaken for a quaternion). */
    const float times[2] = {0.0f, 1.0f};
    const float values[8] = {0, 0, 0, 0, 1, 0.5f, 0, -1};
    float rest_weights[4] = {0.25f, 0.25f, 0.25f, 0.25f};
    Vec3 tmin[4] = {vec3(0, 0, 0), vec3(0, 0, 0), vec3(0, 0, 0), vec3(0, -2, 0)};
    Vec3 tmax[4] = {vec3(0, 1, 0), vec3(1, 0, 0), vec3(0, 0, 0), vec3(0, 0, 0)};
    Primitive prim = {.bounds_min = vec3(-1, -1, -1), .bounds_max = vec3(1, 1, 1), .morph_target_count = 4,
                      .first_morph_target = 0, .first_skin_vertex = -1};
    ModelNode node = rest_node(-1);
    node.first_weight = 0;
    node.weight_count = 4;
    ModelDraw draw = {.transform = mat4_identity(), .primitive = 0, .node = 0, .skin = -1};
    AnimationSampler sampler = {(float*)times, (float*)values, 2, 4, ANIMATION_LINEAR};
    AnimationChannel channel = {0, ANIMATION_WEIGHTS, 0};
    Animation anim = {.duration = 1.0f, .samplers = &sampler, .sampler_count = 1, .channels = &channel,
                      .channel_count = 1};
    Model model = {.nodes = &node, .node_count = 1, .rest_weights = rest_weights, .weight_count = 4,
                   .morph_target_min = tmin, .morph_target_max = tmax, .morph_target_count = 4,
                   .primitives = &prim, .primitive_count = 1, .draws = &draw, .draw_count = 1,
                   .animations = &anim, .animation_count = 1};

    ModelPose pose;
    model_pose_init(&model, &pose);
    check_near("rest weight", pose.weights[1], 0.25f);
    model_pose_update(&model, &pose, 0, 0.5f);
    check_near("weight 0 lerped", pose.weights[0], 0.5f);
    check_near("weight 1 lerped", pose.weights[1], 0.25f);
    check_near("weight 3 lerped", pose.weights[3], -0.5f);
    /* Target 0 lifts by up to 0.5 * 1, target 1 pushes +x by 0.25, target 3
     * (delta -2..0 in y, weight -0.5) can lift by up to 1 more. */
    check_near("morphed box max y", pose.bounds_max.y, 1.0f + 0.5f + 1.0f);
    check_near("morphed box max x", pose.bounds_max.x, 1.25f);
    check_near("morphed box min y", pose.bounds_min.y, -1.0f);
    model_pose_free(&pose);
}

static void test_cross_fade(void) {
    /* Two animations moving node 0 to x = 2 and x = 4: halfway through a
     * fade it's at 3; the rotation of the second is blended in halfway. */
    float s = sinf(VM_PI / 4.0f), c = cosf(VM_PI / 4.0f);
    float times[1] = {0.0f};
    float to_two[3] = {2, 0, 0}, to_four[3] = {4, 0, 0}, quarter_turn[4] = {0, s, 0, c};
    AnimationSampler samplers[3] = {{times, to_two, 1, 3, ANIMATION_LINEAR},
                                    {times, to_four, 1, 3, ANIMATION_LINEAR},
                                    {times, quarter_turn, 1, 4, ANIMATION_LINEAR}};
    AnimationChannel a_channels[1] = {{0, ANIMATION_TRANSLATION, 0}};
    AnimationChannel b_channels[2] = {{0, ANIMATION_TRANSLATION, 0}, {0, ANIMATION_ROTATION, 1}};
    Animation anims[2] = {{.duration = 1.0f, .samplers = &samplers[0], .sampler_count = 1, .channels = a_channels,
                           .channel_count = 1},
                          {.duration = 1.0f, .samplers = &samplers[1], .sampler_count = 2, .channels = b_channels,
                           .channel_count = 2}};
    ModelNode node = rest_node(-1);
    Model model = {.nodes = &node, .node_count = 1, .animations = anims, .animation_count = 2};

    ModelPose pose;
    model_pose_init(&model, &pose);
    model_pose_blend(&model, &pose, 0, 0.0f, 1, 0.0f, 0.5f);
    check_near("fade translation", node_position(&pose, 0).x, 3.0f);
    /* Half of a 90 degree turn around Y: +X goes to (cos 45, 0, -sin 45). */
    check_near("fade rotation", MAT4_AT(pose.node_world[0], 2, 0), -sinf(VM_PI / 4.0f));
    model_pose_blend(&model, &pose, 0, 0.0f, 1, 0.0f, 0.0f);
    check_near("fade start", node_position(&pose, 0).x, 2.0f);
    model_pose_blend(&model, &pose, 0, 0.0f, 1, 0.0f, 1.0f);
    check_near("fade end", node_position(&pose, 0).x, 4.0f);
    model_pose_blend(&model, &pose, -1, 0.0f, 0, 0.0f, 0.25f); /* from the rest pose */
    check_near("fade from rest", node_position(&pose, 0).x, 0.5f);
    model_pose_free(&pose);
}

static void test_node_mask_and_find(void) {
    /* 0 is a root with child 1, whose child is 2; 3 is another root. */
    ModelNode nodes[4] = {rest_node(-1), rest_node(0), rest_node(1), rest_node(-1)};
    snprintf(nodes[1].name, sizeof(nodes[1].name), "Spine");
    Animation anims[2] = {{.name = "Survey"}, {.name = "Fox_Walk"}};
    Model model = {.nodes = nodes, .node_count = 4, .animations = anims, .animation_count = 2};
    float mask[4];
    model_node_mask(&model, 1, mask);
    check(mask[0] == 0.0f && mask[1] == 1.0f && mask[2] == 1.0f && mask[3] == 0.0f, "mask of node 1", mask[0],
          0.0f);
    model_node_mask(&model, 0, mask);
    check(mask[2] == 1.0f && mask[3] == 0.0f, "mask of node 0", mask[3], 0.0f);
    check(model_find_node(&model, "Spine") == 1, "find node", (float)model_find_node(&model, "Spine"), 1.0f);
    check(model_find_node(&model, "Tail") == -1, "missing node", (float)model_find_node(&model, "Tail"), -1.0f);
    check(model_find_animation(&model, "walk") == 1, "find animation ignoring case",
          (float)model_find_animation(&model, "walk"), 1.0f);
    check(model_find_animation(&model, "run") == -1, "missing animation", (float)model_find_animation(&model, "run"),
          -1.0f);
}

/* Two nodes, a root and its child; animation 0 puts both at local x = 2,
 * animation 1 at local x = 4. */
static void test_mix_layers_and_mask(void) {
    float times[1] = {0.0f};
    float two[3] = {2, 0, 0}, four[3] = {4, 0, 0};
    AnimationSampler samplers[2] = {{times, two, 1, 3, ANIMATION_LINEAR}, {times, four, 1, 3, ANIMATION_LINEAR}};
    AnimationChannel a_channels[2] = {{0, ANIMATION_TRANSLATION, 0}, {1, ANIMATION_TRANSLATION, 0}};
    AnimationChannel b_channels[2] = {{0, ANIMATION_TRANSLATION, 0}, {1, ANIMATION_TRANSLATION, 0}};
    Animation anims[2] = {{.duration = 1.0f, .samplers = &samplers[0], .sampler_count = 1, .channels = a_channels,
                           .channel_count = 2},
                          {.duration = 1.0f, .samplers = &samplers[1], .sampler_count = 1, .channels = b_channels,
                           .channel_count = 2}};
    ModelNode nodes[2] = {rest_node(-1), rest_node(0)};
    Model model = {.nodes = nodes, .node_count = 2, .animations = anims, .animation_count = 2};
    ModelPose pose;
    model_pose_init(&model, &pose);

    /* b mixed in at 0.5, but only on the child. */
    float mask[2] = {0.0f, 1.0f};
    AnimationLayer layers[2] = {{.animation = 0, .weight = 1.0f}, {.animation = 1, .weight = 0.5f, .node_mask = mask}};
    model_pose_layers(&model, &pose, layers, 2);
    check_near("masked-out root keeps the layer below", node_position(&pose, 0).x, 2.0f);
    check_near("masked-in child is mixed", node_position(&pose, 1).x, 2.0f + 3.0f);
    /* A layer under weight 1 mixes with the rest pose. */
    AnimationLayer half = {.animation = 1, .weight = 0.25f};
    model_pose_layers(&model, &pose, &half, 1);
    check_near("lone layer mixes with rest", node_position(&pose, 0).x, 1.0f);

    /* Fading a blend of a and b (b at 0.25) in at 0.5 over the rest pose:
     * 0.5 * (0.75 * 2 + 0.25 * 4) = 1.25. */
    AnimationLayer fade[2] = {{.animation = 0}, {.animation = 1}};
    animation_blend_layer_weights(0.5f, 0.25f, &fade[0].weight, &fade[1].weight);
    model_pose_layers(&model, &pose, fade, 2);
    check_near("blend faded in", node_position(&pose, 0).x, 1.25f);
    /* Over another animation (b at 1, a below it): 0.5 * 4 + 0.5 * 2.5. */
    AnimationLayer over[3] = {{.animation = 1, .weight = 1.0f}, {.animation = 0}, {.animation = 1}};
    animation_blend_layer_weights(0.5f, 0.25f, &over[1].weight, &over[2].weight);
    model_pose_layers(&model, &pose, over, 3);
    check_near("blend faded over another", node_position(&pose, 0).x, 3.25f);
    /* Fully faded in: just the blend. */
    animation_blend_layer_weights(1.0f, 0.25f, &over[1].weight, &over[2].weight);
    model_pose_layers(&model, &pose, over, 3);
    check_near("blend fully in", node_position(&pose, 0).x, 2.5f);
    model_pose_free(&pose);
}

static void test_additive(void) {
    /* Animation 0 (the base) puts node 0 at x = 2, turned 90 degrees about X.
     * Animation 1 (additive, 2 s long, sampled at 1 s) moves node 0 up by
     * 1.5 and turns it a further 90 degrees about Y in its own frame, and
     * triples node 1's scale (2 to 6), all relative to its first frame. */
    float s = sinf(VM_PI / 4.0f), c = cosf(VM_PI / 4.0f);
    float one_key[1] = {0.0f}, two_keys[2] = {0.0f, 2.0f};
    float base_t[3] = {2, 0, 0}, base_r[4] = {s, 0, 0, c};
    float add_t[6] = {1, 0, 0, 1, 3, 0};
    /* 90 degrees about Y, then 270: halfway (by slerp) is 180, a change of 90. */
    float s3 = sinf(3.0f * VM_PI / 4.0f), c3 = cosf(3.0f * VM_PI / 4.0f);
    float add_r[8] = {0, s, 0, c, 0, s3, 0, c3};
    float add_s[6] = {2, 2, 2, 10, 10, 10};
    AnimationSampler samplers[5] = {{one_key, base_t, 1, 3, ANIMATION_LINEAR},
                                    {one_key, base_r, 1, 4, ANIMATION_LINEAR},
                                    {two_keys, add_t, 2, 3, ANIMATION_LINEAR},
                                    {two_keys, add_r, 2, 4, ANIMATION_LINEAR},
                                    {two_keys, add_s, 2, 3, ANIMATION_LINEAR}};
    AnimationChannel base_channels[2] = {{0, ANIMATION_TRANSLATION, 0}, {0, ANIMATION_ROTATION, 1}};
    AnimationChannel add_channels[3] = {
        {0, ANIMATION_TRANSLATION, 0}, {0, ANIMATION_ROTATION, 1}, {1, ANIMATION_SCALE, 2}};
    Animation anims[2] = {{.duration = 1.0f, .samplers = &samplers[0], .sampler_count = 2, .channels = base_channels,
                           .channel_count = 2},
                          {.duration = 2.0f, .samplers = &samplers[2], .sampler_count = 3, .channels = add_channels,
                           .channel_count = 3}};
    ModelNode nodes[2] = {rest_node(-1), rest_node(-1)};
    nodes[1].scale = vec3(1.5f, 1.5f, 1.5f);
    Model model = {.nodes = nodes, .node_count = 2, .animations = anims, .animation_count = 2};
    ModelPose pose;
    model_pose_init(&model, &pose);

    AnimationLayer layers[2] = {{.animation = 0, .weight = 1.0f},
                                {.animation = 1, .time = 1.0f, .weight = 1.0f, .mode = ANIMATION_LAYER_ADDITIVE}};
    model_pose_layers(&model, &pose, layers, 2);
    Vec3 p = node_position(&pose, 0);
    check_near("additive keeps the base's x", p.x, 2.0f);
    check_near("additive adds the change in y", p.y, 1.5f);
    /* Base * turn: +X turns about Y to -Z, which the base's X turn takes to +Y. */
    check_near("additive turn in the node's frame", MAT4_AT(pose.node_world[0], 1, 0), 1.0f);
    check_near("additive scale multiplies", MAT4_AT(pose.node_world[1], 0, 0), 1.5f * 3.0f);

    layers[1].weight = 0.5f;
    model_pose_layers(&model, &pose, layers, 2);
    check_near("half additive", node_position(&pose, 0).y, 0.75f);
    check_near("half additive scale", MAT4_AT(pose.node_world[1], 0, 0), 1.5f * 2.0f);
    /* Half the turn, 45 degrees: +X to (cos 45, 0, -sin 45), then to (cos 45, sin 45, 0). */
    check_near("half additive turn", MAT4_AT(pose.node_world[0], 1, 0), sinf(VM_PI / 4.0f));

    /* At its reference time, an additive layer changes nothing. */
    layers[1].weight = 1.0f;
    layers[1].time = 0.0f;
    model_pose_layers(&model, &pose, layers, 2);
    check_near("additive at reference time", node_position(&pose, 0).y, 0.0f);
    check_near("no turn at reference time", MAT4_AT(pose.node_world[0], 2, 1), 1.0f); /* base: +Y to +Z */
    model_pose_free(&pose);
}

static void test_sync_advance(void) {
    Animation anims[2] = {{.duration = 1.0f}, {.duration = 3.0f}};
    Model model = {.animations = anims, .animation_count = 2};
    float phase = 0.0f, ta, tb;
    /* Halfway between the two, a cycle takes 2 s. */
    animation_sync_advance(&model, 0, 1, 0.5f, 0.5f, &phase, &ta, &tb);
    check_near("phase after a quarter cycle", phase, 0.25f);
    check_near("time in a", ta, 0.25f);
    check_near("time in b", tb, 0.75f);
    animation_sync_advance(&model, 0, 1, 0.5f, 2.0f, &phase, &ta, &tb);
    check_near("phase wraps", phase, 0.25f);
    animation_sync_advance(&model, 0, 1, 0.0f, 0.5f, &phase, &ta, &tb);
    check_near("all a: a's cycle", phase, 0.75f);
}

static void test_mix_weights(void) {
    /* 20% of 1, 30% of 2, 50% of 4, applied as three layers, make 2.8. */
    float times[1] = {0.0f};
    float v[3][3] = {{1, 0, 0}, {2, 0, 0}, {4, 0, 0}};
    AnimationSampler samplers[3] = {
        {times, v[0], 1, 3, ANIMATION_LINEAR}, {times, v[1], 1, 3, ANIMATION_LINEAR}, {times, v[2], 1, 3, ANIMATION_LINEAR}};
    AnimationChannel channels[3] = {{0, ANIMATION_TRANSLATION, 0}, {0, ANIMATION_TRANSLATION, 1}, {0, ANIMATION_TRANSLATION, 2}};
    Animation anims[3];
    for (int i = 0; i < 3; ++i) {
        anims[i] = (Animation){.duration = 1.0f, .samplers = samplers, .sampler_count = 3, .channels = &channels[i],
                               .channel_count = 1};
    }
    ModelNode node = rest_node(-1);
    Model model = {.nodes = &node, .node_count = 1, .animations = anims, .animation_count = 3};
    ModelPose pose;
    model_pose_init(&model, &pose);
    float shares[3] = {0.2f, 0.3f, 0.5f}, weights[3];
    animation_mix_weights(shares, 3, weights);
    check(weights[0] == 1.0f, "first layer with nothing below replaces", weights[0], 1.0f);
    AnimationLayer layers[3];
    for (int i = 0; i < 3; ++i) layers[i] = (AnimationLayer){.animation = i, .weight = weights[i]};
    model_pose_layers(&model, &pose, layers, 3);
    check_near("mixed by shares", node_position(&pose, 0).x, 2.8f);
    /* Shares short of 1 leave the rest to the pose below (rest: x = 0). */
    float part[2] = {0.25f, 0.25f};
    animation_mix_weights(part, 2, weights);
    layers[0].weight = weights[0];
    layers[1] = (AnimationLayer){.animation = 1, .weight = weights[1]};
    model_pose_layers(&model, &pose, layers, 2);
    check_near("shares over the pose below", node_position(&pose, 0).x, 0.25f * 1.0f + 0.25f * 2.0f);
    model_pose_free(&pose);
}

static void test_gait(void) {
    /* A hip at y = 1 bobbing up and down, and a foot below it. Animation 0
     * walks in place: the foot slides back 1 unit in 0.5 s on the ground
     * (2 units/s), then lifts and swings forward. Animation 1 moves the hip
     * forward 3 units a second (root motion). */
    float bob_times[3] = {0.0f, 0.5f, 1.0f}, bob[9] = {0, 1, 0, 0, 1.1f, 0, 0, 1, 0};
    float foot_times[4] = {0.0f, 0.5f, 0.75f, 1.0f};
    float foot[12] = {0, -1, 0.5f, 0, -1, -0.5f, 0, -0.6f, 0, 0, -1, 0.5f};
    float travel_times[2] = {0.0f, 1.0f}, travel[6] = {0, 1, 0, 0, 1, 3}, sway[6] = {0, 1, 0, 0.05f, 1, 0};
    /* And an arm, swinging back and forth even lower than the foot. */
    float arm[9] = {0, -1.05f, 1, 0, -1.05f, -1, 0, -1.05f, 1};
    AnimationSampler samplers[5] = {{bob_times, bob, 3, 3, ANIMATION_LINEAR},
                                    {foot_times, foot, 4, 3, ANIMATION_LINEAR},
                                    {travel_times, travel, 2, 3, ANIMATION_LINEAR},
                                    {travel_times, sway, 2, 3, ANIMATION_LINEAR},
                                    {bob_times, arm, 3, 3, ANIMATION_LINEAR}};
    AnimationChannel walk_channels[3] = {
        {0, ANIMATION_TRANSLATION, 0}, {1, ANIMATION_TRANSLATION, 1}, {2, ANIMATION_TRANSLATION, 4}};
    AnimationChannel root_channels[2] = {{0, ANIMATION_TRANSLATION, 2}, {1, ANIMATION_TRANSLATION, 1}};
    AnimationChannel sway_channels[2] = {{0, ANIMATION_TRANSLATION, 3}, {1, ANIMATION_TRANSLATION, 1}};
    Animation anims[3] = {{.duration = 1.0f, .samplers = samplers, .sampler_count = 5, .channels = walk_channels,
                           .channel_count = 3},
                          {.duration = 1.0f, .samplers = samplers, .sampler_count = 5, .channels = root_channels,
                           .channel_count = 2},
                          {.duration = 1.0f, .samplers = samplers, .sampler_count = 5, .channels = sway_channels,
                           .channel_count = 2}};
    ModelNode nodes[3] = {rest_node(-1), rest_node(0), rest_node(0)};
    nodes[0].translation = vec3(0.0f, 1.0f, 0.0f);
    nodes[2].translation = vec3(0.0f, -1.05f, 1.0f);
    /* Named like a foot, the foot is the only joint the walk is measured by. */
    snprintf(nodes[1].name, sizeof(nodes[1].name), "LeftFoot");
    Model model = {.nodes = nodes, .node_count = 3, .animations = anims, .animation_count = 3};
    Gait walk = animation_measure_gait(&model, 0);
    check_near("in-place walk speed, from the planted foot", walk.speed, 2.0f);
    check(walk.root_node == -1, "a bobbing hip isn't root motion", (float)walk.root_node, -1.0f);
    Gait moving = animation_measure_gait(&model, 1);
    check_near("root motion speed", moving.speed, 3.0f);
    check(moving.root_node == 0, "root motion node", (float)moving.root_node, 0.0f);
    /* Without names: any joint that moves can be a foot, but not one that
     * stays put on the ground (a root bone, say). */
    ModelNode plain[3] = {nodes[0], rest_node(0), rest_node(-1)};
    plain[2].translation = vec3(0.0f, -0.01f, 0.0f);
    Animation plain_walk = anims[0];
    plain_walk.channel_count = 2; /* hip and foot */
    Model plain_model = {.nodes = plain, .node_count = 3, .animations = &plain_walk, .animation_count = 1};
    check_near("a still root bone isn't a foot", animation_measure_gait(&plain_model, 0).speed, 2.0f);
    Gait swaying = animation_measure_gait(&model, 2);
    check(swaying.root_node == -1, "a small sway isn't root motion", (float)swaying.root_node, -1.0f);

    /* Pinning the root holds it in place horizontally, not vertically. */
    ModelPose pose;
    model_pose_init(&model, &pose);
    pose.pin_node = 0;
    pose.pin_x = 0.0f;
    pose.pin_z = 0.0f;
    model_pose_update(&model, &pose, 1, 0.5f);
    check_near("pinned root stays", node_position(&pose, 0).z, 0.0f);
    check_near("pinned root keeps its height", node_position(&pose, 0).y, 1.0f);
    check_near("children follow the pinned root", node_position(&pose, 1).z, -0.5f);
    model_pose_free(&pose);
}

static void test_character(void) {
    /* Gaits: walk 1 unit/s with a 1 s cycle, run 4 units/s with a 0.5 s cycle. */
    Animation anims[3] = {{.name = "Idle", .duration = 2.0f}, {.name = "Walk", .duration = 1.0f},
                          {.name = "Run", .duration = 0.5f}};
    ModelNode node = rest_node(-1);
    Model model = {.nodes = &node, .node_count = 1, .animations = anims, .animation_count = 3};
    CharacterGaits found;
    check(character_find_gaits(&model, &found), "finds walk and run", 0.0f, 1.0f);
    check(found.idle == 0 && found.walk == 1 && found.run == 2, "gaits by name", (float)found.idle, 0.0f);
    CharacterGaits g = {.idle = 0, .walk = 1, .run = 2, .walk_speed = 1.0f, .run_speed = 4.0f, .root_node = -1};
    for (uint32_t k = 0; k < CHARACTER_ACTION_COUNT; ++k) g.actions[k] = -1;
    CharacterBounds box = {.lo = vec3(-10.0f, 0.0f, -10.0f), .hi = vec3(10.0f, 0.0f, 10.0f)};
    int32_t animations[CHARACTER_MAX_SHARES];
    float times[CHARACTER_MAX_SHARES], shares[CHARACTER_MAX_SHARES];

    /* Standing still: all idle. */
    Character c = {.heading = VM_PI};
    character_shares(&c, &g, &model, animations, times, shares);
    check_near("still: idle", shares[0], 1.0f);
    check_near("still: no walk", shares[1] + shares[2], 0.0f);

    /* Pushing forward with the camera looking down -Z, already facing -Z:
     * speeds up by 1.5 x 4 units/s per second towards the walk speed. */
    character_update(&c, &g, &model, (Vec2){0.0f, 1.0f}, 1.0f, 0.0f, 0.1f, &box);
    check_near("accelerates", c.speed, 0.6f);
    check_near("moves along its heading", c.position.z, -0.06f);
    check_near("keeps facing -Z", c.heading, VM_PI);
    character_shares(&c, &g, &model, animations, times, shares);
    check_near("slow: idle and walk", shares[0], 0.4f);
    check_near("slow: walk", shares[1], 0.6f);
    /* Below the walk speed the cycle plays at speed / walk speed (0.6). */
    check_near("slow walk cycle", c.phase, 0.06f);
    character_update(&c, &g, &model, (Vec2){0.0f, 1.0f}, 1.0f, 0.0f, 0.1f, &box);
    check_near("reaches the speed asked for", c.speed, 1.0f);
    /* Much slower, the cycle doesn't slow below half rate. */
    c = (Character){.speed = 0.2f};
    character_update(&c, &g, &model, (Vec2){0.0f, 0.2f}, 1.0f, VM_PI, 0.1f, &box);
    check_near("slowest walk cycle", c.phase, 0.05f);

    /* Halfway between walk and run speeds: half and half, in step; the
     * blended cycle is 0.75 s long and plays at normal rate. */
    c = (Character){.speed = 2.5f};
    character_update(&c, &g, &model, (Vec2){0.0f, 1.0f}, 2.5f, VM_PI, 0.075f, &box);
    character_shares(&c, &g, &model, animations, times, shares);
    check_near("between: walk", shares[1], 0.5f);
    check_near("between: run", shares[2], 0.5f);
    check_near("between: cycle", c.phase, 0.1f);
    check_near("in step: walk time", times[1], 0.1f);
    check_near("in step: run time", times[2], 0.05f);

    /* Twice the run speed: all run, played twice as fast. */
    c = (Character){.speed = 8.0f};
    character_update(&c, &g, &model, (Vec2){0.0f, 1.0f}, 8.0f, VM_PI, 0.05f, &box);
    character_shares(&c, &g, &model, animations, times, shares);
    check_near("fast: run", shares[2], 1.0f);
    check_near("fast: run plays faster", c.phase, 0.2f);

    /* Turning is rate-limited: pushed to the right (+X) while facing +Z, it
     * turns a fifth of a full turn in 0.1 s, not all the way. */
    c = (Character){0};
    character_update(&c, &g, &model, (Vec2){1.0f, 0.0f}, 1.0f, 0.0f, 0.1f, &box);
    check_near("turns at a limited rate", c.heading, 0.2f * VM_PI);
    for (int i = 0; i < 10; ++i) character_update(&c, &g, &model, (Vec2){1.0f, 0.0f}, 1.0f, 0.0f, 0.1f, &box);
    check_near("ends up facing the push", c.heading, 0.5f * VM_PI);
    /* The shorter way round: from just left of -Z to just right of it. */
    c = (Character){.heading = 0.9f * VM_PI};
    character_update(&c, &g, &model, (Vec2){-sinf(0.1f * VM_PI), cosf(0.1f * VM_PI)}, 1.0f, 0.0f, 0.1f, &box);
    check_near("turns the short way", c.heading, 1.1f * VM_PI);
    c = (Character){.heading = -0.9f * VM_PI};
    character_update(&c, &g, &model, (Vec2){sinf(0.1f * VM_PI), cosf(0.1f * VM_PI)}, 1.0f, 0.0f, 0.1f, &box);
    check_near("turns the short way back", c.heading, -1.1f * VM_PI);

    /* Letting go: slows down at 3 x 4 units/s per second, and stops. */
    c = (Character){.speed = 2.0f};
    character_update(&c, &g, &model, (Vec2){0.0f, 0.0f}, 1.0f, 0.0f, 0.1f, &box);
    check_near("decelerates", c.speed, 0.8f);
    character_update(&c, &g, &model, (Vec2){0.0f, 0.0f}, 1.0f, 0.0f, 0.1f, &box);
    check_near("stops", c.speed, 0.0f);

    /* It can't walk off the floor. */
    c = (Character){.position = vec3(9.95f, 0.0f, 0.0f), .heading = 0.5f * VM_PI, .speed = 4.0f};
    character_update(&c, &g, &model, (Vec2){1.0f, 0.0f}, 4.0f, 0.0f, 0.1f, &box);
    check_near("kept on the floor", c.position.x, 10.0f);
    check_near("slows to what it covered", c.speed, 0.5f);
    character_update(&c, &g, &model, (Vec2){1.0f, 0.0f}, 4.0f, 0.0f, 0.1f, &box);
    check_near("stopped by the edge", c.speed, 0.0f);
    /* Along the edge, it keeps the part of its speed that gets it anywhere. */
    c = (Character){.position = vec3(10.0f, 0.0f, 0.0f), .heading = 0.25f * VM_PI, .speed = 2.0f};
    character_update(&c, &g, &model, (Vec2){0.0f, 0.0f}, 2.0f, 0.0f, 0.1f, &box);
    check_near("slides along the edge", c.speed, 0.8f * sqrtf(0.5f) * sqrtf(0.5f));

    /* Drawn at its position, facing its heading. */
    c = (Character){.position = vec3(1.0f, 0.0f, 2.0f), .heading = 0.5f * VM_PI};
    Mat4 m = character_transform(&c);
    Vec4 nose = mat4_mul_vec4(m, (Vec4){0.0f, 0.0f, 1.0f, 1.0f});
    check_near("model +Z turned to the heading (x)", nose.x, 2.0f);
    check_near("model +Z turned to the heading (z)", nose.z, 2.0f);
}

/* Foot IK (animation.c): a leg hip-knee-foot with toes, on a body with a tail. */
static Vec3 pose_point(const ModelPose* pose, int32_t node) {
    return node_position(pose, (uint32_t)node);
}

static void test_foot_ik(void) {
    /* World positions: body 0 (1.2 up), hip 1 (1 up), knee 2 (forward a
     * little: it bends that way), foot 3 on the ground, toe 4; a tail 5, 6
     * sticking out behind and down to the ground. Then (used further down)
     * an arm hanging down to the ground: shoulder 7, elbow 8, hand 9. */
    Vec3 world[10] = {vec3(0, 1.2f, 0), vec3(0, 1, 0),        vec3(0, 0.5f, 0.1f),   vec3(0, 0, 0),
                      vec3(0, 0, 0.1f), vec3(0, 0.8f, -0.5f), vec3(0, 0.02f, -1.4f), vec3(0.5f, 1, 0),
                      vec3(0.5f, 0.5f, 0), vec3(0.5f, 0.03f, 0)};
    int32_t parents[10] = {-1, 0, 1, 2, 3, 0, 5, 0, 7, 8};
    ModelNode nodes[10];
    for (int i = 0; i < 10; ++i) {
        nodes[i] = rest_node(parents[i]);
        Vec3 local = parents[i] >= 0 ? vec3_sub(world[i], world[parents[i]]) : world[i];
        nodes[i].rest_local = mat4_translate(local);
    }
    uint32_t joint_nodes[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    Mat4 inverse_bind[10];
    Vec3 no_min[10], no_max[10];
    for (int i = 0; i < 10; ++i) {
        inverse_bind[i] = mat4_translate(vec3_neg(world[i]));
        no_min[i] = vec3(1, 1, 1); /* empty boxes: the joints move no vertex */
        no_max[i] = vec3(-1, -1, -1);
    }
    Skin skin = {.first_joint = 0, .joint_count = 7};
    Model model = {.nodes = nodes, .node_count = 7, .joint_nodes = joint_nodes, .joint_count = 7,
                   .inverse_bind_matrices = inverse_bind, .joint_bounds_min = no_min, .joint_bounds_max = no_max,
                   .skins = &skin, .skin_count = 1};
    ModelPose pose;
    model_pose_init(&model, &pose);
    pose.pin_node = -1;
    model_pose_layers(&model, &pose, NULL, 0);

    LegChain legs[4];
    uint32_t count = model_find_legs(&model, -1, 0.0f, false, legs, 4);
    check(count == 1, "one leg (not the toes, not the tail)", (float)count, 1.0f);
    check(legs[0].hip == 1 && legs[0].knee == 2 && legs[0].foot == 3, "hip, knee and foot", (float)legs[0].foot,
          3.0f);

    float upper = vec3_length(vec3_sub(world[2], world[1])), lower = vec3_length(vec3_sub(world[3], world[2]));
    Vec3 targets[3] = {vec3(0, 0.3f, 0.05f), vec3(0.2f, 0.1f, 0), vec3(0, 0.25f, -0.2f)};
    for (int k = 0; k < 3; ++k) {
        model_pose_layers(&model, &pose, NULL, 0);
        model_pose_two_bone_ik(&model, &pose, &legs[0], targets[k]);
        Vec3 hip = pose_point(&pose, 1), knee = pose_point(&pose, 2), foot = pose_point(&pose, 3);
        check(vec3_length(vec3_sub(foot, targets[k])) < 1e-4f, "foot reaches the target",
              vec3_length(vec3_sub(foot, targets[k])), 0.0f);
        check(vec3_length(vec3_sub(hip, world[1])) < 1e-5f, "hip stays", hip.y, 1.0f);
        check_near("upper bone keeps its length", vec3_length(vec3_sub(knee, hip)), upper);
        check_near("lower bone keeps its length", vec3_length(vec3_sub(foot, knee)), lower);
        check_near("toes follow the foot", vec3_length(vec3_sub(pose_point(&pose, 4), foot)), 0.1f);
    }
    /* Raising the foot straight up bends the knee further forward. */
    model_pose_layers(&model, &pose, NULL, 0);
    model_pose_two_bone_ik(&model, &pose, &legs[0], vec3(0, 0.3f, 0));
    check(pose_point(&pose, 2).z > 0.1f, "knee bends the way it pointed", pose_point(&pose, 2).z, 0.1f);
    check_near("knee stays in the leg's plane", pose_point(&pose, 2).x, 0.0f);
    /* Out of reach: the leg points at the target, almost straight. */
    model_pose_layers(&model, &pose, NULL, 0);
    model_pose_two_bone_ik(&model, &pose, &legs[0], vec3(0, -2, 0));
    Vec3 foot = pose_point(&pose, 3);
    check(fabsf(foot.x) < 1e-3f && fabsf(foot.z) < 1e-2f, "points at a target out of reach", foot.z, 0.0f);
    check(foot.y < 1.0f - 0.99f * (upper + lower), "stretches towards it", foot.y, 1.0f - (upper + lower));
    /* Not quite straight, so the knee still knows which way it bends. */
    check(pose_point(&pose, 2).z > 1e-3f, "keeps a slight bend", pose_point(&pose, 2).z, 0.0f);
    /* The joint matrices follow (model_pose_refresh). */
    model_pose_refresh(&model, &pose);
    Vec4 skinned = mat4_mul_vec4(pose.joint_matrices[3], vec4_from_vec3(world[3], 1.0f));
    check_near("joint matrix moves the foot's vertices", skinned.y, foot.y);
    model_pose_free(&pose);

    /* From a walk: the foot starts lifted (it isn't near the ground at
     * first), comes down, slides back 0.5 in 0.5 s (1 unit/s), and lifts
     * again. The arm's hand, as low at rest, swings back at the same speed
     * but held up, and only dips while swinging forward: shaped like a leg,
     * but it doesn't carry the walk. */
    model.node_count = 10;
    model.joint_count = 10;
    skin.joint_count = 10;
    Vec3 f = vec3_sub(world[3], world[2]), h = vec3_sub(world[9], world[8]);
    float times[4] = {0.0f, 0.25f, 0.75f, 1.0f};
    float foot_keys[12] = {f.x, f.y + 0.3f, f.z, f.x, f.y, f.z + 0.25f, f.x, f.y, f.z - 0.25f, f.x, f.y + 0.3f, f.z};
    float hand_keys[12] = {h.x, h.y, h.z, h.x, h.y + 0.2f, h.z + 0.25f, h.x, h.y + 0.2f, h.z - 0.25f, h.x, h.y, h.z};
    AnimationSampler samplers[2] = {{times, foot_keys, 4, 3, ANIMATION_LINEAR},
                                    {times, hand_keys, 4, 3, ANIMATION_LINEAR}};
    AnimationChannel channels[2] = {{.node = 3, .path = ANIMATION_TRANSLATION, .sampler = 0},
                                    {.node = 9, .path = ANIMATION_TRANSLATION, .sampler = 1}};
    Animation walk = {.name = "Walk", .duration = 1.0f, .samplers = samplers, .sampler_count = 2,
                      .channels = channels, .channel_count = 2};
    model.animations = &walk;
    model.animation_count = 1;
    count = model_find_legs(&model, -1, 0.0f, false, legs, 4);
    check(count == 2, "without the walk: the leg and the arm", (float)count, 2.0f);
    count = model_find_legs(&model, 0, 1.0f, false, legs, 4);
    check(count == 1 && legs[0].foot == 3, "the walk tells the foot from the hand", (float)count, 1.0f);
    /* With root motion a planted foot stays put: one sliding back isn't. */
    count = model_find_legs(&model, 0, 1.0f, true, legs, 4);
    check(count == 0, "root motion: planted means still", (float)count, 0.0f);
}

/* Collision (collision.c): a level made of boxes, built from quads. */
static Vec3 s_level_positions[1024];
static uint32_t s_level_indices[2048];
static uint32_t s_level_vertices, s_level_index_count;

/* A quad a, b, c, d (counter-clockwise from the front): two triangles. */
static void level_quad(Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
    uint32_t base = s_level_vertices;
    s_level_positions[s_level_vertices++] = a;
    s_level_positions[s_level_vertices++] = b;
    s_level_positions[s_level_vertices++] = c;
    s_level_positions[s_level_vertices++] = d;
    uint32_t quad[6] = {0, 1, 2, 0, 2, 3};
    for (int i = 0; i < 6; ++i) s_level_indices[s_level_index_count++] = base + quad[i];
}

/* A floor at y = 0 from -10 to 10, a wall across x = 3 (2 high), a step 0.2
 * high and a step 0.8 high in front of z = -3, and a ledge: the floor stops at
 * z = 10, with a lower floor (y = -2) beyond it. A ramp too steep to walk up
 * (60 degrees) rises from x = -3 towards -X. The floor is made of many quads,
 * like a real level's, so the grid has several columns to walk through. */
static void build_level(CollisionMesh* m) {
    s_level_vertices = s_level_index_count = 0;
    for (int i = 0; i < 10; ++i) {
        for (int j = 0; j < 10; ++j) {
            float x = -10.0f + 2.0f * (float)i, z = -10.0f + 2.0f * (float)j;
            level_quad(vec3(x, 0, z), vec3(x, 0, z + 2), vec3(x + 2, 0, z + 2), vec3(x + 2, 0, z));
        }
    }
    level_quad(vec3(-10, -2, 10), vec3(-10, -2, 20), vec3(10, -2, 20), vec3(10, -2, 10));
    /* The wall, facing -X, from z = -2 to 8. */
    level_quad(vec3(3, 0, -2), vec3(3, 0, 8), vec3(3, 2, 8), vec3(3, 2, -2));
    /* The low step: x from 0.5 to 1.5, z from -6 to -3, top at 0.2. */
    level_quad(vec3(0.5f, 0.2f, -6), vec3(0.5f, 0.2f, -3), vec3(1.5f, 0.2f, -3), vec3(1.5f, 0.2f, -6));
    level_quad(vec3(0.5f, 0, -3), vec3(1.5f, 0, -3), vec3(1.5f, 0.2f, -3), vec3(0.5f, 0.2f, -3));
    /* The high step: x from -1.5 to -0.5, top at 0.8. */
    level_quad(vec3(-1.5f, 0.8f, -6), vec3(-1.5f, 0.8f, -3), vec3(-0.5f, 0.8f, -3), vec3(-0.5f, 0.8f, -6));
    level_quad(vec3(-1.5f, 0, -3), vec3(-0.5f, 0, -3), vec3(-0.5f, 0.8f, -3), vec3(-1.5f, 0.8f, -3));
    /* The steep ramp: up 2 * tan(60) over 2 units, from x = -3 to -5, at z from 2 to 6. */
    float top = 2.0f * tanf(VM_PI / 3.0f);
    level_quad(vec3(-3, 0, 2), vec3(-3, 0, 6), vec3(-5, top, 6), vec3(-5, top, 2));
    /* A low ceiling (a table's underside) 1.2 high: x from 5 to 9, z from -9 to -5. */
    level_quad(vec3(5, 1.2f, -9), vec3(9, 1.2f, -9), vec3(9, 1.2f, -5), vec3(5, 1.2f, -5));
    check(collision_mesh_build(m, s_level_positions, s_level_indices, s_level_index_count), "level builds", 0, 1);
}

static void test_collision(void) {
    /* Closest point: inside, on an edge, at a corner. */
    Vec3 a = vec3(0, 0, 0), b = vec3(2, 0, 0), c = vec3(0, 0, 2);
    Vec3 q = collision_closest_point_on_triangle(vec3(0.5f, 3, 0.5f), a, b, c);
    check_near("closest inside: x", q.x, 0.5f);
    check_near("closest inside: y", q.y, 0.0f);
    q = collision_closest_point_on_triangle(vec3(2, 1, 2), a, b, c);
    check_near("closest on the long edge: x", q.x, 1.0f);
    check_near("closest on the long edge: z", q.z, 1.0f);
    q = collision_closest_point_on_triangle(vec3(-1, 0, -1), a, b, c);
    check(q.x == 0.0f && q.z == 0.0f, "closest at a corner", q.x, 0.0f);
    q = collision_closest_point_on_triangle(vec3(1, 0, -1), a, b, c);
    check_near("closest on a short edge: x", q.x, 1.0f);
    check_near("closest on a short edge: z", q.z, 0.0f);

    /* A ray: from above, from below (either side), past the edge, too short. */
    check_near("ray down", collision_ray_triangle(vec3(0.5f, 3, 0.5f), vec3(0, -1, 0), 10, a, b, c), 3.0f);
    check_near("ray up", collision_ray_triangle(vec3(0.5f, -1, 0.5f), vec3(0, 1, 0), 10, a, b, c), 1.0f);
    check(collision_ray_triangle(vec3(1.5f, 3, 1.5f), vec3(0, -1, 0), 10, a, b, c) < 0.0f, "ray misses", 0, 0);
    check(collision_ray_triangle(vec3(0.5f, 3, 0.5f), vec3(0, -1, 0), 2, a, b, c) < 0.0f, "ray too short", 0, 0);

    CollisionMesh m;
    build_level(&m);
    CollisionWorld w = {.level = &m};
    check(m.nx > 2 && m.nz > 2, "level in several columns", (float)(m.nx * m.nz), 9.0f);
    float t;
    Vec3 n;
    /* Raycasts through the grid: down onto the floor, sideways into the wall
     * (from far away, across many columns), and the normal faces the ray. */
    check(collision_raycast(&m, vec3(1, 5, 1), vec3(0, -1, 0), 10, &t, &n), "raycast hits the floor", 0, 1);
    check_near("floor distance", t, 5.0f);
    check_near("floor normal up", n.y, 1.0f);
    check(collision_raycast(&m, vec3(-9, 1, 0), vec3(1, 0, 0), 30, &t, &n), "raycast hits the wall", 0, 1);
    check_near("wall distance", t, 12.0f);
    check_near("wall normal faces the ray", n.x, -1.0f);
    check(collision_raycast(&m, vec3(9, 1, 0), vec3(-1, 0, 0), 30, &t, &n), "raycast hits the wall's back", 0, 1);
    check_near("back distance", t, 6.0f);
    check_near("back normal faces the ray", n.x, 1.0f);
    Vec3 diagonal = vec3_normalize(vec3(1, 0, 1));
    check(collision_raycast(&m, vec3(-7, 1, -7), diagonal, 30, &t, &n), "diagonal raycast", 0, 1);
    check_near("diagonal distance", t, 10.0f * sqrtf(2.0f));
    check(!collision_raycast(&m, vec3(-9, 1, -9), vec3(-1, 0, 0), 30, &t, &n), "raycast off the level", 0, 0);
    check(!collision_raycast(&m, vec3(1, 5, 1), vec3(0, -1, 0), 4, &t, &n), "raycast too short", 0, 0);

    CharacterShape shape = {.radius = 0.3f, .height = 1.8f, .step_height = 0.35f, .max_slope = cosf(VM_PI / 4.0f),
                            .gravity = 10.0f};
    float vy = 0.0f;
    bool ground = false;
    float dt = 0.05f;
    /* Standing on the floor, walking: stays on it. */
    Vec3 p = collision_move_character(&w, &shape, vec3(0, 0, 0), vec3(0.1f, 0, 0), 0.0f, &vy, dt, &ground, NULL);
    check(ground, "stands on the floor", 0, 1);
    check_near("walks", p.x, 0.1f);
    check_near("on the floor", p.y, 0.0f);
    /* Into the wall: stopped a radius short of it, however fast. */
    p = vec3(2, 0, 0);
    for (int i = 0; i < 10; ++i) p = collision_move_character(&w, &shape, p, vec3(0.5f, 0, 0), 0.0f, &vy, dt, &ground, NULL);
    check_near("stopped by the wall", p.x, 3.0f - shape.radius);
    /* Even in one big move (sub-steps keep it from tunnelling). */
    p = collision_move_character(&w, &shape, vec3(2, 0, 0), vec3(2.0f, 0, 0), 0.0f, &vy, dt, &ground, NULL);
    check_near("doesn't pass through the wall", p.x, 3.0f - shape.radius);
    /* Sliding along it: keeps the part of the move along the wall. */
    p = collision_move_character(&w, &shape, vec3(2.7f, 0, 0), vec3(0.1f, 0, 0.1f), 0.0f, &vy, dt, &ground, NULL);
    check_near("slides: x", p.x, 2.7f);
    check_near("slides: z", p.z, 0.1f);
    /* Onto the low step: climbs it. */
    p = vec3(1, 0, -2.5f);
    for (int i = 0; i < 10; ++i) p = collision_move_character(&w, &shape, p, vec3(0, 0, -0.1f), 0.0f, &vy, dt, &ground, NULL);
    check_near("climbs the low step", p.y, 0.2f);
    check_near("walks onto it", p.z, -3.5f);
    /* And down again, at once, without falling. */
    p = collision_move_character(&w, &shape, vec3(1, 0.2f, -3.05f), vec3(0, 0, 0.1f), 0.0f, &vy, dt, &ground, NULL);
    check_near("steps down", p.y, 0.0f);
    check(ground, "steps down without falling", 0, 1);
    /* The high step stops it. */
    p = vec3(-1, 0, -2.5f);
    for (int i = 0; i < 10; ++i) p = collision_move_character(&w, &shape, p, vec3(0, 0, -0.1f), 0.0f, &vy, dt, &ground, NULL);
    check_near("stopped by the high step", p.z, -3.0f + shape.radius);
    check_near("stays below the high step", p.y, 0.0f);
    /* Off the ledge: falls, faster and faster, and lands on the floor below. */
    p = vec3(0, 0, 9.9f);
    vy = 0.0f;
    p = collision_move_character(&w, &shape, p, vec3(0, 0, 0.3f), 0.0f, &vy, dt, &ground, NULL);
    check(!ground, "falls off the ledge", 0, 0);
    check_near("falling speed", vy, -shape.gravity * dt);
    check_near("falls", p.y, -shape.gravity * dt * dt);
    for (int i = 0; i < 40; ++i) p = collision_move_character(&w, &shape, p, vec3(0, 0, 0), 0.0f, &vy, dt, &ground, NULL);
    check(ground, "lands", 0, 1);
    check_near("on the floor below", p.y, -2.0f);
    check_near("landing stops the fall", vy, 0.0f);
    /* Up the steep ramp: it can't, it slides back and stays on the floor. */
    p = vec3(-2.5f, 0, 4);
    vy = 0.0f;
    for (int i = 0; i < 40; ++i) p = collision_move_character(&w, &shape, p, vec3(-0.1f, 0, 0), 0.0f, &vy, dt, &ground, NULL);
    check(p.x > -3.0f - 0.25f, "can't walk up the steep ramp", p.x, -3.0f);
    check_near("stands at the ramp's foot", p.y, 0.0f);
    check(ground, "on the floor at the ramp's foot", 0, 1);
    /* Dropped onto the ramp: slides down it to the floor. */
    p = vec3(-4, 1.8f, 4);
    vy = 0.0f;
    for (int i = 0; i < 60; ++i) p = collision_move_character(&w, &shape, p, vec3(0, 0, 0), 0.0f, &vy, dt, &ground, NULL);
    check(ground, "slides down to the floor", 0, 1);
    check_near("ends on the floor", p.y, 0.0f);
    check(p.x > -3.0f, "at the ramp's foot", p.x, -3.0f);
    /* The low ceiling stops it: its head would go through. */
    p = vec3(4, 0, -7);
    for (int i = 0; i < 20; ++i) p = collision_move_character(&w, &shape, p, vec3(0.1f, 0, 0), 0.0f, &vy, dt, &ground, NULL);
    check(p.x < 5.0f, "stopped by a low ceiling", p.x, 5.0f);
    /* One the character fits under doesn't. */
    CharacterShape small = shape;
    small.height = 1.1f;
    p = vec3(4, 0, -7);
    for (int i = 0; i < 20; ++i) p = collision_move_character(&w, &small, p, vec3(0.1f, 0, 0), 0.0f, &vy, dt, &ground, NULL);
    check_near("walks under a high enough ceiling", p.x, 6.0f);
    /* A long body (a fox): its nose meets the wall first, facing it; its
     * tail, backing into it; side-on, its flank, a radius away. */
    CharacterShape fox = {.radius = 0.15f, .height = 0.8f, .step_height = 0.2f, .front = 0.9f, .back = 0.6f,
                          .max_slope = cosf(VM_PI / 4.0f), .gravity = 10.0f};
    vy = 0.0f;
    p = vec3(1, 0, 0);
    for (int i = 0; i < 10; ++i) p = collision_move_character(&w, &fox, p, vec3(0.3f, 0, 0), VM_PI / 2, &vy, dt, &ground, NULL);
    check_near("long body: nose at the wall", p.x, 3.0f - fox.front);
    p = vec3(1, 0, 0);
    for (int i = 0; i < 10; ++i) p = collision_move_character(&w, &fox, p, vec3(0.3f, 0, 0), -VM_PI / 2, &vy, dt, &ground, NULL);
    check_near("long body: tail at the wall", p.x, 3.0f - fox.back);
    p = vec3(1, 0, 0);
    for (int i = 0; i < 10; ++i) p = collision_move_character(&w, &fox, p, vec3(0.3f, 0, 0), 0.0f, &vy, dt, &ground, NULL);
    check_near("long body: side-on, a radius from the wall", p.x, 3.0f - fox.radius);
    /* Turning to face the wall where it stands: the nose pushes it back. */
    p = collision_move_character(&w, &fox, p, vec3(0, 0, 0), VM_PI / 2, &vy, dt, &ground, NULL);
    check_near("long body: turning pushes it back", p.x, 3.0f - fox.front);
    check(ground && fabsf(p.y) < 1e-5f, "long body: still on the floor", p.y, 0);
    collision_mesh_free(&m);

    /* The grid walk: a floor, a long wall along a diagonal and two small
     * posts. The ray starts in a column the wall reaches, but meets the
     * nearer post in the next column first; another crosses the whole
     * grid to a post in the far corner. */
    s_level_vertices = s_level_index_count = 0;
    for (int i = 0; i < 10; ++i) {
        for (int j = 0; j < 10; ++j) {
            float x = -10.0f + 2.0f * (float)i, z = -10.0f + 2.0f * (float)j;
            level_quad(vec3(x, 0, z), vec3(x, 0, z + 2), vec3(x + 2, 0, z + 2), vec3(x + 2, 0, z));
        }
    }
    level_quad(vec3(0, 0, 10), vec3(10, 0, 0), vec3(10, 2, 0), vec3(0, 2, 10));
    level_quad(vec3(1.9f, 0, 2.1f), vec3(2.1f, 0, 1.9f), vec3(2.1f, 1, 1.9f), vec3(1.9f, 1, 2.1f));
    level_quad(vec3(-8.1f, 0, 7.4f), vec3(-7.9f, 0, 7.6f), vec3(-7.9f, 1, 7.6f), vec3(-8.1f, 1, 7.4f));
    check(collision_mesh_build(&m, s_level_positions, s_level_indices, s_level_index_count), "grid builds", 0, 1);
    /* (The start and the near post must be in different columns.) */
    check((uint32_t)((0.5f - m.bounds_min.x) / m.cell) != (uint32_t)((2.0f - m.bounds_min.x) / m.cell),
          "post in the next column", m.cell, 0.0f);
    check(collision_raycast(&m, vec3(0.5f, 0.5f, 0.5f), diagonal, 30, &t, &n), "ray to the near post", 0, 1);
    check_near("the near post first", t, 1.5f * sqrtf(2.0f));
    Vec3 from = vec3(8.5f, 0.5f, -8.5f), to = vec3(-8.0f, 0.5f, 7.5f);
    float length = vec3_length(vec3_sub(to, from));
    check(collision_raycast(&m, from, vec3_normalize(vec3_sub(to, from)), 30, &t, &n), "ray across the grid", 0, 1);
    check(fabsf(t - length) < 0.2f, "to the far post", t, length);
    collision_mesh_free(&m);

    /* A character in a level, through character_update: walking into the
     * wall slows its legs down to nothing. */
    Animation anims[3] = {{.name = "Idle", .duration = 2.0f}, {.name = "Walk", .duration = 1.0f},
                          {.name = "Run", .duration = 0.5f}};
    ModelNode node = rest_node(-1);
    Model model = {.nodes = &node, .node_count = 1, .animations = anims, .animation_count = 3};
    CharacterGaits g = {.idle = 0, .walk = 1, .run = 2, .walk_speed = 1.0f, .run_speed = 4.0f, .root_node = -1};
    for (uint32_t k = 0; k < CHARACTER_ACTION_COUNT; ++k) g.actions[k] = -1;
    build_level(&m);
    CharacterBounds level = {.world = &w, .shape = shape};
    Character ch = {.position = vec3(2.5f, 0, 0), .heading = 0.5f * VM_PI, .speed = 1.0f};
    for (int i = 0; i < 20; ++i) character_update(&ch, &g, &model, (Vec2){1, 0}, 1.0f, 0.0f, 0.05f, &level);
    check_near("character stopped by the wall", ch.position.x, 3.0f - shape.radius);
    check_near("character's legs stop", ch.speed, 0.0f);
    check(ch.on_ground, "character on the ground", 0, 1);
    collision_mesh_free(&m);

    /* Scaled: the model is drawn at the scale. */
    ch = (Character){.scale = 2.0f};
    Vec4 top_of_head = mat4_mul_vec4(character_transform(&ch), (Vec4){0.0f, 1.0f, 0.0f, 1.0f});
    check_near("scaled model", top_of_head.y, 2.0f);
}

/* Jumps, moving platforms and actions (character.c, collision.c). */
static void test_jumping(void) {
    Animation anims[6] = {{.name = "Idle", .duration = 2.0f}, {.name = "Walk", .duration = 1.0f},
                          {.name = "Run", .duration = 0.5f},  {.name = "Jump", .duration = 0.5f},
                          {.name = "Fall", .duration = 1.0f}, {.name = "Land", .duration = 0.4f}};
    ModelNode node = rest_node(-1);
    Model model = {.nodes = &node, .node_count = 1, .animations = anims, .animation_count = 3};
    CharacterGaits g = {.idle = 0, .walk = 1, .run = 2, .walk_speed = 1.0f, .run_speed = 4.0f, .root_node = -1};
    for (uint32_t k = 0; k < CHARACTER_ACTION_COUNT; ++k) g.actions[k] = -1;
    CharacterShape body = {.radius = 0.3f, .height = 1.8f, .step_height = 0.35f, .max_slope = cosf(VM_PI / 4.0f),
                           .gravity = 10.0f};
    CharacterBounds box = {.shape = body, .lo = vec3(-10, 0, -10), .hi = vec3(10, 0, 10), .jump_height = 0.45f};
    const Vec2 still = {0.0f, 0.0f};
    float dt = 0.01f;

    /* A jump in the box: up at sqrt(2 g h) = 3 units/s, as high as asked
     * (give or take the steps), and back down onto the floor. */
    Character c = {.ground_body = -1};
    character_jump(&c);
    character_update(&c, &g, &model, still, 1.0f, 0.0f, dt, &box);
    check(!c.on_ground, "jumps", 0, 0);
    check_near("takes off at sqrt(2 g h)", c.vertical_speed, 3.0f - 10.0f * dt);
    float peak = 0.0f;
    int frames = 0;
    for (; frames < 200 && !c.on_ground; ++frames) {
        character_update(&c, &g, &model, still, 1.0f, 0.0f, dt, &box);
        peak = fmaxf(peak, c.position.y);
    }
    check(fabsf(peak - 0.45f) < 0.02f, "jumps as high as asked", peak, 0.45f);
    check(c.on_ground && c.position.y == 0.0f, "lands on the floor", c.position.y, 0.0f);
    check(abs(frames - 60) <= 2, "in the air 2 v / g", (float)frames, 60.0f);
    /* No jump without a press, nor with a press that has waited too long. */
    character_update(&c, &g, &model, still, 1.0f, 0.0f, dt, &box);
    check(c.on_ground, "stays down", 0, 1);
    /* The jump buffer: pressed just before landing, it jumps on landing... */
    c = (Character){.ground_body = -1, .position = vec3(0, 0.05f, 0), .vertical_speed = -2.0f};
    character_jump(&c);
    for (int i = 0; i < 4; ++i) character_update(&c, &g, &model, still, 1.0f, 0.0f, dt, &box);
    check(c.vertical_speed > 0.0f, "a press just before landing jumps", c.vertical_speed, 1.0f);
    /* ...but not pressed long before. */
    c = (Character){.ground_body = -1, .position = vec3(0, 1.0f, 0), .vertical_speed = -2.0f};
    character_jump(&c);
    bool jumped = false;
    for (int i = 0; i < 100; ++i) {
        character_update(&c, &g, &model, still, 1.0f, 0.0f, dt, &box);
        jumped = jumped || (c.on_ground == false && c.vertical_speed > 0.0f);
    }
    check(!jumped && c.on_ground, "a press long before landing doesn't", c.vertical_speed, 0.0f);
    /* Keeps its momentum in the air, steering only a little: letting go
     * slows it much less than on the ground. */
    c = (Character){.ground_body = -1, .speed = 4.0f, .heading = 0.0f};
    character_jump(&c);
    character_update(&c, &g, &model, (Vec2){0.0f, -1.0f}, 4.0f, 0.0f, dt, &box);
    for (int i = 0; i < 10; ++i) character_update(&c, &g, &model, still, 4.0f, 0.0f, dt, &box);
    check(c.speed > 3.0f, "keeps its speed in the air", c.speed, 3.5f);
    /* The cycles hold their stride in the air. */
    float phase = c.phase;
    character_update(&c, &g, &model, still, 4.0f, 0.0f, dt, &box);
    check_near("legs hold their stride", c.phase, phase);

    /* In a level: coyote time, and a ceiling. */
    CollisionMesh m;
    build_level(&m);
    CollisionWorld w = {.level = &m};
    CharacterBounds level = {.world = &w, .shape = body, .jump_height = 0.45f};
    /* Running off the ledge at z = 10: just off it, a jump still goes. */
    c = (Character){.ground_body = -1, .position = vec3(0, 0, 9.95f), .speed = 2.0f, .on_ground = true};
    character_update(&c, &g, &model, (Vec2){0, 1}, 2.0f, VM_PI, 0.05f, &level);
    check(!c.on_ground, "runs off the ledge", 0, 0);
    character_jump(&c);
    character_update(&c, &g, &model, (Vec2){0, 1}, 2.0f, VM_PI, 0.05f, &level);
    check(c.vertical_speed > 0.0f, "coyote time: jumps just off the ledge", c.vertical_speed, 1.0f);
    /* Too late: falling for 0.3 s already. */
    c = (Character){.ground_body = -1, .position = vec3(0, 0, 9.95f), .speed = 2.0f, .on_ground = true};
    for (int i = 0; i < 6; ++i) character_update(&c, &g, &model, (Vec2){0, 1}, 2.0f, VM_PI, 0.05f, &level);
    character_jump(&c);
    character_update(&c, &g, &model, (Vec2){0, 1}, 2.0f, VM_PI, 0.05f, &level);
    check(c.vertical_speed < 0.0f, "no jump after coyote time", c.vertical_speed, -1.0f);
    /* Under the 1.2 high ceiling, a 1.1 tall body jumps 0.1 at most: its
     * head stops there and it falls back. */
    CharacterBounds low = level;
    low.shape.height = 1.1f;
    c = (Character){.ground_body = -1, .position = vec3(7, 0, -7), .on_ground = true};
    character_jump(&c);
    peak = 0.0f;
    for (int i = 0; i < 60; ++i) {
        character_update(&c, &g, &model, still, 1.0f, 0.0f, dt, &low);
        peak = fmaxf(peak, c.position.y);
    }
    check(peak <= 0.1f + 1e-4f && peak > 0.05f, "the ceiling stops the jump", peak, 0.1f);
    check(c.on_ground && fabsf(c.position.y) < 1e-6f, "falls back from the ceiling", c.position.y, 0.0f);

    /* A moving platform: a 2 x 2 top, 0.3 up, at x = -6. */
    Vec3 top[4] = {vec3(-1, 0, -1), vec3(-1, 0, 1), vec3(1, 0, 1), vec3(1, 0, -1)};
    uint32_t top_indices[6] = {0, 1, 2, 0, 2, 3};
    CollisionBody platform;
    Mat4 at = mat4_translate(vec3(-6, 0.3f, 0));
    check(collision_body_init(&platform, top, 4, top_indices, 6, at), "platform builds", 0, 1);
    w.bodies = &platform;
    w.body_count = 1;
    c = (Character){.ground_body = -1, .position = vec3(-5.5f, 0.3f, 0), .on_ground = true};
    character_update(&c, &g, &model, still, 1.0f, 0.0f, 0.05f, &level);
    check(c.on_ground && c.ground_body == 0, "stands on the platform", (float)c.ground_body, 0.0f);
    /* It slides along: so does the character. */
    collision_body_move(&platform, mat4_translate(vec3(-5.9f, 0.3f, 0)));
    character_update(&c, &g, &model, still, 1.0f, 0.0f, 0.05f, &level);
    check_near("carried along", c.position.x, -5.4f);
    check_near("carried, at its height", c.position.y, 0.3f);
    /* It goes up, as a lift: so does the character, exactly. */
    collision_body_move(&platform, mat4_translate(vec3(-5.9f, 0.5f, 0)));
    character_update(&c, &g, &model, still, 1.0f, 0.0f, 0.05f, &level);
    check_near("lifted", c.position.y, 0.5f);
    check(c.on_ground && c.ground_body == 0, "still on the lift", (float)c.ground_body, 0.0f);
    /* Faster than a step a frame, and back down as fast: still on it. */
    collision_body_move(&platform, mat4_translate(vec3(-5.9f, 1.0f, 0)));
    character_update(&c, &g, &model, still, 1.0f, 0.0f, 0.05f, &level);
    check_near("a fast lift", c.position.y, 1.0f);
    collision_body_move(&platform, mat4_translate(vec3(-5.9f, 0.5f, 0)));
    character_update(&c, &g, &model, still, 1.0f, 0.0f, 0.05f, &level);
    check_near("a fast drop", c.position.y, 0.5f);
    check(c.on_ground && c.ground_body == 0, "still on the fast lift", (float)c.ground_body, 0.0f);
    /* It turns a quarter turn about its centre: the character goes round
     * with it, and turns as much. */
    float heading = c.heading;
    collision_body_move(&platform, mat4_mul(mat4_translate(vec3(-5.9f, 0.5f, 0)),
                                            mat4_rotate(vec3(0, 1, 0), 0.5f * VM_PI)));
    character_update(&c, &g, &model, still, 1.0f, 0.0f, 0.05f, &level);
    check_near("turned with it: x", c.position.x, -5.9f);
    check_near("turned with it: z", c.position.z, -0.5f);
    check_near("its heading turns too", c.heading, heading + 0.5f * VM_PI);
    /* Jumping off a moving platform keeps its speed: moving +X at 2 units/s,
     * then stopping, the character goes on in the air. */
    collision_body_move(&platform, mat4_translate(vec3(-5.9f, 0.5f, 0)));
    c = (Character){.ground_body = -1, .position = vec3(-5.9f, 0.5f, 0), .on_ground = true};
    character_update(&c, &g, &model, still, 1.0f, 0.0f, 0.05f, &level);
    collision_body_move(&platform, mat4_translate(vec3(-5.8f, 0.5f, 0)));
    character_jump(&c);
    character_update(&c, &g, &model, still, 1.0f, 0.0f, 0.05f, &level);
    float x = c.position.x;
    collision_body_move(&platform, mat4_translate(vec3(-5.8f, 0.5f, 0)));
    character_update(&c, &g, &model, still, 1.0f, 0.0f, 0.05f, &level);
    check(!c.on_ground, "jumped off the platform", 0, 0);
    check_near("keeps the platform's speed in the air", c.position.x - x, 0.1f);
    collision_body_free(&platform);
    collision_mesh_free(&m);

    /* Actions: a model with jump, fall and land clips, jumping 1.25 high
     * (a second in the air). */
    model.animation_count = 6;
    CharacterBounds high = box;
    high.jump_height = 1.25f;
    CharacterGaits found;
    check(character_find_gaits(&model, &found), "gaits with actions", 0, 1);
    check(found.actions[CHARACTER_ACTION_JUMP] == 3 && found.actions[CHARACTER_ACTION_FALL] == 4 &&
              found.actions[CHARACTER_ACTION_LAND] == 5 && found.actions[CHARACTER_ACTION_START] == -1,
          "action clips by name", (float)found.actions[CHARACTER_ACTION_JUMP], 3.0f);
    found.walk_speed = 1.0f;
    found.run_speed = 4.0f;
    int32_t animations[CHARACTER_MAX_SHARES];
    float times[CHARACTER_MAX_SHARES], shares[CHARACTER_MAX_SHARES];
    c = (Character){.ground_body = -1, .clips = {{.animation = -1}, {.animation = -1}}};
    character_jump(&c);
    character_update(&c, &found, &model, still, 1.0f, 0.0f, 0.05f, &high);
    uint32_t n = character_shares(&c, &found, &model, animations, times, shares);
    check(c.action == CHARACTER_ACTION_JUMP && n == 4 && animations[3] == 3, "the jump clip plays", (float)n, 4.0f);
    check_near("fading in", shares[3], 1.0f / 3.0f);
    check_near("over the cycles", shares[0] + shares[1] + shares[2] + shares[3], 1.0f);
    /* Near its end, still in the air: the fall fades in over the jump. */
    for (int i = 0; i < 20 && c.action == CHARACTER_ACTION_JUMP; ++i) {
        character_update(&c, &found, &model, still, 1.0f, 0.0f, 0.05f, &high);
    }
    check(c.action == CHARACTER_ACTION_FALL && !c.on_ground, "falls after the jump clip", (float)c.action, 6.0f);
    check(c.clips[1].time > 0.3f && c.clips[1].time < 0.5f, "near the jump's end", c.clips[1].time, 0.4f);
    n = character_shares(&c, &found, &model, animations, times, shares);
    check(n == 5 && animations[3] == 3 && animations[4] == 4, "the jump fades out under the fall", (float)n, 5.0f);
    float total = 0.0f;
    for (uint32_t i = 0; i < n; ++i) total += shares[i];
    check_near("shares still sum to 1", total, 1.0f);
    /* Landing (from a second in the air) plays the landing clip, then the
     * cycles take over again. */
    for (int i = 0; i < 20 && !c.on_ground; ++i) character_update(&c, &found, &model, still, 1.0f, 0.0f, 0.05f, &high);
    check(c.on_ground && c.action == CHARACTER_ACTION_LAND, "lands with the clip", (float)c.action, 7.0f);
    for (int i = 0; i < 20; ++i) character_update(&c, &found, &model, still, 1.0f, 0.0f, 0.05f, &high);
    n = character_shares(&c, &found, &model, animations, times, shares);
    check(c.action == CHARACTER_ACTION_NONE && n == 3, "back to the cycles", (float)n, 3.0f);
    check_near("all idle again", shares[0], 1.0f);
    /* Without a falling clip, the jump's last frame holds while in the air. */
    CharacterGaits no_fall = found;
    no_fall.actions[CHARACTER_ACTION_FALL] = -1;
    c = (Character){.ground_body = -1, .clips = {{.animation = -1}, {.animation = -1}}};
    character_jump(&c);
    for (int i = 0; i < 15; ++i) character_update(&c, &no_fall, &model, still, 1.0f, 0.0f, 0.05f, &high);
    n = character_shares(&c, &no_fall, &model, animations, times, shares);
    check(!c.on_ground && c.action == CHARACTER_ACTION_JUMP && n == 4, "jump held in the air", (float)n, 4.0f);
    check(times[3] > 0.49f && times[3] < 0.5f, "a held clip stays on its end", times[3], 0.5f);
    check_near("held at full weight", shares[3], 1.0f);
    /* Turn clips: "turn" and the side. */
    Animation turns[2] = {{.name = "TurnRight90", .duration = 1.0f}, {.name = "turn_left", .duration = 1.0f}};
    Model turner = {.nodes = &node, .node_count = 1, .animations = turns, .animation_count = 2};
    check(character_find_action(&turner, CHARACTER_ACTION_TURN_LEFT) == 1 &&
              character_find_action(&turner, CHARACTER_ACTION_TURN_RIGHT) == 0,
          "turn clips by side", 0, 1);

    /* Leaning into a turn: running, pushed towards +X while facing +Z, it
     * turns towards +X and leans that way (the model's up tips that way). */
    c = (Character){.ground_body = -1, .speed = 4.0f};
    for (int i = 0; i < 10; ++i) character_update(&c, &g, &model, (Vec2){1, 0}, 4.0f, 0.0f, 0.02f, &box);
    check(c.lean > 0.1f && c.lean <= 0.35f, "leans into the turn", c.lean, 0.3f);
    Vec4 up = mat4_mul_vec4(character_transform(&c), (Vec4){0, 1, 0, 0});
    check(up.x > 0.05f, "the model's up tips into the turn", up.x, 0.1f);
    /* Straightening out, the lean goes. */
    for (int i = 0; i < 100; ++i) character_update(&c, &g, &model, (Vec2){1, 0}, 4.0f, 0.0f, 0.02f, &box);
    check(fabsf(c.lean) < 1e-3f, "no lean going straight", c.lean, 0.0f);

    /* A landing dips and springs back, without bouncing above the ground. */
    c = (Character){.ground_body = -1, .position = vec3(0, 1, 0)};
    float deepest = 0.0f, highest = 0.0f;
    for (int i = 0; i < 150; ++i) {
        character_update(&c, &g, &model, still, 1.0f, 0.0f, dt, &box);
        deepest = fminf(deepest, c.dip);
        highest = fmaxf(highest, c.dip);
    }
    check(deepest < -0.03f, "a landing dips", deepest, -0.05f);
    check(highest < 1e-3f, "springs back without overshooting", highest, 0.0f);
    check(fabsf(c.dip) < 1e-3f, "and settles", c.dip, 0.0f);
}

/* Not animation, but CPU-side math all the same (temporal anti-aliasing). */
static void test_inverse_and_halton(void) {
    Mat4 view = mat4_look_at(vec3(1.0f, 2.0f, 5.0f), vec3(0.0f, 1.0f, 0.0f), vec3(0.0f, 1.0f, 0.0f));
    Mat4 m = mat4_mul(mat4_perspective(1.0f, 1.5f, 0.1f, 100.0f), view);
    Mat4 id = mat4_mul(mat4_inverse(m), m);
    float worst = 0.0f;
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            float want = row == col ? 1.0f : 0.0f;
            worst = fmaxf(worst, fabsf(MAT4_AT(id, row, col) - want));
        }
    }
    check(worst < 1e-4f, "inverse times matrix is the identity", worst, 0.0f);
    /* Back from the screen: a point projected, then unprojected. */
    Vec4 p = {0.3f, -0.7f, -2.0f, 1.0f};
    Vec4 clip = mat4_mul_vec4(m, p);
    Vec4 ndc = {clip.x / clip.w, clip.y / clip.w, clip.z / clip.w, 1.0f};
    Vec4 back = mat4_mul_vec4(mat4_inverse(m), ndc);
    check_near("unprojected x", back.x / back.w, p.x);
    check_near("unprojected z", back.z / back.w, p.z);
    Mat4 singular = mat4_scale(vec3(1.0f, 0.0f, 1.0f));
    check_near("no inverse: identity", MAT4_AT(mat4_inverse(singular), 1, 1), 1.0f);

    check_near("halton 2: 1", vm_halton(1, 2), 0.5f);
    check_near("halton 2: 3", vm_halton(3, 2), 0.75f);
    check_near("halton 2: 6", vm_halton(6, 2), 0.375f);
    check_near("halton 3: 1", vm_halton(1, 3), 1.0f / 3.0f);
    check_near("halton 3: 5", vm_halton(5, 3), 7.0f / 9.0f);
}

/* A deterministic pseudo-random number in 0..1. */
static float next_random(uint32_t* state) {
    *state = *state * 1664525u + 1013904223u;
    return (float)(*state >> 8) / 16777216.0f;
}

/* The cluster a fragment at world position p lands in, worked out the way
 * scene.glsl's light_cluster does it; false if p isn't on the image. */
static bool shader_cluster(const ClusterView* v, Vec3 p, int out[3]) {
    Vec4 clip = mat4_mul_vec4(v->view_proj, vec4_from_vec3(p, 1.0f));
    float depth = -(MAT4_AT(v->view, 2, 0) * p.x + MAT4_AT(v->view, 2, 1) * p.y + MAT4_AT(v->view, 2, 2) * p.z +
                    MAT4_AT(v->view, 2, 3));
    if (depth < v->near_z || depth > v->far_z || clip.w <= 0.0f) return false;
    float u = clip.x / clip.w * 0.5f + 0.5f, w = clip.y / clip.w * 0.5f + 0.5f;
    if (u < 0.0f || u >= 1.0f || w < 0.0f || w >= 1.0f) return false;
    float slices = (float)CLUSTER_Z / logf(v->far_z / v->near_z);
    float s = logf(depth) * slices - logf(v->near_z) * slices;
    s = s < 0.0f ? 0.0f : s > CLUSTER_Z - 1 ? CLUSTER_Z - 1 : s;
    out[0] = (int)(u * CLUSTER_X);
    out[1] = (int)(w * CLUSTER_Y);
    out[2] = (int)s;
    return true;
}

static LightClusters s_clusters;
static uint32_t s_cluster_words[CLUSTER_WORDS];

static void test_light_clusters(void) {
    ClusterView v = {.near_z = 0.1f, .far_z = 200.0f};
    v.view = mat4_look_at(vec3(1.0f, 2.0f, 5.0f), vec3(0.0f, 0.5f, -3.0f), vec3(0.0f, 1.0f, 0.0f));
    v.view_proj = mat4_mul(mat4_perspective(1.0f, 16.0f / 9.0f, v.near_z, v.far_z), v.view);

    /* Slices: thicker further away, the first at the near plane, the last at the far one. */
    check(light_cluster_slice(&v, 0.05f) == 0, "slice before near", (float)light_cluster_slice(&v, 0.05f), 0.0f);
    check(light_cluster_slice(&v, 0.11f) == 0, "slice at near", (float)light_cluster_slice(&v, 0.11f), 0.0f);
    check(light_cluster_slice(&v, 199.0f) == CLUSTER_Z - 1, "slice at far", (float)light_cluster_slice(&v, 199.0f),
          CLUSTER_Z - 1);
    check(light_cluster_slice(&v, 1000.0f) == CLUSTER_Z - 1, "slice beyond far", (float)light_cluster_slice(&v, 1000.0f),
          CLUSTER_Z - 1);
    check(light_cluster_slice(&v, sqrtf(0.1f * 200.0f)) == CLUSTER_Z / 2, "slice halfway (geometric mean)",
          (float)light_cluster_slice(&v, sqrtf(0.1f * 200.0f)), CLUSTER_Z / 2);

    /* Every point of a light's sphere that a fragment can be at must land in
     * the light's range, whatever the sphere: near, far, small, big, at the
     * image's edges, through the near plane. */
    uint32_t state = 12345u;
    int misses = 0, ranges = 0, full_width = 0;
    for (int n = 0; n < 400; ++n) {
        ClusterLight light = {
            .center = vec3(next_random(&state) * 40.0f - 20.0f, next_random(&state) * 20.0f - 10.0f,
                           next_random(&state) * -60.0f + 6.0f),
            .radius = 0.05f + next_random(&state) * next_random(&state) * 8.0f,
        };
        int lo[3], hi[3];
        bool any = light_cluster_range(&v, &light, lo, hi);
        ranges += any;
        full_width += any && lo[0] == 0 && hi[0] == CLUSTER_X - 1;
        for (int k = 0; k < 300; ++k) {
            /* A point in the sphere, more of them near its surface. */
            Vec3 d = vec3(next_random(&state) * 2.0f - 1.0f, next_random(&state) * 2.0f - 1.0f,
                          next_random(&state) * 2.0f - 1.0f);
            float len = vec3_length(d);
            if (len < 1e-3f || len > 1.0f) continue;
            Vec3 p = vec3_add(light.center, vec3_scale(d, light.radius * sqrtf(sqrtf(len)) / len));
            int c[3];
            if (!shader_cluster(&v, p, c)) continue;
            bool inside = any;
            for (int a = 0; a < 3 && inside; ++a) inside = c[a] >= lo[a] && c[a] <= hi[a];
            misses += !inside;
        }
    }
    check(misses == 0, "points of a light's sphere outside its clusters", (float)misses, 0.0f);
    /* And the ranges are not just everything. */
    check(ranges > 100 && full_width < ranges / 2, "lights get narrow ranges", (float)full_width, (float)ranges);

    /* Behind the camera, or beyond the far plane: no clusters. A light
     * around the camera: the whole image, from the first slice. */
    int lo[3], hi[3];
    ClusterLight behind = {.center = vec3(1.0f, 2.0f, 12.0f), .radius = 2.0f};
    check(!light_cluster_range(&v, &behind, lo, hi), "light behind the camera", 1.0f, 0.0f);
    ClusterLight around = {.center = vec3(1.0f, 2.0f, 5.5f), .radius = 1.0f};
    check(light_cluster_range(&v, &around, lo, hi) && lo[0] == 0 && hi[0] == CLUSTER_X - 1 && lo[1] == 0 &&
              hi[1] == CLUSTER_Y - 1 && lo[2] == 0,
          "light around the camera covers the image", (float)hi[0], CLUSTER_X - 1);
    /* Just off the image's left edge, poking a little into it: the first
     * column of tiles. */
    float half_width = 10.0f * tanf(0.5f) * 16.0f / 9.0f;
    Vec4 edge = mat4_mul_vec4(mat4_inverse(v.view), vec4(-1.04f * half_width, 0.0f, -10.0f, 1.0f));
    ClusterLight poking = {.center = vec3(edge.x, edge.y, edge.z), .radius = 0.6f};
    check(light_cluster_range(&v, &poking, lo, hi) && lo[0] == 0 && hi[0] == 0,
          "light poking into the image's edge", (float)hi[0], 0.0f);
    ClusterLight sun = {.everywhere = true};
    check(light_cluster_range(&v, &sun, lo, hi) && hi[2] == CLUSTER_Z - 1 && hi[0] == CLUSTER_X - 1,
          "directional light everywhere", (float)hi[2], CLUSTER_Z - 1);

    /* The lists: each cluster's lights, in increasing order, nothing else. */
    ClusterLight lights[5] = {
        {.center = vec3(0.0f, 0.5f, -3.0f), .radius = 1.0f},
        behind,
        {.center = vec3(-6.0f, 0.0f, -20.0f), .radius = 3.0f},
        sun,
        {.center = vec3(0.5f, 0.5f, -4.0f), .radius = 2.0f},
    };
    uint32_t total = light_clusters_build(&s_clusters, &v, lights, 5, s_cluster_words);
    uint32_t expected_total = 0;
    int wrong = 0;
    for (int z = 0; z < CLUSTER_Z; ++z) {
        for (int y = 0; y < CLUSTER_Y; ++y) {
            for (int x = 0; x < CLUSTER_X; ++x) {
                uint32_t want[5], want_count = 0;
                for (uint32_t i = 0; i < 5; ++i) {
                    if (light_cluster_range(&v, &lights[i], lo, hi) && x >= lo[0] && x <= hi[0] && y >= lo[1] &&
                        y <= hi[1] && z >= lo[2] && z <= hi[2]) {
                        want[want_count++] = i;
                    }
                }
                expected_total += want_count;
                uint32_t word = s_cluster_words[(z * CLUSTER_Y + y) * CLUSTER_X + x];
                uint32_t first = word & ((1u << CLUSTER_OFFSET_BITS) - 1u), count = word >> CLUSTER_OFFSET_BITS;
                wrong += count != want_count;
                for (uint32_t k = 0; k < count && k < want_count; ++k) {
                    wrong += s_cluster_words[CLUSTER_COUNT + first + k] != want[k];
                }
            }
        }
    }
    check(wrong == 0, "cluster lists", (float)wrong, 0.0f);
    check(total == expected_total && s_clusters.dropped == 0, "cluster entries", (float)total, (float)expected_total);

    /* More entries than fit: the lists are cut short, nothing overflows. */
    ClusterLight many[48];
    for (int i = 0; i < 48; ++i) many[i] = sun;
    total = light_clusters_build(&s_clusters, &v, many, 48, s_cluster_words);
    check(total == CLUSTER_INDEX_CAPACITY, "full clusters hold the capacity", (float)total, CLUSTER_INDEX_CAPACITY);
    check(s_clusters.dropped == 48u * CLUSTER_COUNT - CLUSTER_INDEX_CAPACITY, "dropped entries counted",
          (float)s_clusters.dropped, 48.0f * CLUSTER_COUNT - CLUSTER_INDEX_CAPACITY);
    uint32_t last = s_cluster_words[CLUSTER_COUNT - 1];
    check((last >> CLUSTER_OFFSET_BITS) == 0, "the last cluster's list is empty when full",
          (float)(last >> CLUSTER_OFFSET_BITS), 0.0f);
}

/* The texture cache (texture_cache.c) with the GPU side stubbed out: it
 * makes no texture, only says which blocks it was given. */
static uint64_t s_loaded_size;
double window_time(void) { return 0.0; }
bool texture_create_from_blocks(GpuContext* ctx, TextureBlockFormat format, bool srgb, uint32_t width, uint32_t height,
                                uint32_t mips, const void* blocks, uint64_t size, Texture* out) {
    s_loaded_size = size;
    return true;
}

static bool file_exists(const char* dir, uint64_t source_key, GpuContext* ctx) {
    /* The file name is the full key, which mixes in the context: find out by
     * loading, which also counts as a use. */
    (void)dir;
    Texture t;
    s_loaded_size = 0;
    return texture_cache_load(ctx, source_key, &t);
}

static void test_texture_cache(void) {
    char dir[] = "/tmp/engine_cache_test_XXXXXX";
    if (!mkdtemp(dir)) {
        check(false, "mkdtemp", 0, 0);
        return;
    }
    GpuContext ctx = {.texture_compression = TEXTURE_COMPRESSION_BC, .texture_encoder_hash = 1234};
    texture_cache_open(&ctx, dir);
    check(ctx.texture_cache != NULL, "cache opened", 0, 1);
    if (!ctx.texture_cache) return;
    /* Room for three 1000-byte textures (with their headers), not four. */
    texture_cache_set_limit(&ctx, 3 * 1100);
    static uint8_t blocks[1000];
    for (uint64_t key = 1; key <= 3; ++key) texture_cache_store(&ctx, key, TEXTURE_BLOCK_BC1, false, 64, 64, 7, blocks, 1000);
    check(file_exists(dir, 1, &ctx), "texture 1 kept", 0, 1);
    check_near("its blocks", (float)s_loaded_size, 1000.0f);
    check(file_exists(dir, 3, &ctx), "texture 3 kept", 0, 1);
    check(!file_exists(dir, 4, &ctx), "no texture 4 yet", 1, 0);
    /* 2 is now the least recently used (1 and 3 were just loaded). */
    texture_cache_store(&ctx, 4, TEXTURE_BLOCK_BC1, false, 64, 64, 7, blocks, 1000);
    check(!file_exists(dir, 2, &ctx), "texture 2 evicted", 1, 0);
    check(file_exists(dir, 4, &ctx), "texture 4 kept", 0, 1);
    check(file_exists(dir, 1, &ctx), "texture 1 still kept", 0, 1);

    /* Another encoder (or format family) doesn't find the old blocks. */
    ctx.texture_encoder_hash = 99;
    check(!file_exists(dir, 1, &ctx), "a new encoder misses", 1, 0);
    ctx.texture_encoder_hash = 1234;

    /* The index survives a restart: 3 is now the oldest, and goes next. */
    texture_cache_close(&ctx);
    texture_cache_open(&ctx, dir);
    texture_cache_set_limit(&ctx, 3 * 1100);
    texture_cache_store(&ctx, 5, TEXTURE_BLOCK_BC1, false, 64, 64, 7, blocks, 1000);
    check(!file_exists(dir, 3, &ctx), "texture 3 evicted after a restart", 1, 0);
    check(file_exists(dir, 5, &ctx), "texture 5 kept", 0, 1);
    texture_cache_close(&ctx);

    /* Different bytes hash differently, the same the same. */
    const char a[] = "some image bytes, long enough for words", b[] = "some image bytes, long enough for wordz";
    check(texture_hash(a, sizeof(a), 0) != texture_hash(b, sizeof(b), 0), "hashes differ", 0, 1);
    check(texture_hash(a, sizeof(a), 0) == texture_hash(a, sizeof(a), 0), "hashes repeat", 0, 1);
    check(texture_hash(a, sizeof(a), 0) != texture_hash(a, sizeof(a), 1), "seeds matter", 0, 1);

    char command[128];
    snprintf(command, sizeof(command), "rm -rf %s", dir);
    if (system(command) != 0) printf("could not remove %s\n", dir);
}

/* Adaptive resolution: down in one jump to what fits, up one step at a time
 * after three calm measurements, never past its bounds, and nothing when off. */
static void test_adaptive_resolution(void) {
    AdaptiveResolution a;
    adaptive_resolution_reset(&a, 20.0f, 1.0f);
    check_near("adaptive starts at the max", adaptive_resolution_scale(&a), 1.0f);
    check_near("adaptive skips its first measurement", adaptive_resolution_update(&a, 80.0f), 1.0f);
    check_near("adaptive skips its second measurement", adaptive_resolution_update(&a, 80.0f), 1.0f);
    /* 40 ms against 20: sqrt(0.95 * 0.5) = 0.689 of the scale, rounded down to 65%. */
    check_near("adaptive jumps down to what fits", adaptive_resolution_update(&a, 40.0f), 0.65f);
    check_near("adaptive skips the measurement after a change", adaptive_resolution_update(&a, 40.0f), 0.65f);
    /* Just over: at least one step down. */
    check_near("adaptive steps down when barely over", adaptive_resolution_update(&a, 20.5f), 0.60f);
    adaptive_resolution_update(&a, 10.0f); /* skipped */
    /* 16 ms at 60% predicts 16 * (65/60)^2 = 18.8 for 65%, over 85% of 20: stay. */
    for (int i = 0; i < 5; ++i) adaptive_resolution_update(&a, 16.0f);
    check_near("adaptive stays without headroom", adaptive_resolution_scale(&a), 0.60f);
    /* 12 ms predicts 14.1: room, but only after three in a row. */
    check_near("adaptive waits (1)", adaptive_resolution_update(&a, 12.0f), 0.60f);
    check_near("adaptive waits (2)", adaptive_resolution_update(&a, 12.0f), 0.60f);
    check_near("adaptive steps up after three", adaptive_resolution_update(&a, 12.0f), 0.65f);
    /* A busy measurement in between starts the count over. */
    adaptive_resolution_update(&a, 12.0f); /* skipped */
    adaptive_resolution_update(&a, 12.0f);
    adaptive_resolution_update(&a, 12.0f);
    adaptive_resolution_update(&a, 19.0f);
    adaptive_resolution_update(&a, 12.0f);
    check_near("adaptive count starts over", adaptive_resolution_update(&a, 12.0f), 0.65f);
    check_near("adaptive then steps up", adaptive_resolution_update(&a, 12.0f), 0.70f);
    /* A step down that saves nothing: stop there, until the time grows by a quarter. */
    adaptive_resolution_reset(&a, 20.0f, 1.0f);
    adaptive_resolution_update(&a, 40.0f); /* skipped */
    adaptive_resolution_update(&a, 40.0f); /* skipped */
    check_near("adaptive down before getting stuck", adaptive_resolution_update(&a, 40.0f), 0.65f);
    adaptive_resolution_update(&a, 40.0f); /* skipped */
    check_near("adaptive stuck when a step saved nothing", adaptive_resolution_update(&a, 39.0f), 0.65f);
    check_near("adaptive stays stuck", adaptive_resolution_update(&a, 45.0f), 0.65f);
    check_near("adaptive unstuck by a busier scene", adaptive_resolution_update(&a, 50.0f), 0.50f);
    adaptive_resolution_update(&a, 15.0f); /* skipped */
    check_near("adaptive not stuck after a step that paid", adaptive_resolution_update(&a, 15.0f), 0.50f);
    /* Never below half the max, nor above it. */
    adaptive_resolution_reset(&a, 10.0f, 0.75f);
    check_near("adaptive rounds the max to a step", adaptive_resolution_scale(&a), 0.75f);
    adaptive_resolution_update(&a, 1000.0f); /* skipped */
    adaptive_resolution_update(&a, 1000.0f); /* skipped */
    check_near("adaptive stops at half the max", adaptive_resolution_update(&a, 1000.0f), 0.40f);
    adaptive_resolution_reset(&a, 10.0f, 1.0f);
    for (int i = 0; i < 10; ++i) adaptive_resolution_update(&a, 1.0f);
    check_near("adaptive stays at the max", adaptive_resolution_scale(&a), 1.0f);
    adaptive_resolution_reset(&a, 10.0f, 0.3f);
    adaptive_resolution_update(&a, 1000.0f);
    adaptive_resolution_update(&a, 1000.0f);
    check_near("adaptive never below 25%", adaptive_resolution_update(&a, 1000.0f), 0.25f);
    adaptive_resolution_reset(&a, 0.0f, 1.0f);
    for (int i = 0; i < 3; ++i) adaptive_resolution_update(&a, 1000.0f);
    check_near("adaptive off changes nothing", adaptive_resolution_scale(&a), 1.0f);
}

/* Effect files: keys, defaults, mistakes and where they are, placing. */
static void test_effects(void) {
    Effect e;
    char error[256];
    const char* text = "# a campfire\n"
                       "[emitter]\n"
                       "count = 70   # flames\n"
                       "position = 0 0.15 0\n"
                       "life = 0.5 0.9\n"
                       "size = 0.55 0.25\n"
                       "color_start = 1 0.5 0.25 0.8\n"
                       "emissive = 1.5\n"
                       "flipbook = fire\n"
                       "\n"
                       "[emitter]\n"
                       "\tvelocity =  1 2 3  \n"
                       "flipbook = sheet.png 4 2\n"
                       "flipbook_fps = 12\n";
    bool ok = effect_parse(text, &e, error, sizeof(error));
    check(ok, "effect: parses", ok, 1);
    check(e.count == 2, "effect: emitters", (float)e.count, 2);
    const ParticleEmitter* a = &e.emitters[0].emitter;
    check(a->count == 70, "effect: count", (float)a->count, 70);
    check_near("effect: position y", a->position.y, 0.15f);
    check_near("effect: life min", a->life_min, 0.5f);
    check_near("effect: life max", a->life_max, 0.9f);
    check_near("effect: size start", a->size_start, 0.55f);
    check_near("effect: size end", a->size_end, 0.25f);
    check_near("effect: colour b", a->color_start.z, 0.25f);
    check_near("effect: colour a", a->color_start.w, 0.8f);
    check_near("effect: emissive", a->emissive, 1.5f);
    check(strcmp(e.emitters[0].flipbook, "fire") == 0, "effect: built-in flipbook", 0, 0);
    check(a->flipbook == NULL, "effect: no GPU flipbook yet", 0, 0);
    /* What the file doesn't say keeps particle_emitter_default's value. */
    ParticleEmitter d = particle_emitter_default();
    check_near("effect: default drag", a->drag, d.drag);
    check_near("effect: default spread", a->spread, d.spread);
    const EffectEmitter* b = &e.emitters[1];
    check(b->emitter.count == d.count, "effect: default count", (float)b->emitter.count, (float)d.count);
    check_near("effect: velocity x", b->emitter.velocity.x, 1.0f);
    check_near("effect: velocity z", b->emitter.velocity.z, 3.0f);
    check(strcmp(b->flipbook, "sheet.png") == 0, "effect: picture flipbook", 0, 0);
    check(b->columns == 4 && b->rows == 2, "effect: picture's frames", (float)b->columns, 4);
    check_near("effect: fps", b->emitter.flipbook_fps, 12.0f);

    /* Mistakes, and the line they're on. */
    struct {
        const char* text;
        const char* error;
    } bad[] = {
        {"", "line 0: no [emitter]"},
        {"# nothing\n\n", "line 2: no [emitter]"},
        {"count = 3\n", "line 1: 'count' before any [emitter]"},
        {"[emitter]\n[fountain]\n", "line 2: unknown section [fountain]"},
        {"[emitter]\n\nspeed = 3\n", "line 3: unknown key 'speed'"},
        {"[emitter]\nvelocity = 1 2\n", "line 2: 'velocity' wants 3 numbers"},
        {"[emitter]\nvelocity = 1 2 3 4\n", "line 2: 'velocity' wants 3 numbers"},
        {"[emitter]\ndrag = fast\n", "line 2: 'drag' wants 1 number"},
        {"[emitter]\ncount = 0\n", "line 2: count wants a number from 1 to 65536"},
        {"[emitter]\ncount = 70000\n", "line 2: count wants a number from 1 to 65536"},
        {"[emitter]\nlife 3\n", "line 2: expected key = value"},
        {"[emitter]\nflipbook = sheet.png\n", "line 2: flipbook wants smoke, fire, or a picture with its columns and rows"},
        {"[emitter]\nflipbook = smoke 8 8\n", "line 2: flipbook wants smoke, fire, or a picture with its columns and rows"},
        {"[emitter]\nflipbook = sheet.png 0 4\n", "line 2: flipbook wants smoke, fire, or a picture with its columns and rows"},
        {"[emitter]\nflipbook =\n", "line 2: flipbook wants smoke, fire, or a picture with its columns and rows"},
        {"[emitter]\n[emitter]\n[emitter]\n[emitter]\n[emitter]\n[emitter]\n[emitter]\n[emitter]\n[emitter]\n",
         "line 9: more than 8 emitters"},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        bool parsed = effect_parse(bad[i].text, &e, error, sizeof(error));
        bool right = !parsed && strcmp(error, bad[i].error) == 0;
        if (!right) printf("  effect error %zu: \"%s\", want \"%s\"\n", i, parsed ? "(parsed)" : error, bad[i].error);
        check(right, "effect: error and line", (float)i, (float)i);
    }
    /* Windows line endings read the same. */
    ok = effect_parse("[emitter]\r\nradius = 2\r\n", &e, error, sizeof(error));
    check(ok && fabsf(e.emitters[0].emitter.radius - 2.0f) < 1e-6f, "effect: CRLF", e.emitters[0].emitter.radius, 2);

    /* Placing: positions move and scale, sizes and speeds scale, times don't. */
    EffectEmitter p = {.emitter = particle_emitter_default()};
    p.emitter.position = vec3(1.0f, 2.0f, 0.0f);
    p.emitter.velocity = vec3(0.0f, 3.0f, 0.0f);
    p.emitter.acceleration = vec3(0.0f, -9.8f, 0.0f);
    p.emitter.radius = 0.5f;
    p.emitter.spread = 0.25f;
    p.emitter.size_start = 0.2f;
    p.emitter.size_end = 0.4f;
    p.emitter.life_min = 1.0f;
    p.emitter.life_max = 2.0f;
    ParticleEmitter m = effect_place(&p, 10.0f, 0.0f, -5.0f, 2.0f);
    check_near("place: x", m.position.x, 12.0f);
    check_near("place: y", m.position.y, 4.0f);
    check_near("place: z", m.position.z, -5.0f);
    check_near("place: velocity", m.velocity.y, 6.0f);
    check_near("place: gravity", m.acceleration.y, -19.6f);
    check_near("place: radius", m.radius, 1.0f);
    check_near("place: spread", m.spread, 0.5f);
    check_near("place: size start", m.size_start, 0.4f);
    check_near("place: size end", m.size_end, 0.8f);
    check_near("place: life", m.life_max, 2.0f);
    check_near("place: drag", m.drag, p.emitter.drag);
}

/* Alpha summed over a frame of a flipbook, and how far from the frame's
 * centre it reaches. */
static float frame_coverage(const uint8_t* pixels, uint32_t width, uint32_t frame, float* border) {
    uint32_t x0 = (frame % FLIPBOOK_COLUMNS) * FLIPBOOK_FRAME_SIZE, y0 = (frame / FLIPBOOK_COLUMNS) * FLIPBOOK_FRAME_SIZE;
    float sum = 0.0f;
    *border = 0.0f;
    for (uint32_t y = 0; y < FLIPBOOK_FRAME_SIZE; ++y) {
        for (uint32_t x = 0; x < FLIPBOOK_FRAME_SIZE; ++x) {
            float a = pixels[((size_t)(y0 + y) * width + x0 + x) * 4 + 3] / 255.0f;
            sum += a;
            bool edge = x == 0 || y == 0 || x == FLIPBOOK_FRAME_SIZE - 1 || y == FLIPBOOK_FRAME_SIZE - 1;
            if (edge) *border = fmaxf(*border, a);
        }
    }
    return sum / (FLIPBOOK_FRAME_SIZE * FLIPBOOK_FRAME_SIZE);
}

/* The built-in flipbooks: shapes inside their frames, moving, smoke growing,
 * fire dying down, and fire's colour hotter in the middle. */
static void test_flipbooks(void) {
    check(flipbook_kind_from_name("smoke") == FLIPBOOK_SMOKE, "flipbook: smoke", 0, 0);
    check(flipbook_kind_from_name("fire") == FLIPBOOK_FIRE, "flipbook: fire", 0, 0);
    check(flipbook_kind_from_name("sheet.png") == FLIPBOOK_NONE, "flipbook: a picture", 0, 0);
    uint32_t w = 0, h = 0;
    check(flipbook_make(FLIPBOOK_NONE, &w, &h) == NULL, "flipbook: none", 0, 0);
    const uint32_t last = FLIPBOOK_COLUMNS * FLIPBOOK_ROWS - 1;
    for (int kind = FLIPBOOK_SMOKE; kind <= FLIPBOOK_FIRE; ++kind) {
        uint8_t* pixels = flipbook_make((FlipbookKind)kind, &w, &h);
        check(pixels != NULL, "flipbook: made", 0, 1);
        if (!pixels) continue;
        check(w == FLIPBOOK_COLUMNS * FLIPBOOK_FRAME_SIZE, "flipbook: width", (float)w, FLIPBOOK_COLUMNS * FLIPBOOK_FRAME_SIZE);
        check(h == FLIPBOOK_ROWS * FLIPBOOK_FRAME_SIZE, "flipbook: height", (float)h, FLIPBOOK_ROWS * FLIPBOOK_FRAME_SIZE);
        float worst_border = 0.0f, first_border, last_border;
        for (uint32_t f = 0; f <= last; ++f) {
            float border;
            float cover = frame_coverage(pixels, w, f, &border);
            worst_border = fmaxf(worst_border, border);
            check(cover > 0.02f, "flipbook: every frame shows something", cover, 0.02f);
        }
        /* Nothing touches a frame's border, or the next frame's shape would
         * bleed in (linear filtering) and edges would show as lines. */
        check(worst_border == 0.0f, "flipbook: clear borders", worst_border, 0.0f);
        float first = frame_coverage(pixels, w, 0, &first_border);
        float final = frame_coverage(pixels, w, last, &last_border);
        if (kind == FLIPBOOK_SMOKE) check(final > 1.3f * first, "flipbook: smoke grows", final, 1.3f * first);
        else check(final < 0.8f * first, "flipbook: fire dies down", final, 0.8f * first);
        /* Neighbouring frames differ (it moves), a little (it's smooth). */
        uint32_t differ = 0, total = FLIPBOOK_FRAME_SIZE * FLIPBOOK_FRAME_SIZE;
        float largest = 0.0f;
        for (uint32_t y = 0; y < FLIPBOOK_FRAME_SIZE; ++y) {
            for (uint32_t x = 0; x < FLIPBOOK_FRAME_SIZE; ++x) {
                float a0 = pixels[((size_t)y * w + x) * 4 + 3], a1 = pixels[((size_t)y * w + x + FLIPBOOK_FRAME_SIZE) * 4 + 3];
                differ += a0 != a1;
                largest = fmaxf(largest, fabsf(a0 - a1) / 255.0f);
            }
        }
        check(differ > total / 20, "flipbook: frames move", (float)differ, (float)(total / 20));
        check(largest < 0.6f, "flipbook: frames move smoothly", largest, 0.6f);
        if (kind == FLIPBOOK_FIRE) {
            /* The middle of the flame's base is hotter (more green: yellow)
             * than near its edge (red-orange). */
            uint32_t cx = FLIPBOOK_FRAME_SIZE / 2, cy = FLIPBOOK_FRAME_SIZE * 3 / 4;
            const uint8_t* mid = pixels + ((size_t)cy * w + cx) * 4;
            uint32_t ex = cx;
            while (ex + 1 < FLIPBOOK_FRAME_SIZE && pixels[((size_t)cy * w + ex + 1) * 4 + 3] > 40) ++ex;
            const uint8_t* rim = pixels + ((size_t)cy * w + ex) * 4;
            check(mid[1] > rim[1] + 20, "flipbook: fire hotter inside", mid[1], rim[1] + 20);
        } else {
            /* Smoke is grey: the particle's colour tints it. */
            const uint8_t* mid = pixels + ((size_t)(FLIPBOOK_FRAME_SIZE / 2) * w + FLIPBOOK_FRAME_SIZE / 2) * 4;
            check(mid[0] == mid[1] && mid[1] == mid[2], "flipbook: smoke is grey", mid[0], mid[1]);
        }
        free(pixels);
    }
}

static void check_vec3(const char* what, Vec3 got, Vec3 want) {
    bool ok = fabsf(got.x - want.x) < 1e-4f && fabsf(got.y - want.y) < 1e-4f && fabsf(got.z - want.z) < 1e-4f;
    if (!ok) printf("  %s: got (%f, %f, %f), want (%f, %f, %f)\n", what, got.x, got.y, got.z, want.x, want.y, want.z);
    check(ok, what, 0, 0);
}

static Vec3 world_position(const Entity* e) {
    return vec3(MAT4_AT(e->world, 0, 3), MAT4_AT(e->world, 1, 3), MAT4_AT(e->world, 2, 3));
}

/* Scene files: keys, defaults, parents, mistakes; and the transforms. */
static void test_scenes(void) {
    SceneDesc d;
    char error[256];
    const char* text = "[scene]\n"
                       "camera = 0 1.6 6 0 -5\n"
                       "sun = 0.4 1 0.6\n"
                       "sun_intensity = 1.5\n"
                       "floor = true\n"
                       "\n"
                       "[entity]   # a turntable\n"
                       "name = table\n"
                       "position = 1 0 0\n"
                       "rotation = 90 0 0\n"
                       "scale = 2\n"
                       "spin = 45\n"
                       "model = models/Table.glb\n"
                       "[entity]\n"
                       "name = lamp\n"
                       "parent = table\n"
                       "position = 0 0 -1\n"
                       "light = spot\n"
                       "color = 1 0.5 0.25\n"
                       "intensity = 20\n"
                       "cone = 10 40\n"
                       "shadow = false\n"
                       "effect = ../effects/campfire.effect\n"
                       "[entity]\n"
                       "scale = 1 2 3\n"
                       "animation = Walk\n"
                       "anim_speed = 0.5\n";
    bool ok = scene_desc_parse(text, &d, error, sizeof(error));
    check(ok, "scene: parses", ok, 1);
    if (!ok) {
        printf("  %s\n", error);
        return;
    }
    check(d.count == 3, "scene: entities", (float)d.count, 3);
    check(d.has_camera && d.camera[1] == 1.6f && d.camera[4] == -5.0f, "scene: camera", d.camera[1], 1.6f);
    check(d.has_sun && d.sun.y == 1.0f, "scene: sun", d.sun.y, 1);
    check_near("scene: sun intensity", d.sun_intensity, 1.5f);
    check(d.floor && !d.night, "scene: floor", d.floor, 1);
    const Entity* table = &d.entities[0];
    const Entity* lamp = &d.entities[1];
    const Entity* third = &d.entities[2];
    check(strcmp(table->name, "table") == 0 && table->parent == -1, "scene: table", (float)table->parent, -1);
    check_vec3("scene: uniform scale", table->scale, vec3(2.0f, 2.0f, 2.0f));
    check(strcmp(table->model, "models/Table.glb") == 0, "scene: model path", 0, 0);
    check_near("scene: spin", table->spin, 45.0f);
    check(lamp->parent == 0, "scene: parent by name", (float)lamp->parent, 0);
    check(lamp->has_light && lamp->light.type == LIGHT_SPOT, "scene: spot light", lamp->has_light, 1);
    check_vec3("scene: light colour", lamp->light.color, vec3(1.0f, 0.5f, 0.25f));
    check_near("scene: intensity", lamp->light.intensity, 20.0f);
    check_near("scene: inner cone", lamp->light.inner_cone, vm_radians(10.0f));
    check_near("scene: outer cone", lamp->light.outer_cone, vm_radians(40.0f));
    check(lamp->light.no_shadow, "scene: no shadow", lamp->light.no_shadow, 1);
    check(strcmp(lamp->effect, "../effects/campfire.effect") == 0, "scene: effect path", 0, 0);
    check(!table->has_light && !third->model[0], "scene: no light or model unless said", 0, 0);
    check_vec3("scene: x y z scale", third->scale, vec3(1.0f, 2.0f, 3.0f));
    check(strcmp(third->animation, "Walk") == 0, "scene: animation", 0, 0);
    check_near("scene: anim speed", third->anim_speed, 0.5f);
    check(third->parent == -1, "scene: no parent", (float)third->parent, -1);
    check_near("scene: default anim speed", table->anim_speed, 1.0f);
    check(!lamp->light.no_shadow || !table->light.no_shadow, "scene: shadows by default", table->light.no_shadow, 0);

    /* The table stands at (1, 0, 0) turned a quarter left, twice as big;
     * the lamp a metre in front of it in its space: -Z turned a quarter
     * about Y is -X, times 2: the world's origin minus... (1 - 2, 0, 0). */
    entity_update_transforms(&d, 0.0f);
    check_vec3("scene: table position", world_position(table), vec3(1.0f, 0.0f, 0.0f));
    check_vec3("scene: child through its parent", world_position(lamp), vec3(-1.0f, 0.0f, 0.0f));
    check_near("scene: child's scale", entity_world_scale(lamp), 2.0f);
    Light l = entity_light(lamp);
    check_vec3("scene: light at the entity", l.position, vec3(-1.0f, 0.0f, 0.0f));
    check_vec3("scene: spot along -Z", l.direction, vec3(-1.0f, 0.0f, 0.0f));
    /* Two seconds of 45 degrees a second: turned 180 degrees, carrying the lamp. */
    entity_update_transforms(&d, 2.0f);
    check_near("scene: spun", table->spun, 90.0f);
    check_vec3("scene: spinning parent carries its child", world_position(lamp), vec3(1.0f, 0.0f, 2.0f));
    check_vec3("scene: the child's light turns too", entity_light(lamp).direction, vec3(0.0f, 0.0f, 1.0f));
    scene_desc_free(&d);

    /* Yaw, then pitch: pitching up 90 degrees points -Z at the sky, whatever the yaw. */
    ok = scene_desc_parse("[entity]\nrotation = 90 90 0\nlight = spot\n", &d, error, sizeof(error));
    check(d.sun_intensity < 0.0f, "scene: the usual sun unless said", d.sun_intensity, -1);
    entity_update_transforms(&d, 0.0f);
    check(ok && d.entities[0].has_light, "scene: one spot", ok, 1);
    check_vec3("scene: yaw then pitch", entity_light(&d.entities[0]).direction, vec3(0.0f, 1.0f, 0.0f));
    /* Roll last: it turns about the entity's own -Z, which stays put. */
    scene_desc_free(&d);
    ok = scene_desc_parse("[entity]\nrotation = 0 0 90\nlight = spot\n", &d, error, sizeof(error));
    entity_update_transforms(&d, 0.0f);
    check_vec3("scene: roll keeps the axis", entity_light(&d.entities[0]).direction, vec3(0.0f, 0.0f, -1.0f));
    Mat4 m = d.entities[0].world;
    check_vec3("scene: roll turns X to Y", vec3(MAT4_AT(m, 0, 0), MAT4_AT(m, 1, 0), MAT4_AT(m, 2, 0)), vec3(0.0f, 1.0f, 0.0f));
    scene_desc_free(&d);
    /* Pitch, then roll inside it: X rolls to Y, which the pitch then lifts to Z. */
    ok = scene_desc_parse("[entity]\nrotation = 0 90 90\n", &d, error, sizeof(error));
    entity_update_transforms(&d, 0.0f);
    m = d.entities[0].world;
    check_vec3("scene: pitch then roll", vec3(MAT4_AT(m, 0, 0), MAT4_AT(m, 1, 0), MAT4_AT(m, 2, 0)), vec3(0.0f, 0.0f, 1.0f));
    scene_desc_free(&d);

    struct {
        const char* text;
        const char* error;
    } bad[] = {
        {"", "line 0: no [entity]"},
        {"[scene]\nfloor = true\n", "line 2: no [entity]"},
        {"name = a\n", "line 1: 'name' before any [scene] or [entity]"},
        {"[entity]\n[room]\n", "line 2: unknown section [room]"},
        {"[entity\n", "line 1: expected [section]"},
        {"[entity]\ncolour = 1 1 1\n", "line 2: unknown key 'colour' in [entity]"},
        {"[scene]\nfog = 1\n", "line 2: unknown key 'fog' in [scene]"},
        {"[entity]\nparent = table\n", "line 2: no entity named 'table' before this one"},
        {"[entity]\nparent = lamp\n[entity]\nname = lamp\n", "line 2: no entity named 'lamp' before this one"},
        {"[entity]\nname = lamp\nparent = lamp\n", "line 3: no entity named 'lamp' before this one"},
        {"[entity]\nname = a\n[entity]\nname = a\n", "line 4: a second entity named 'a'"},
        {"[entity]\nscale = 1 2\n", "line 2: scale wants one number or x y z"},
        {"[entity]\nposition = 1 2\n", "line 2: position wants x y z"},
        {"[entity]\nlight = area\n", "line 2: light wants point or spot"},
        {"[entity]\ncone = 40 10\n", "line 2: cone wants inner and outer angles, 0 <= inner <= outer < 90"},
        {"[entity]\ncone = 10 90\n", "line 2: cone wants inner and outer angles, 0 <= inner <= outer < 90"},
        {"[entity]\nshadow = yes\n", "line 2: shadow wants true or false"},
        {"[scene]\ncamera = 0 1 2\n", "line 2: camera wants x y z yaw pitch"},
        {"[scene]\nsun = 0 0 0\n", "line 2: sun wants a direction x y z"},
        {"[scene]\nsun_intensity = -1\n", "line 2: sun_intensity wants a number, 0 or more"},
        {"[entity]\nname =\n", "line 2: name too long or empty"},
        {"[scene]\nlevel =\n", "line 2: path too long or empty"},
        {"[scene]\ncharacter = fox.glb\nspawn = 1 2\n", "line 3: spawn wants x y z, or x y z heading"},
        {"[scene]\ncharacter = fox.glb\ncharacter_height = 0\n", "line 3: character_height wants a number above 0"},
        {"[scene]\ncharacter = fox.glb\nplay = yes\n", "line 3: play wants true or false"},
        {"[scene]\nlevel = a.glb\nplay = true\n", "line 3: play, spawn, character_height and npcs need a character"},
        {"[scene]\nlevel = a.glb\nnpcs = 2\n", "line 3: play, spawn, character_height and npcs need a character"},
        {"[scene]\ncharacter = fox.glb\nnpcs = 65\n", "line 3: npcs wants a whole number, 0 to 64"},
        {"[scene]\ncharacter = fox.glb\nnpcs = 1.5\n", "line 3: npcs wants a whole number, 0 to 64"},
    };
    /* Play mode in a scene: a level and a character are enough, without
     * entities. */
    ok = scene_desc_parse("[scene]\nlevel = playground/level.glb\ncharacter = ../models/Fox.glb\n"
                          "spawn = 1 0.5 -2 90\ncharacter_height = 0.6\nplay = true\nnpcs = 4\n",
                          &d, error, sizeof(error));
    check(ok, "scene: play mode, no entities", 0, 1);
    if (ok) {
        check(strcmp(d.level, "playground/level.glb") == 0 && strcmp(d.character, "../models/Fox.glb") == 0,
              "scene: level and character paths", 0, 0);
        check(d.has_spawn && d.spawn.x == 1.0f && d.spawn.y == 0.5f && d.spawn.z == -2.0f && d.spawn_heading == 90.0f,
              "scene: spawn", d.spawn_heading, 90);
        check_near("scene: character height", d.character_height, 0.6f);
        check(d.play && d.count == 0, "scene: play, no entities", (float)d.count, 0);
        check(d.npcs == 4, "scene: npcs", (float)d.npcs, 4);
        scene_desc_free(&d);
    }
    ok = scene_desc_parse("[scene]\ncharacter = fox.glb\nspawn = 1 2 3\n[entity]\n", &d, error, sizeof(error));
    check(ok && d.spawn_heading == 0.0f && d.character_height == 0.0f && !d.play && !d.level[0] && d.npcs == 0,
          "scene: spawn without heading, defaults", d.spawn_heading, 0);
    if (ok) scene_desc_free(&d);
    /* Paths from a scene file: relative to its folder, "folder/.." folded. */
    static const struct { const char *scene, *path, *want; } paths[] = {
        {"scenes/a.scene", "b.glb", "scenes/b.glb"},
        {"scenes/a.scene", "../models/Fox.glb", "models/Fox.glb"},
        {"scenes/playground.scene", "../assets/models/Fox.glb", "assets/models/Fox.glb"}, /* in the APK */
        {"x/scenes/a.scene", "../../models/Fox.glb", "models/Fox.glb"},
        {"a.scene", "../models/Fox.glb", "../models/Fox.glb"},
        {"scenes/a.scene", "../../m.glb", "../m.glb"},
        {"../a.scene", "../m.glb", "../../m.glb"},
        {"scenes/a.scene", "/abs/m.glb", "/abs/m.glb"},
        {"/x/scenes/a.scene", "../m.glb", "/x/m.glb"},
        {"scenes/a.scene", "p/../q/m.glb", "scenes/q/m.glb"},
    };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i) {
        char out[256];
        scene_resolve_path(paths[i].scene, paths[i].path, out, sizeof(out));
        bool right = strcmp(out, paths[i].want) == 0;
        if (!right) printf("  path %zu: \"%s\", want \"%s\"\n", i, out, paths[i].want);
        check(right, "scene: resolved path", (float)i, (float)i);
    }
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        bool parsed = scene_desc_parse(bad[i].text, &d, error, sizeof(error));
        bool right = !parsed && strcmp(error, bad[i].error) == 0;
        if (!right) printf("  scene error %zu: \"%s\", want \"%s\"\n", i, parsed ? "(parsed)" : error, bad[i].error);
        check(right, "scene: error and line", (float)i, (float)i);
        check(d.entities == NULL, "scene: nothing to free after an error", 0, 0);
        if (parsed) scene_desc_free(&d);
    }
}

/* The menu's layout and taps; the gyroscope's axes. */
/* The scene editor: picking rays, dragging into a parent's space, and saving
 * the moved entities into the file's text. */
static void test_scene_edit(void) {
    /* A camera looking down -Z: the middle pixel looks straight ahead, the
     * top edge's middle up by half the field of view, the right edge's out
     * by atan(tan(half fov) x aspect). */
    Vec3 forward = vec3(0.0f, 0.0f, -1.0f);
    float fov = vm_radians(60.0f);
    Vec3 d = scene_edit_pixel_ray(forward, fov, 400.0f, 300.0f, 800.0f, 600.0f);
    check_near("edit: middle ray z", d.z, -1.0f);
    d = scene_edit_pixel_ray(forward, fov, 400.0f, 0.0f, 800.0f, 600.0f);
    check_near("edit: top ray angle", atan2f(d.y, -d.z), vm_radians(30.0f));
    d = scene_edit_pixel_ray(forward, fov, 800.0f, 300.0f, 800.0f, 600.0f);
    check_near("edit: right ray angle", atan2f(d.x, -d.z), atanf(tanf(vm_radians(30.0f)) * 800.0f / 600.0f));
    /* Projecting a point on a pixel's ray gives that pixel back, from a
     * camera turned and tilted. */
    Vec3 eye = vec3(1.0f, 2.0f, 3.0f), f = vec3_normalize(vec3(0.3f, -0.4f, -1.0f));
    d = scene_edit_pixel_ray(f, fov, 123.0f, 456.0f, 800.0f, 600.0f);
    float px = 0.0f, py = 0.0f;
    bool in_front = scene_edit_project(eye, f, fov, 800.0f, 600.0f, vec3_add(eye, vec3_scale(d, 7.0f)), &px, &py);
    check(in_front, "edit: projected in front", 0, 0);
    check(fabsf(px - 123.0f) < 0.01f && fabsf(py - 456.0f) < 0.01f, "edit: project undoes the ray", px, 123.0f);
    check(!scene_edit_project(eye, f, fov, 800.0f, 600.0f, vec3_sub(eye, f), &px, &py), "edit: behind", 0, 0);

    /* A unit box moved to x = 5 and turned 90 degrees, made 2 long along
     * its own x (so 2 deep along the world's z once turned). */
    Mat4 world = mat4_mul(mat4_translate(vec3(5.0f, 0.0f, 0.0f)), mat4_rotate(vec3(0.0f, 1.0f, 0.0f), VM_PI / 2));
    Vec3 lo = vec3(-1.0f, -0.5f, -0.5f), hi = vec3(1.0f, 0.5f, 0.5f);
    check_near("edit: box hit from the side", scene_edit_ray_box(vec3(0, 0, 0), vec3(1, 0, 0), world, lo, hi), 4.5f);
    check_near("edit: box hit along its length",
               scene_edit_ray_box(vec3(5, 0, 10), vec3(0, 0, -1), world, lo, hi), 9.0f);
    check(scene_edit_ray_box(vec3(0, 0, 0), vec3(0, 0, -1), world, lo, hi) < 0.0f, "edit: box missed", 0, 0);
    check(scene_edit_ray_box(vec3(8, 0, 0), vec3(1, 0, 0), world, lo, hi) < 0.0f, "edit: box behind", 0, 0);
    check_near("edit: box from inside", scene_edit_ray_box(vec3(5, 0, 0), vec3(1, 0, 0), world, lo, hi), 0.0f);
    check_near("edit: sphere", scene_edit_ray_sphere(vec3(0, 0, 0), vec3(0, 1, 0), vec3(0, 3, 0), 0.5f), 2.5f);
    check(scene_edit_ray_sphere(vec3(0, 0, 0), vec3(1, 0, 0), vec3(0, 3, 0), 0.5f) < 0.0f, "edit: sphere missed",
          0, 0);
    check_near("edit: sphere from inside", scene_edit_ray_sphere(vec3(0, 3, 0), vec3(1, 0, 0), vec3(0, 3, 0), 0.5f),
               0.0f);
    check_near("edit: plane", scene_edit_ray_plane(vec3(0, 5, 0), vec3(0, -1, 0), vec3(9, 1, 9), vec3(0, 1, 0)),
               4.0f);

    /* Dragging a child: a world position goes back through its parent's
     * matrix, turned, scaled and moved. */
    SceneDesc desc;
    char error[256];
    const char* text = "# a test scene\n"
                       "[scene]\nsun = 0 1 0\n"
                       "\n[entity]\nname = table\nmodel = t.glb   # the table\nposition = 1 0 0   # here\n"
                       "rotation = 90 0 0\nscale = 2\n"
                       "\n[entity]\nname = cup\nparent = table\nscale = 0.5\n"
                       "\n[entity]\nlight = point\n";
    bool ok = scene_desc_parse(text, &desc, error, sizeof(error));
    check(ok, "edit: scene parses", 0, 0);
    if (!ok) return;
    entity_update_transforms(&desc, 0.0f);
    Vec3 target = vec3(1.0f, 0.5f, -2.0f);
    desc.entities[1].position = scene_edit_to_parent(&desc, 1, target);
    entity_update_transforms(&desc, 0.0f);
    const Mat4* w = &desc.entities[1].world;
    Vec3 got = vec3(MAT4_AT(*w, 0, 3), MAT4_AT(*w, 1, 3), MAT4_AT(*w, 2, 3));
    check(vec3_length(vec3_sub(got, target)) < 1e-5f, "edit: child dragged to the point", got.x, target.x);
    check(vec3_length(vec3_sub(scene_edit_to_parent(&desc, 0, target), target)) < 1e-6f,
          "edit: a root's position is the world's", 0, 0);

    /* Saving: nothing moved, nothing changes. */
    entity_update_transforms(&desc, 0.0f);
    desc.entities[1].position = vec3(0.0f, 0.0f, 0.0f);
    uint32_t changed = 99;
    char* saved = scene_edit_text(text, &desc, &changed);
    check(saved && strcmp(saved, text) == 0 && changed == 0, "edit: unchanged text", (float)changed, 0);
    free(saved);
    /* The table moved and turned: its lines get the new numbers, comments
     * where they were; the cup and the light get lines they didn't have,
     * after the cup's parent line and the light's [entity] line. */
    desc.entities[0].position = vec3(1.5f, 0.25f, -0.0000001f);
    desc.entities[0].rotation = vec3(-45.123f, 0.0f, 0.0f);
    desc.entities[1].position = vec3(0.0f, 0.75f, 0.0f);
    desc.entities[2].rotation = vec3(30.0f, -10.0f, 0.0f);
    saved = scene_edit_text(text, &desc, &changed);
    const char* want = "# a test scene\n"
                       "[scene]\nsun = 0 1 0\n"
                       "\n[entity]\nname = table\nmodel = t.glb   # the table\nposition = 1.5 0.25 0 # here\n"
                       "rotation = -45.12 0 0\nscale = 2\n"
                       "\n[entity]\nname = cup\nparent = table\nposition = 0 0.75 0\nscale = 0.5\n"
                       "\n[entity]\nrotation = 30 -10 0\nlight = point\n";
    bool right = saved && strcmp(saved, want) == 0;
    if (!right) printf("  saved:\n%s\n", saved ? saved : "(null)");
    check(right && changed == 3, "edit: saved text", (float)changed, 3);
    /* Saving that again changes nothing, and it reads back as the edits. */
    if (saved) {
        char* again = scene_edit_text(saved, &desc, &changed);
        check(again && strcmp(again, saved) == 0 && changed == 0, "edit: saving twice", (float)changed, 0);
        free(again);
        SceneDesc back;
        ok = scene_desc_parse(saved, &back, error, sizeof(error));
        check(ok && back.count == 3 && back.entities[1].position.y == 0.75f && back.entities[2].rotation.y == -10.0f,
              "edit: saved text reads back", ok ? back.entities[1].position.y : -1.0f, 0.75f);
        if (ok) scene_desc_free(&back);
    }
    free(saved);
    /* Windows newlines stay Windows newlines; a last line with none gets one
     * before what's added after it. */
    const char* crlf = "[entity]\r\nname = a\r\n";
    SceneDesc one;
    if (scene_desc_parse(crlf, &one, error, sizeof(error))) {
        one.entities[0].position = vec3(1.0f, 2.0f, 3.0f);
        saved = scene_edit_text(crlf, &one, NULL);
        check(saved && strcmp(saved, "[entity]\r\nname = a\r\nposition = 1 2 3\r\n") == 0, "edit: CRLF", 0, 0);
        free(saved);
        saved = scene_edit_text("[entity]\nname = a", &one, NULL);
        check(saved && strcmp(saved, "[entity]\nname = a\nposition = 1 2 3\n") == 0, "edit: no last newline", 0, 0);
        free(saved);
        scene_desc_free(&one);
    } else {
        check(false, "edit: CRLF scene parses", 0, 0);
    }
    /* A shorter value keeps its comment in the same column. */
    const char* aligned = "[entity]\nposition = 10.5 20.5 30.5   # far\n";
    if (scene_desc_parse(aligned, &one, error, sizeof(error))) {
        one.entities[0].position = vec3(1.0f, 2.0f, 3.0f);
        saved = scene_edit_text(aligned, &one, NULL);
        check(saved && strcmp(saved, "[entity]\nposition = 1 2 3            # far\n") == 0, "edit: comment column",
              0, 0);
        free(saved);
        scene_desc_free(&one);
    }
    /* The file changed under the editor (an entity more, or a mistake): not
     * saved. */
    check(scene_edit_text("[entity]\n[entity]\n[entity]\n[entity]\n", &desc, NULL) == NULL, "edit: count changed",
          0, 0);
    check(scene_edit_text("[entity]\nwhat\n", &desc, NULL) == NULL, "edit: file broken", 0, 0);
    scene_desc_free(&desc);
}

/* The editor's add, copy and delete, its names and paths, and saving them. */
static void test_scene_edit_structure(void) {
    check_near("edit: snap", scene_edit_snap(0.37f, 0.25f), 0.25f);
    check_near("edit: snap up", scene_edit_snap(-0.38f, 0.25f), -0.5f);
    check_near("edit: no grid", scene_edit_snap(0.37f, 0.0f), 0.37f);

    char out[256];
    bool ok = scene_edit_relative_path("scenes/chess.scene", "assets/models/Fox.glb", out, sizeof(out));
    check(ok && strcmp(out, "../assets/models/Fox.glb") == 0, "edit: path up and down", 0, 0);
    ok = scene_edit_relative_path("scenes/chess.scene", "scenes/chess/rook.glb", out, sizeof(out));
    check(ok && strcmp(out, "chess/rook.glb") == 0, "edit: path in the scene's folder", 0, 0);
    ok = scene_edit_relative_path("a.scene", "./m/x.glb", out, sizeof(out));
    check(ok && strcmp(out, "m/x.glb") == 0, "edit: path from the working folder", 0, 0);
    ok = scene_edit_relative_path("/home/u/s/a.scene", "/home/u/m/x.glb", out, sizeof(out));
    check(ok && strcmp(out, "../m/x.glb") == 0, "edit: absolute paths", 0, 0);
    ok = scene_edit_relative_path("s/a.scene", "/models/x.glb", out, sizeof(out));
    check(ok && strcmp(out, "/models/x.glb") == 0, "edit: absolute model", 0, 0);
    check(!scene_edit_relative_path("/s/a.scene", "m/x.glb", out, sizeof(out)), "edit: relative from absolute", 0, 0);
    check(!scene_edit_relative_path("../s/a.scene", "m/x.glb", out, sizeof(out)), "edit: out of a ..", 0, 0);
    ok = scene_edit_relative_path("s/t/../a.scene", "s/x/../m.glb", out, sizeof(out));
    check(ok && strcmp(out, "m.glb") == 0, "edit: folded ..", 0, 0);
    /* What the scene resolves it to is where the model is. */
    char resolved[256];
    scene_edit_relative_path("scenes/sub/a.scene", "assets/m.glb", out, sizeof(out));
    scene_resolve_path("scenes/sub/a.scene", out, resolved, sizeof(resolved));
    check(strcmp(resolved, "assets/m.glb") == 0, "edit: path resolves back", 0, 0);

    SceneDesc desc;
    char error[256];
    const char* text = "[scene]\nfloor = true\n"
                       "\n[entity]\nname = table\nmodel = t.glb\n"
                       "\n# the cup, on the table\n[entity]\nname = cup\nparent = table\nposition = 0 1 0\n"
                       "\n[entity]\nname = spoon\nparent = cup\n"
                       "\n[entity]\nname = lamp\nlight = spot\ncone = 10 20\nintensity = 5\nshadow = false\n";
    ok = scene_desc_parse(text, &desc, error, sizeof(error));
    check(ok && desc.file_count == 4 && desc.entities[3].source == 3, "edit: sources", 0, 0);
    if (!ok) return;

    /* Names: free, taken, a copy's copy, what the file can't hold. */
    scene_edit_unique_name(&desc, "chair", out, sizeof(out));
    check(strcmp(out, "chair") == 0, "edit: free name", 0, 0);
    scene_edit_unique_name(&desc, "cup", out, sizeof(out));
    check(strcmp(out, "cup_2") == 0, "edit: taken name", 0, 0);
    scene_edit_unique_name(&desc, "cup_7", out, sizeof(out));
    check(strcmp(out, "cup_2") == 0, "edit: a copy's number dropped", 0, 0);
    scene_edit_unique_name(&desc, "my lamp#x", out, sizeof(out));
    check(strcmp(out, "my_lamp_x") == 0, "edit: name cleaned", 0, 0);

    /* Copying the cup copies the spoon in it, placed in the copy. */
    int32_t copy = scene_edit_duplicate(&desc, 1);
    check(copy == 4 && desc.count == 6, "edit: copied with its child", (float)desc.count, 6);
    if (desc.count == 6) {
        check(strcmp(desc.entities[4].name, "cup_2") == 0 && desc.entities[4].parent == 0 &&
                  desc.entities[4].source == -1,
              "edit: the copy", 0, 0);
        check(strcmp(desc.entities[5].name, "spoon_2") == 0 && desc.entities[5].parent == 4,
              "edit: the copy's child in the copy", (float)desc.entities[5].parent, 4);
    }
    desc.entities[4].position = vec3(0.5f, 1.0f, 0.0f);
    desc.entities[4].scale = vec3(2.0f, 2.0f, 2.0f);
    desc.entities[0].scale = vec3(1.0f, 3.0f, 1.0f);

    /* Saving: the table gets a scale line, the copies come at the end. */
    uint32_t changed = 0;
    char* saved = scene_edit_text(text, &desc, &changed);
    const char* want = "[scene]\nfloor = true\n"
                       "\n[entity]\nname = table\nmodel = t.glb\nscale = 1 3 1\n"
                       "\n# the cup, on the table\n[entity]\nname = cup\nparent = table\nposition = 0 1 0\n"
                       "\n[entity]\nname = spoon\nparent = cup\n"
                       "\n[entity]\nname = lamp\nlight = spot\ncone = 10 20\nintensity = 5\nshadow = false\n"
                       "\n[entity]\nname = cup_2\nparent = table\nposition = 0.5 1 0\nscale = 2\n"
                       "\n[entity]\nname = spoon_2\nparent = cup_2\nposition = 0 0 0\n";
    bool right = saved && strcmp(saved, want) == 0;
    if (!right) printf("  saved:\n%s\n", saved ? saved : "(null)");
    check(right && changed == 3, "edit: saved copies", (float)changed, 3);
    /* After the save, the file is the list: saving again changes nothing. */
    scene_edit_saved(&desc);
    if (saved) {
        char* again = scene_edit_text(saved, &desc, &changed);
        check(again && strcmp(again, saved) == 0 && changed == 0, "edit: copies saved twice", (float)changed, 0);
        free(again);
    }

    /* Deleting the first cup takes the spoon and the comment above it; the
     * copies stay, their parent index moved. */
    int32_t remap[ENTITIES_MAX];
    uint32_t removed = scene_edit_delete(&desc, 1, remap);
    check(removed == 2 && desc.count == 4, "edit: deleted with its child", (float)removed, 2);
    check(remap[0] == 0 && remap[1] == -1 && remap[2] == -1 && remap[3] == 1 && remap[4] == 2 && remap[5] == 3,
          "edit: remap", (float)remap[4], 2);
    check(desc.entities[3].parent == 2 && desc.entities[2].parent == 0, "edit: parents moved",
          (float)desc.entities[3].parent, 2);
    char* deleted = saved ? scene_edit_text(saved, &desc, &changed) : NULL;
    want = "[scene]\nfloor = true\n"
           "\n[entity]\nname = table\nmodel = t.glb\nscale = 1 3 1\n"
           "\n[entity]\nname = lamp\nlight = spot\ncone = 10 20\nintensity = 5\nshadow = false\n"
           "\n[entity]\nname = cup_2\nparent = table\nposition = 0.5 1 0\nscale = 2\n"
           "\n[entity]\nname = spoon_2\nparent = cup_2\nposition = 0 0 0\n";
    right = deleted && strcmp(deleted, want) == 0;
    if (!right) printf("  deleted:\n%s\n", deleted ? deleted : "(null)");
    check(right && changed == 2, "edit: saved deletion", (float)changed, 2);
    /* What it wrote reads back as the list. */
    SceneDesc back;
    ok = deleted && scene_desc_parse(deleted, &back, error, sizeof(error));
    check(ok && back.count == 4 && back.entities[3].parent == 2 && back.entities[2].scale.x == 2.0f,
          "edit: deletion reads back", ok ? (float)back.count : -1.0f, 4);
    if (ok) scene_desc_free(&back);
    free(deleted);
    scene_edit_saved(&desc);

    /* A light copied is written whole. */
    copy = scene_edit_duplicate(&desc, 1);
    saved = copy >= 0 ? scene_edit_text(want, &desc, NULL) : NULL;
    ok = saved && scene_desc_parse(saved, &back, error, sizeof(error));
    if (ok) {
        const Light* l = &back.entities[4].light;
        check(back.entities[4].has_light && l->type == LIGHT_SPOT && fabsf(l->intensity - 5.0f) < 1e-6f &&
                  l->no_shadow && fabsf(l->outer_cone - vm_radians(20.0f)) < 1e-5f,
              "edit: light copied", l->intensity, 5);
        scene_desc_free(&back);
    } else {
        check(false, "edit: light copy reads", 0, 0);
    }
    free(saved);
    /* Out of order (an added entity before one from the file): refused. */
    Entity moved = desc.entities[4];
    desc.entities[4] = desc.entities[3];
    desc.entities[3] = moved;
    check(scene_edit_text(want, &desc, NULL) == NULL, "edit: added before the file's", 0, 0);
    scene_desc_free(&desc);
}

/* A box from lo to hi, its six faces facing out. */
static void level_box(Vec3 lo, Vec3 hi) {
    level_quad(vec3(lo.x, hi.y, lo.z), vec3(lo.x, hi.y, hi.z), vec3(hi.x, hi.y, hi.z), vec3(hi.x, hi.y, lo.z)); /* top */
    level_quad(vec3(lo.x, lo.y, lo.z), vec3(hi.x, lo.y, lo.z), vec3(hi.x, lo.y, hi.z), vec3(lo.x, lo.y, hi.z)); /* bottom */
    level_quad(vec3(lo.x, lo.y, lo.z), vec3(lo.x, lo.y, hi.z), vec3(lo.x, hi.y, hi.z), vec3(lo.x, hi.y, lo.z)); /* -X */
    level_quad(vec3(hi.x, lo.y, lo.z), vec3(hi.x, hi.y, lo.z), vec3(hi.x, hi.y, hi.z), vec3(hi.x, lo.y, hi.z)); /* +X */
    level_quad(vec3(lo.x, lo.y, lo.z), vec3(lo.x, hi.y, lo.z), vec3(hi.x, hi.y, lo.z), vec3(hi.x, lo.y, lo.z)); /* -Z */
    level_quad(vec3(lo.x, lo.y, hi.z), vec3(hi.x, lo.y, hi.z), vec3(hi.x, hi.y, hi.z), vec3(lo.x, hi.y, hi.z)); /* +Z */
}

/* Navigation (navigation.c): a floor from -6 to 6 with a wall across x = 0
 * (from z = -6 to 3: the way round is the gap from 3 to 6), a step 0.2
 * high and a block 0.6 high beside it, a closed room, a bridge, a pen of
 * thin kerbs and a steep ramp. */
static void test_navigation(void) {
    s_level_vertices = s_level_index_count = 0;
    level_quad(vec3(-6, 0, -6), vec3(-6, 0, 6), vec3(6, 0, 6), vec3(6, 0, -6));
    level_box(vec3(-0.1f, 0, -6), vec3(0.1f, 2, 3));            /* the wall */
    level_box(vec3(2, 0, -5), vec3(3, 0.2f, -4));               /* a step */
    level_box(vec3(4, 0, -5), vec3(5, 0.6f, -4));               /* too high a step */
    level_box(vec3(-5, 0, -5), vec3(-4.9f, 2, -2));             /* a closed room: four walls and a roof */
    level_box(vec3(-2.1f, 0, -5), vec3(-2, 2, -2));
    level_box(vec3(-5, 0, -5.1f), vec3(-2, 2, -5));
    level_box(vec3(-5, 0, -2), vec3(-2, 2, -1.9f));
    level_box(vec3(-5, 2, -5.1f), vec3(-2, 2.1f, -1.9f));
    level_box(vec3(2, 1.9f, 1), vec3(5, 2, 2));                 /* a bridge, high over the floor */
    /* A pen of kerbs taller than a step, too thin for the rays down to
     * meet (between the columns' middles) and below the knee-high rays. */
    level_box(vec3(0.98f, 0, 4), vec3(1.02f, 0.35f, 5));
    level_box(vec3(1.98f, 0, 4), vec3(2.02f, 0.35f, 5));
    level_box(vec3(1, 0, 3.98f), vec3(2, 0.35f, 4.02f));
    level_box(vec3(1, 0, 4.98f), vec3(2, 0.35f, 5.02f));
    /* A ramp too steep to stand on (1.2 up for 1 along), though not so
     * steep that the knee-high rays meet it. */
    level_quad(vec3(-5.8f, 0, 3.5f), vec3(-5.8f, 0, 5.5f), vec3(-4.8f, 1.2f, 5.5f), vec3(-4.8f, 1.2f, 3.5f));
    CollisionMesh mesh;
    check(collision_mesh_build(&mesh, s_level_positions, s_level_indices, s_level_index_count), "nav: level", 0, 0);
    CharacterShape shape = {.radius = 0.25f, .height = 1.0f, .step_height = 0.3f, .max_slope = 0.7f};
    NavGrid g;
    bool ok = nav_grid_build(&g, &mesh, &shape, 0.25f);
    check(ok && g.node_count > 1000, "nav: grid", (float)g.node_count, 1000);
    if (!ok) {
        collision_mesh_free(&mesh);
        return;
    }
    /* Nothing walkable within the radius of the wall. */
    bool clear = true;
    for (uint32_t n = 0; n < g.node_count; ++n) {
        Vec3 p = g.positions[n];
        if (p.y < 0.5f && p.z < 3.0f && fabsf(p.x) - 0.1f < shape.radius - 1e-3f) clear = false;
    }
    check(clear, "nav: kept off the wall", 0, 0);
    /* Every link: to the neighbouring column that way, going both ways, on
     * one island, and a diagonal only beside its two straight links. */
    bool consistent = true;
    for (uint32_t n = 0; n < g.node_count && consistent; ++n) {
        for (int d = 0; d < NAV_DIRECTIONS; ++d) {
            int32_t m = g.links[n][d];
            if (m < 0) continue;
            Vec3 step = vec3_sub(g.positions[m], g.positions[n]);
            consistent = consistent && fabsf(step.x - (float)nav_direction_x[d] * g.cell) < 1e-3f &&
                         fabsf(step.z - (float)nav_direction_z[d] * g.cell) < 1e-3f &&
                         g.links[m][(d + 4) % NAV_DIRECTIONS] == (int32_t)n && g.component[m] == g.component[n] &&
                         ((d & 1) == 0 || (g.links[n][d - 1] >= 0 && g.links[n][(d + 1) % NAV_DIRECTIONS] >= 0));
        }
    }
    check(consistent, "nav: links consistent", 0, 0);
    /* Nothing stands on the steep ramp (the floor under its high end does). */
    bool off_ramp = true;
    for (uint32_t n = 0; n < g.node_count; ++n) {
        Vec3 p = g.positions[n];
        if (p.x > -5.8f && p.x < -4.8f && p.z > 3.5f && p.z < 5.5f && p.y > 0.01f) off_ramp = false;
    }
    check(off_ramp, "nav: not on the steep ramp", 0, 0);
    /* The bridge's column has two floors: the bridge and the ground. */
    int32_t on_bridge = nav_node_at(&g, vec3(3.6f, 2.5f, 1.6f), 0.3f);
    int32_t under = nav_node_at(&g, vec3(3.6f, 0.5f, 1.6f), 0.3f);
    check(on_bridge >= 0 && under >= 0 && fabsf(g.positions[on_bridge].y - 2.0f) < 1e-3f &&
              fabsf(g.positions[under].y) < 1e-3f,
          "nav: two floors in a column", on_bridge >= 0 ? g.positions[on_bridge].y : -1.0f, 2.0f);
    /* Linked: the low step to the floor; not: the high one, the bridge, the room. */
    int32_t left = nav_node_at(&g, vec3(-3.4f, 0.5f, 2.4f), 0.3f), right = nav_node_at(&g, vec3(3.4f, 0.5f, -2.4f), 0.3f);
    int32_t step = nav_node_at(&g, vec3(2.6f, 0.5f, -4.6f), 0.3f), high = nav_node_at(&g, vec3(4.6f, 1.0f, -4.6f), 0.3f);
    int32_t room = nav_node_at(&g, vec3(-3.4f, 0.5f, -3.4f), 0.3f);
    check(left >= 0 && right >= 0 && step >= 0 && high >= 0 && room >= 0 && on_bridge >= 0, "nav: nodes found", 0, 0);
    if (left >= 0 && right >= 0 && step >= 0 && high >= 0 && room >= 0 && on_bridge >= 0) {
        check(g.component[left] == g.component[right] && g.component[step] == g.component[right],
              "nav: the floor and the low step are one island", 0, 0);
        check(g.component[high] != g.component[right], "nav: the high step is another", 0, 0);
        check(g.component[room] != g.component[right], "nav: the closed room is another", 0, 0);
        check(g.component[on_bridge] != g.component[right], "nav: the bridge is another", 0, 0);
        int32_t pen = nav_node_at(&g, vec3(1.375f, 0.5f, 4.375f), 0.3f);
        int32_t by_pen = nav_node_at(&g, vec3(0.625f, 0.5f, 4.375f), 0.3f);
        check(pen >= 0 && by_pen >= 0 && g.component[pen] != g.component[right] &&
                  g.component[by_pen] == g.component[right],
              "nav: the pen of kerbs is another", 0, 0);
        check(pen >= 0 && by_pen >= 0 && !nav_line_clear(&g, by_pen, pen, shape.step_height),
              "nav: no straight line over a kerb", 0, 0);

        /* The way from one side of the wall to the other goes through the gap. */
        int32_t path[4096];
        uint32_t count = nav_find_path(&g, left, right, path, 4096);
        check(count > 2, "nav: a path", (float)count, 3);
        float through = -INFINITY, length = 0.0f;
        for (uint32_t i = 0; i < count; ++i) {
            through = fmaxf(through, g.positions[path[i]].z);
            if (i > 0) length += vec3_length(vec3_sub(g.positions[path[i]], g.positions[path[i - 1]]));
        }
        check(through > 3.0f, "nav: through the gap", through, 3.0f);
        /* No shorter than going round the wall's end (and A* finds about that). */
        Vec3 a = g.positions[left], b = g.positions[right], corner = vec3(0.0f, 0.0f, 3.0f + shape.radius);
        float round = vec3_length(vec3_sub(corner, a)) + vec3_length(vec3_sub(b, corner));
        check(length >= round - 1e-3f && length < round * 1.12f, "nav: about the shortest", length, round);
        /* Straightened: a handful of corners, the first and last kept, and
         * each straight stretch walkable. */
        Vec3 corners[64];
        uint32_t n = nav_smooth_path(&g, path, count, shape.step_height, corners, 64);
        check(n >= 3 && n <= 5, "nav: string pulled", (float)n, 3);
        check(n >= 2 && vec3_length(vec3_sub(corners[0], a)) < 1e-6f && vec3_length(vec3_sub(corners[n - 1], b)) < 1e-6f,
              "nav: ends kept", 0, 0);
        check(!nav_line_clear(&g, left, right, shape.step_height), "nav: no straight line through the wall", 0, 0);
        int32_t near_left = nav_node_at(&g, vec3(-3.4f, 0.5f, -0.6f), 0.3f);
        check(near_left >= 0 && nav_line_clear(&g, left, near_left, shape.step_height), "nav: a clear line", 0, 0);
        check(nav_find_path(&g, left, room, path, 4096) == 0, "nav: no way into the room", 0, 0);
        check(nav_find_path(&g, left, right, path, 3) == 0, "nav: path too long for the buffer", 0, 0);
        /* Random destinations stay on the island. */
        uint32_t rng = 1234;
        bool same = true;
        for (int i = 0; i < 50; ++i) {
            int32_t r = nav_random_node(&g, g.component[left], &rng);
            same = same && r >= 0 && g.component[r] == g.component[left];
        }
        check(same, "nav: random nodes on the island", 0, 0);
        /* Nearest: off the grid (inside the wall), the nearest floor beside it. */
        int32_t near = nav_nearest_node(&g, vec3(0.0f, 0.5f, -2.0f), 0.3f, 3);
        check(near >= 0 && fabsf(g.positions[near].x) < 0.6f, "nav: nearest beside the wall",
              near >= 0 ? g.positions[near].x : 99.0f, 0);

        /* An NPC walking the path (moved straight where it's told) gets there
         * and stops to wait. */
        Npc npc;
        npc_init(&npc, &g, left, 0.0f, 1.0f, 99);
        npc.wait = 0.0f;
        NpcWorld world = {&g, shape.radius, shape.height, shape.step_height};
        bool planned = npc_plan(&npc, &world);
        check(planned && npc.path_count >= 2, "npc: planned", (float)npc.path_count, 2);
        float walked = 0.0f;
        bool arrived = false;
        for (int frame = 0; frame < 2000 && planned; ++frame) {
            float speed;
            Vec2 dir = npc_follow(&npc, &world, 1.0f / 60.0f, &speed);
            if (npc.wait > 0.0f) {
                arrived = true;
                break;
            }
            Vec3 step3 = vec3(dir.x * speed * 2.0f / 60.0f, 0.0f, dir.y * speed * 2.0f / 60.0f);
            npc.character.position = vec3_add(npc.character.position, step3);
            int32_t under_npc = nav_node_at(&g, npc.character.position, 0.3f);
            if (under_npc >= 0) npc.character.position.y = g.positions[under_npc].y;
            walked += vec3_length(step3);
        }
        check(arrived && walked > 1.0f, "npc: walked to its destination", walked, 1);
    }

    /* Avoiding: alone, the stick is the path's; head on, both turn right
     * (each its own), so they pass; overlapping, pushed apart. */
    Vec3 me = vec3(0, 0, 0), other = vec3(0, 0, -2); /* a second apart, at 1 + 1 m/s */
    Vec3 my_velocity = vec3(0, 0, -1), other_velocity = vec3(0, 0, 1);
    Vec2 forward = {0.0f, -1.0f};
    Vec2 alone = npc_avoid(me, my_velocity, forward, NULL, NULL, 0, 0.25f, 1.0f);
    check(alone.x == 0.0f && alone.y == -1.0f, "npc: alone, straight on", alone.x, 0);
    Vec2 turned = npc_avoid(me, my_velocity, forward, &other, &other_velocity, 1, 0.25f, 1.0f);
    Vec2 theirs = npc_avoid(other, other_velocity, (Vec2){0.0f, 1.0f}, &me, &my_velocity, 1, 0.25f, 1.0f);
    check(turned.x > 0.1f && theirs.x < -0.1f, "npc: head on, both turn right", turned.x, 0.1f);
    Vec3 far_away = vec3(0, 0, -30);
    Vec2 calm = npc_avoid(me, my_velocity, forward, &far_away, &other_velocity, 1, 0.25f, 1.0f);
    check(calm.x == 0.0f && calm.y == -1.0f, "npc: far away, no turn", calm.x, 0);
    Vec3 upstairs = vec3(0, 3, -1);
    Vec2 other_floor = npc_avoid(me, my_velocity, forward, &upstairs, &other_velocity, 1, 0.25f, 1.0f);
    check(other_floor.x == 0.0f, "npc: another floor ignored", other_floor.x, 0);
    Vec3 touching = vec3(0.2f, 0, 0), still = vec3(0, 0, 0);
    Vec2 apart = npc_avoid(me, still, (Vec2){0, 0}, &touching, &still, 1, 0.25f, 1.0f);
    check(apart.x < -0.1f, "npc: overlapping, pushed apart", apart.x, -0.1f);
    /* Crossing paths (the other comes from the right): it steers away from
     * where they'd meet. */
    Vec3 from_right = vec3(1, 0, -1), leftwards = vec3(-1, 0, 0);
    Vec2 crossing = npc_avoid(me, my_velocity, forward, &from_right, &leftwards, 1, 0.25f, 1.0f);
    check(crossing.x != 0.0f || crossing.y != -1.0f, "npc: crossing, steers", crossing.x, 0);

    nav_grid_free(&g);
    collision_mesh_free(&mesh);
}

/* The texel an ASTC block's endpoints and weight give, worked out the way
 * the specification says (widen, interpolate on 16 bits, keep the top 8). */
static uint32_t astc_expected(uint32_t e0, uint32_t e1, uint32_t weight, bool srgb) {
    uint32_t a = srgb ? e0 << 8 | 0x80 : e0 * 257, b = srgb ? e1 << 8 | 0x80 : e1 * 257;
    return ((a * (64 - weight) + b * weight + 32) >> 6) >> 8;
}

/* Packs a block of `mode` from its stored values, decodes it, and compares
 * every texel with what the values mean: its partition's endpoints, its
 * weight interpolated from the grid (no blue contraction: the values must
 * have each partition's second endpoint at least as bright). */
static void astc_round_trip(const char* what, uint32_t width, uint32_t height, const AstcMode* mode, uint32_t seed,
                            const uint32_t* endpoints, const uint32_t* weights, bool srgb) {
    uint8_t block[16], texels[64 * 4];
    uint32_t count = width * height, planes = mode->dual ? 2 : 1, per_partition = mode->alpha ? 8 : 6;
    astc_pack(mode, seed, endpoints, weights, block);
    bool ok = astc_decode(block, width, height, srgb, texels);
    check(ok, what, ok, 1);
    if (!ok) return;
    uint32_t mismatches = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t x = i % width, y = i / width, index[4], share[4], w[2];
        uint32_t p = astc_partition(seed, x, y, mode->partitions, count < 32);
        astc_infill(width, height, mode->grid_w, mode->grid_h, x, y, index, share);
        for (uint32_t plane = 0; plane < planes; ++plane) {
            uint32_t sum = 8;
            for (uint32_t k = 0; k < 4; ++k) {
                if (share[k]) sum += astc_weight_value(weights[index[k] * planes + plane], mode->weight_range) * share[k];
            }
            w[plane] = sum >> 4;
        }
        const uint32_t* e = endpoints + p * per_partition;
        for (uint32_t c = 0; c < 4; ++c) {
            uint32_t want = 255;
            if (c < 3 || mode->alpha) {
                want = astc_expected(astc_endpoint_value(e[2 * c], mode->endpoint_range),
                                     astc_endpoint_value(e[2 * c + 1], mode->endpoint_range),
                                     c == 3 && mode->dual ? w[1] : w[0], srgb && c < 3);
            }
            if (texels[i * 4 + c] != want) ++mismatches;
        }
    }
    check(mismatches == 0, what, (float)mismatches, 0);
}

/* ASTC: integer sequence encoding, what stored values mean (against the
 * specification's tables), the block modes the encoder uses, and blocks
 * packed then decoded. */
static void test_astc(void) {
    /* Bits: plain, trits (8 per 5) and quints (7 per 3), groups cut short. */
    check(astc_ise_bits(16, 12) == 58, "16 weights in 12", (float)astc_ise_bits(16, 12), 58);
    check(astc_ise_bits(25, 8) == 75, "25 weights in 8", (float)astc_ise_bits(25, 8), 75);
    check(astc_ise_bits(6, 80) == 38, "6 endpoints in 80", (float)astc_ise_bits(6, 80), 38);
    check(astc_ise_bits(16, 10) == 54, "16 weights in 10", (float)astc_ise_bits(16, 10), 54);
    check(astc_ise_bits(8, 48) == 45, "8 endpoints in 48", (float)astc_ise_bits(8, 48), 45);
    check(astc_ise_bits(1, 3) == 2 && astc_ise_bits(4, 3) == 7 && astc_ise_bits(2, 5) == 5, "short groups", 0, 0);

    /* Every set of trits and quints packs and unpacks to itself, and a
     * group cut short (the rest 0) leaves the bits it doesn't write 0. */
    uint32_t bad = 0, t[5], back[5];
    for (uint32_t n = 0; n < 243; ++n) {
        for (uint32_t j = 0, v = n; j < 5; ++j, v /= 3) t[j] = v % 3;
        uint32_t p = astc_trits_pack(t);
        astc_trits_unpack(p, back);
        if (p > 255 || memcmp(t, back, sizeof(t)) != 0) ++bad;
        static const uint32_t k_written[5] = {2, 4, 5, 7, 8};
        uint32_t used = 5;
        while (used > 0 && t[used - 1] == 0) --used;
        if (used > 0 && (p >> k_written[used - 1]) != 0) ++bad;
    }
    for (uint32_t n = 0; n < 125; ++n) {
        uint32_t q[3] = {n % 5, n / 5 % 5, n / 25}, qb[3];
        uint32_t p = astc_quints_pack(q);
        astc_quints_unpack(p, qb);
        if (p > 127 || memcmp(q, qb, sizeof(q)) != 0) ++bad;
        if (q[2] == 0 && (p >> 5) != 0) ++bad;
        if (q[2] == 0 && q[1] == 0 && (p >> 3) != 0) ++bad;
    }
    check(bad == 0, "trits and quints round trip", (float)bad, 0);
    /* A few entries of the specification's unpacking tables. */
    astc_trits_unpack(3, t);
    check(t[0] == 0 && t[1] == 0 && t[2] == 2 && t[3] == 0 && t[4] == 0, "trits 3", 0, 0);
    astc_trits_unpack(28, t);
    check(t[0] == 0 && t[1] == 0 && t[2] == 0 && t[3] == 2 && t[4] == 2, "trits 28", 0, 0);
    uint32_t q[3];
    astc_quints_unpack(38, q);
    check(q[0] == 4 && q[1] == 0 && q[2] == 4, "quints 38", 0, 0);
    astc_quints_unpack(5, q);
    check(q[0] == 0 && q[1] == 4 && q[2] == 0, "quints 5", 0, 0);

    /* What stored values mean (the specification's tables, in stored order). */
    static const struct {
        uint32_t range, count, values[12];
        bool endpoint;
    } k_tables[] = {
        {6, 6, {0, 64, 12, 52, 25, 39}, false},
        {10, 10, {0, 64, 7, 57, 14, 50, 21, 43, 28, 36}, false},
        {12, 12, {0, 64, 17, 47, 5, 59, 23, 41, 11, 53, 28, 36}, false},
        {3, 3, {0, 32, 64}, false},
        {8, 8, {0, 9, 18, 27, 37, 46, 55, 64}, false},
        {10, 10, {0, 255, 28, 227, 56, 199, 84, 171, 113, 142}, true},
        {12, 12, {0, 255, 69, 186, 23, 232, 92, 163, 46, 209, 116, 139}, true},
        {48, 12, {0, 255, 16, 239, 32, 223, 48, 207, 65, 190, 81, 174}, true},
        {80, 12, {0, 255, 16, 239, 32, 223, 48, 207, 64, 191, 80, 175}, true},
        {192, 12, {0, 255, 4, 251, 8, 247, 12, 243, 16, 239, 20, 235}, true},
    };
    bad = 0;
    for (uint32_t i = 0; i < ARRAY_COUNT(k_tables); ++i) {
        for (uint32_t c = 0; c < k_tables[i].count; ++c) {
            uint32_t v = k_tables[i].endpoint ? astc_endpoint_value(c, k_tables[i].range)
                                              : astc_weight_value(c, k_tables[i].range);
            if (v != k_tables[i].values[c]) ++bad;
        }
    }
    check(bad == 0, "stored values", (float)bad, 0);
    /* Every value of the trit and quint ranges the encoder's endpoints use. */
    static const uint8_t k_range48[48] = {
        0,  255, 16, 239, 32, 223, 48, 207, 65, 190, 81, 174, 97,  158, 113, 142, 5,  250, 21, 234, 38, 217, 54, 201,
        70, 185, 86, 169, 103, 152, 119, 136, 11, 244, 27, 228, 43, 212, 59, 196, 76, 179, 92, 163, 108, 147, 124, 131};
    static const uint8_t k_range80[80] = {
        0,  255, 16,  239, 32,  223, 48,  207, 64, 191, 80, 175, 96, 159, 112, 143, 3,  252, 19, 236,
        35, 220, 51,  204, 67,  188, 83,  172, 100, 155, 116, 139, 6, 249, 22, 233, 38, 217, 54, 201,
        71, 184, 87,  168, 103, 152, 119, 136, 9,  246, 25, 230, 42, 213, 58,  197, 74, 181, 90, 165,
        106, 149, 122, 133, 13, 242, 29, 226, 45, 210, 61, 194, 77, 178, 93, 162, 109, 146, 125, 130};
    bad = 0;
    for (uint32_t c = 0; c < 48; ++c) bad += astc_endpoint_value(c, 48) != k_range48[c];
    for (uint32_t c = 0; c < 80; ++c) bad += astc_endpoint_value(c, 80) != k_range80[c];
    check(bad == 0, "endpoint ranges 48 and 80", (float)bad, 0);
    check(astc_endpoint_value(43, 64) == 174 && astc_endpoint_value(1, 128) == 2 && astc_endpoint_value(200, 256) == 200,
          "plain endpoint bits repeat", (float)astc_endpoint_value(43, 64), 174);

    /* The encoder's modes, and the endpoint ranges the weights leave them. */
    AstcMode rgb4, rgba4, dual4, rgb5, rgb6, none;
    check(astc_mode_make(4, 4, 1, false, false, 12, &rgb4) && rgb4.endpoint_range == 256, "4x4 RGB", (float)rgb4.endpoint_range, 256);
    check(astc_mode_make(4, 4, 1, true, false, 10, &rgba4) && rgba4.endpoint_range == 128, "4x4 RGBA", (float)rgba4.endpoint_range, 128);
    check(astc_mode_make(4, 4, 1, true, true, 4, &dual4) && dual4.endpoint_range == 48, "4x4 two planes", (float)dual4.endpoint_range, 48);
    check(astc_mode_make(5, 5, 1, false, false, 8, &rgb5) && rgb5.endpoint_range == 64, "5x5 RGB", (float)rgb5.endpoint_range, 64);
    check(astc_mode_make(6, 6, 1, false, false, 4, &rgb6) && rgb6.endpoint_range == 80, "6x6 RGB", (float)rgb6.endpoint_range, 80);
    check(!astc_mode_make(8, 8, 1, false, false, 8, &none), "an 8x8 grid has no room for 8-step weights", 1, 0);
    uint32_t gw, gh, wr;
    bool dual;
    check(astc_block_mode_decode(dual4.header & 0x7ff, &gw, &gh, &dual, &wr) && gw == 4 && gh == 4 && dual && wr == 4,
          "a mode reads back", 0, 0);
    /* The mode numbers, from the specification's layouts: 4x4 grids are
     * B + 4 by A + 2 with the range's bits around them, 6x6 has a layout of
     * its own (and no high-precision bit). */
    check((rgb4.header & 0x7ff) == 593 && (rgb5.header & 0x7ff) == 243 && (rgb6.header & 0x7ff) == 264,
          "block mode numbers", (float)(rgb4.header & 0x7ff), 593);
    /* In 6x6's layout, B takes the bits of the high-precision and plane flags. */
    check(astc_block_mode_decode(264 | 1 << 9, &gw, &gh, &dual, &wr) && gw == 6 && gh == 7 && !dual && wr == 4 &&
              astc_block_mode_decode(264 | 1 << 10, &gw, &gh, &dual, &wr) && gh == 8 && !dual && wr == 4,
          "B over the flags", (float)wr, 4);
    check((rgb6.header >> 13) == 8 && (rgba4.header >> 13) == 12 && ((rgb5.header >> 11) & 3) == 0,
          "endpoint mode and one partition", 0, 0);

    /* Blocks packed and decoded. */
    uint32_t endpoints[8] = {10, 200, 20, 180, 30, 160, 0, 0}, weights[72];
    for (uint32_t i = 0; i < 16; ++i) weights[i] = i % 12;
    astc_round_trip("4x4 RGB block", 4, 4, &rgb4, 0, endpoints, weights, false);
    astc_round_trip("4x4 RGB block, sRGB", 4, 4, &rgb4, 0, endpoints, weights, true);
    uint8_t block[16], texels[64 * 4];
    astc_pack(&rgb4, 0, endpoints, weights, block);
    astc_decode(block, 4, 4, false, texels);
    check(texels[0] == 10 && texels[1] == 20 && texels[2] == 30 && texels[3] == 255, "weight 0 is the first endpoint",
          texels[0], 10);
    check(texels[4] == 200 && texels[5] == 180 && texels[6] == 160, "weight 64 is the second", texels[4], 200);
    astc_pack(&rgb5, 0, endpoints, weights, block);
    check(!astc_decode(block, 4, 4, false, texels), "a 5x5 grid doesn't fit a 4x4 block", 1, 0);

    /* Endpoints in falling brightness: swapped, red and green halfway to blue. */
    uint32_t falling[6] = {200, 10, 180, 20, 160, 30};
    astc_pack(&rgb4, 0, falling, weights, block);
    astc_decode(block, 4, 4, false, texels);
    check(texels[0] == 20 && texels[1] == 25 && texels[2] == 30, "blue contraction, first", texels[0], 20);
    check(texels[4] == 180 && texels[5] == 170 && texels[6] == 160, "blue contraction, second", texels[4], 180);

    /* Two planes: alpha follows its own weights. In range 48, values 0, 1,
     * 2, 3 mean 0, 255, 16, 239. */
    uint32_t rgba[8] = {2, 3, 0, 1, 0, 1, 1, 0};
    for (uint32_t i = 0; i < 16; ++i) weights[2 * i] = i % 4, weights[2 * i + 1] = 3 - i % 4;
    astc_round_trip("4x4 two-plane block", 4, 4, &dual4, 0, rgba, weights, true);
    astc_pack(&dual4, 0, rgba, weights, block);
    astc_decode(block, 4, 4, false, texels);
    check(texels[0] == 16 && texels[1] == 0 && texels[2] == 0 && texels[3] == 0, "two planes, texel 0", texels[3], 0);
    check(texels[12] == 239 && texels[13] == 255 && texels[15] == 255, "two planes, texel 3", texels[15], 255);

    /* One plane with alpha on the line, and the larger blocks. */
    uint32_t line[8] = {5, 120, 6, 110, 7, 100, 127, 64};
    for (uint32_t i = 0; i < 36; ++i) weights[i] = (i * 7) % 10;
    astc_round_trip("4x4 RGBA block", 4, 4, &rgba4, 0, line, weights, false);
    for (uint32_t i = 0; i < 36; ++i) weights[i] = (i * 5) % 8;
    uint32_t e64[6] = {3, 60, 10, 50, 20, 40};
    astc_round_trip("5x5 RGB block", 5, 5, &rgb5, 0, e64, weights, true);
    for (uint32_t i = 0; i < 36; ++i) weights[i] = (i * 3) % 4;
    uint32_t e80[6] = {2, 79, 8, 70, 30, 41}; /* stored values; 79, 70 and 41 mean brighter ones */
    astc_round_trip("6x6 RGB block", 6, 6, &rgb6, 0, e80, weights, false);

    /* Where texels take their weights from a grid smaller than the block:
     * the same grid gives each texel its own point; a 5x5 grid over a 6x6
     * block puts texel (1, 2) at (13/16, 1 + 10/16) on the grid, between
     * points 5, 6, 10 and 11 (worked out from the specification's formula). */
    uint32_t index[4], share[4];
    bad = 0;
    for (uint32_t y = 0; y < 6; ++y) {
        for (uint32_t x = 0; x < 6; ++x) {
            astc_infill(6, 6, 6, 6, x, y, index, share);
            if (index[0] != y * 6 + x || share[0] != 16) ++bad;
        }
    }
    check(bad == 0, "infill: a full grid is the texels", (float)bad, 0);
    astc_infill(6, 6, 5, 5, 1, 2, index, share);
    check(index[0] == 5 && index[1] == 6 && index[2] == 10 && index[3] == 11 && share[0] == 1 && share[1] == 5 &&
              share[2] == 2 && share[3] == 8,
          "infill: 5x5 over 6x6", (float)share[3], 8);
    astc_infill(6, 6, 5, 5, 5, 5, index, share);
    check(index[0] == 24 && share[0] == 16, "infill: the far corner", (float)index[0], 24);
    /* fx fy = 8 rounds the fourth share up: (8 + 8) >> 4 = 1 (6x6 over 8x8,
     * texel (3, 6) at (2 + 2/16, 4 + 4/16)). */
    astc_infill(8, 8, 6, 6, 3, 6, index, share);
    check(index[0] == 26 && share[0] == 11 && share[1] == 1 && share[2] == 3 && share[3] == 1,
          "infill: rounding the corner share", (float)share[3], 1);
    astc_infill(8, 8, 3, 3, 3, 4, index, share);
    check(index[0] == 3 && share[0] == 2 && share[1] == 12 && share[2] == 0 && share[3] == 2, "infill: 3x3 over 8x8",
          (float)index[0], 3);

    /* Nearest codes: the extremes, and one between (range 12 means 0, 64,
     * 17, 47, 5, 59, 23, 41, 11, 53, 28, 36: 33 is nearest 36, code 11). */
    check(astc_endpoint_code(255, 80) == 1 && astc_endpoint_code(0, 80) == 0 && astc_endpoint_code(130, 256) == 130,
          "endpoint codes", (float)astc_endpoint_code(255, 80), 1);
    check(astc_endpoint_code(140, 48) == 15 && astc_endpoint_code(200, 64) == 49, "endpoint codes between",
          (float)astc_endpoint_code(140, 48), 15);
    /* 201 is as near 199 (code 49) as 203 (code 50): the lower code. */
    check(astc_endpoint_code(201, 64) == 49, "endpoint codes: a tie", (float)astc_endpoint_code(201, 64), 49);
    check(astc_weight_code(33, 12) == 11 && astc_weight_code(64, 3) == 2 && astc_weight_code(20, 12) == 2,
          "weight codes", (float)astc_weight_code(33, 12), 11);

    /* The least-squares matrix gives back any grid from the weights it
     * spreads to the texels, and fits weights it can't give exactly no
     * worse than nudging any one point (5x5 over 6x6, 7x7 over 8x8). */
    static float decimation[64 * 64];
    static const uint32_t k_decimations[][3] = {{6, 5, 5}, {8, 7, 7}, {5, 4, 4}, {8, 6, 6}};
    bad = 0;
    for (uint32_t d = 0; d < ARRAY_COUNT(k_decimations); ++d) {
        uint32_t side = k_decimations[d][0], dw = k_decimations[d][1], dh = k_decimations[d][2];
        uint32_t tex = side * side, points = dw * dh;
        if (!astc_decimation_matrix(side, side, dw, dh, decimation)) {
            ++bad;
            continue;
        }
        float grid[64], spread[64], got[64];
        for (uint32_t pt = 0; pt < points; ++pt) grid[pt] = (float)((pt * 37 + 11) % 65);
        for (uint32_t ti = 0; ti < tex; ++ti) {
            astc_infill(side, side, dw, dh, ti % side, ti / side, index, share);
            spread[ti] = 0.0f;
            for (uint32_t k = 0; k < 4; ++k) {
                if (share[k]) spread[ti] += grid[index[k]] * (float)share[k] / 16.0f;
            }
        }
        for (uint32_t pt = 0; pt < points; ++pt) {
            got[pt] = 0.0f;
            for (uint32_t ti = 0; ti < tex; ++ti) got[pt] += decimation[pt * tex + ti] * spread[ti];
            if (fabsf(got[pt] - grid[pt]) > 1e-3f) ++bad;
        }
        /* Weights no grid gives exactly (a checkerboard): moving any point
         * of the fit makes it worse. */
        float want[64], fit[64];
        for (uint32_t ti = 0; ti < tex; ++ti) want[ti] = (float)(((ti % side) + (ti / side)) % 2 * 64);
        for (uint32_t pt = 0; pt < points; ++pt) {
            fit[pt] = 0.0f;
            for (uint32_t ti = 0; ti < tex; ++ti) fit[pt] += decimation[pt * tex + ti] * want[ti];
        }
        for (uint32_t pt = 0; pt < points; ++pt) {
            float errors[3];
            for (int nudge = -1; nudge <= 1; ++nudge) {
                float moved[64], e = 0.0f;
                memcpy(moved, fit, sizeof(moved));
                moved[pt] += (float)nudge;
                for (uint32_t ti = 0; ti < tex; ++ti) {
                    astc_infill(side, side, dw, dh, ti % side, ti / side, index, share);
                    float v = 0.0f;
                    for (uint32_t k = 0; k < 4; ++k) {
                        if (share[k]) v += moved[index[k]] * (float)share[k] / 16.0f;
                    }
                    e += (v - want[ti]) * (v - want[ti]);
                }
                errors[nudge + 1] = e;
            }
            if (errors[1] > errors[0] + 1e-2f || errors[1] > errors[2] + 1e-2f) ++bad;
        }
    }
    check(bad == 0, "decimation: least squares", (float)bad, 0);
    check(!astc_decimation_matrix(5, 5, 6, 6, decimation), "decimation: grid larger than the block", 1, 0);

    /* Partition patterns: one partition is all 0; two split a 4x4 block in
     * 437 different ways (counting a pattern with its partitions swapped
     * once; some seeds put every texel in one); a few patterns pinned (row by row, a bit per texel in
     * partition 1). */
    bad = 0;
    for (uint32_t s = 0; s < 1024; ++s) {
        for (uint32_t i = 0; i < 16; ++i) {
            if (astc_partition(s, i % 4, i / 4, 1, true) != 0 || astc_partition(s, i % 4, i / 4, 2, true) > 1 ||
                astc_partition(s, i % 4, i / 4, 4, true) > 3) {
                ++bad;
            }
        }
    }
    check(bad == 0, "partition: in range", (float)bad, 0);
    uint32_t masks[1024], distinct = 0;
    for (uint32_t s = 0; s < 1024; ++s) {
        uint32_t m = 0;
        for (uint32_t i = 0; i < 16; ++i) m |= astc_partition(s, i % 4, i / 4, 2, true) << i;
        masks[s] = m;
        bool seen = m == 0 || m == 0xFFFF;
        for (uint32_t j = 0; j < s && !seen; ++j) seen = masks[j] == m || masks[j] == (m ^ 0xFFFF);
        distinct += !seen;
    }
    check(distinct == 437, "partition: 437 different 4x4 patterns", (float)distinct, 437);
    check(masks[0] == 0 && masks[1] == 0x3376 && masks[2] == 0x1133 && masks[7] == 0x9983 && masks[50] == 0xFE80,
          "partition: pinned patterns", (float)masks[1], 0x3376);
    uint64_t second = 0, third = 0; /* a 6x6 block (not "small") with three partitions */
    for (uint32_t i = 0; i < 36; ++i) {
        uint32_t p = astc_partition(8, i % 6, i / 6, 3, false);
        second |= (uint64_t)(p == 1) << i;
        third |= (uint64_t)(p == 2) << i;
    }
    check(second == 0xFFFFC0001ull && third == 0x11DEull, "partition: three in 6x6", (float)third, 0x11DE);

    /* Modes with smaller grids and two partitions: what the endpoints get
     * after the 29-bit header (seed, shared endpoint mode). */
    AstcMode p4, p5, g6, g8, full8;
    check(astc_mode_make(4, 4, 2, false, false, 5, &p4) && p4.endpoint_range == 32, "two partitions, 4x4 grid",
          (float)p4.endpoint_range, 32);
    check(astc_mode_make(5, 5, 2, false, false, 3, &p5) && p5.endpoint_range == 24, "two partitions, 5x5 grid",
          (float)p5.endpoint_range, 24);
    check(astc_mode_make(6, 6, 1, false, false, 5, &g6) && g6.endpoint_range == 20, "6x6 grid in 5", (float)g6.endpoint_range,
          20);
    check(astc_mode_make(7, 7, 1, false, false, 3, &g8) && g8.endpoint_range == 40, "7x7 grid in 3", (float)g8.endpoint_range,
          40);
    check(astc_mode_make(8, 8, 1, false, false, 2, &full8) && full8.endpoint_range == 192, "8x8 grid in 2",
          (float)full8.endpoint_range, 192);
    check(((p4.header >> 11) & 3) == 1 && ((p4.header >> 13) & 0x3FF) == 0 && (p4.header >> 23) == 8u << 2,
          "two partitions' header", (float)(p4.header >> 23), 32);
    /* 24 endpoint values would fit range 6 after 16 trit weights, but the
     * limit is 18. */
    check(!astc_mode_make(4, 4, 3, true, false, 3, &none), "three RGBA partitions: too many endpoints", 1, 0);
    check(astc_mode_make(4, 4, 3, false, false, 3, &none) && none.endpoint_range > 0, "three RGB partitions fit", 0,
          0);

    /* Decimated grids and partitions packed and decoded. */
    for (uint32_t i = 0; i < 64; ++i) weights[i] = (i * 7 + 3) % 5;
    /* In ranges of 3 or 5 times a power of two, an odd value means a bright
     * one (the top half mirrored): these have each second endpoint brighter. */
    uint32_t mirrored[6] = {0, 1, 2, 3, 4, 5};
    astc_round_trip("6x6 block, 6x6 grid in 5", 6, 6, &g6, 0, mirrored, weights, true);
    for (uint32_t i = 0; i < 64; ++i) weights[i] = (i * 5 + 1) % 3;
    astc_round_trip("8x8 block, 7x7 grid", 8, 8, &g8, 0, mirrored, weights, false);
    AstcMode g5;
    check(astc_mode_make(5, 5, 1, false, false, 8, &g5), "5x5 grid", 0, 0);
    for (uint32_t i = 0; i < 64; ++i) weights[i] = (i * 3) % 8;
    astc_round_trip("6x6 block, 5x5 grid", 6, 6, &g5, 0, e64, weights, false);
    astc_round_trip("8x8 block, 5x5 grid", 8, 8, &g5, 0, e64, weights, true);
    uint32_t two[12] = {0, 31, 2, 29, 4, 27, 30, 31, 1, 3, 0, 5};
    for (uint32_t i = 0; i < 16; ++i) weights[i] = (i * 3 + 1) % 5;
    astc_round_trip("4x4 block, two partitions", 4, 4, &p4, 1, two, weights, false);
    astc_round_trip("4x4 block, two partitions, another seed", 4, 4, &p4, 77, two, weights, true);
    uint32_t two24[12] = {0, 23, 2, 21, 4, 19, 22, 23, 1, 3, 0, 5};
    for (uint32_t i = 0; i < 25; ++i) weights[i] = i % 3;
    astc_round_trip("6x6 block, two partitions, 5x5 grid", 6, 6, &p5, 300, two24, weights, false);
    astc_round_trip("5x5 block, two partitions", 5, 5, &p5, 1023, two24, weights, true);
    /* The two partitions really differ: seed 1's pattern (0x3376) puts
     * texel 0 in partition 0 and texel 1 in partition 1. */
    for (uint32_t i = 0; i < 16; ++i) weights[i] = 0;
    astc_pack(&p4, 1, two, weights, block);
    astc_decode(block, 4, 4, false, texels);
    check(texels[0] == astc_endpoint_value(0, 32) && texels[4] == astc_endpoint_value(30, 32), "partitions' colours",
          texels[4], astc_endpoint_value(30, 32));
    /* Partitions with different endpoint modes aren't read. */
    block[2] |= 1u << 7; /* bit 23 */
    check(!astc_decode(block, 4, 4, false, texels), "mixed endpoint modes aren't read", 1, 0);

    /* A constant-colour block: its four 16-bit channels' top bytes. */
    static const uint8_t constant[16] = {0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                         0x34, 0x12, 0x78, 0x56, 0xbc, 0x9a, 0xff, 0xff};
    check(astc_decode(constant, 6, 6, false, texels) && texels[35 * 4] == 0x12 && texels[35 * 4 + 1] == 0x56 &&
              texels[35 * 4 + 2] == 0x9a && texels[35 * 4 + 3] == 0xff,
          "constant block", texels[35 * 4], 0x12);
}

static void test_menu_and_gyro(void) {
    Menu m;
    memset(&m, 0, sizeof(m));
    menu_clear(&m);
    check(m.highlight == -1 && m.count == 0, "menu: empty", (float)m.count, 0);
    menu_add(&m, "Demo scene");
    menu_add(&m, "Fox.glb");
    menu_add(&m, "Close");
    /* A phone held sideways: 2400 x 1080. */
    MenuLayout l = menu_layout(&m, 2400.0f, 1080.0f);
    check_near("menu: row height, an eighth of the short side", l.row_height, 135.0f);
    check(l.rows == 3 && !l.more && l.per_page == 3, "menu: all rows fit", (float)l.rows, 3);
    check(l.x > 0.0f && l.x + l.width < 2400.0f, "menu: on screen", l.x, 0);
    check_near("menu: centred across", l.x + 0.5f * l.width, 1200.0f);
    check(fabsf(l.y + 1.5f * l.row_height - 540.0f) <= 1.0f, "menu: centred down", l.y, 540.0f - 1.5f * l.row_height);
    check(l.width >= 0.4f * 2400.0f, "menu: wide enough to hit", l.width, 960);
    check(l.scale >= 1.0f && 7.0f * l.scale < l.row_height, "menu: text fits its row", l.scale, 1);
    float cx = l.x + 0.5f * l.width;
    check(menu_hit(&m, &l, cx, l.y + 0.5f * l.row_height) == 0, "menu: first row", 0, 0);
    check(menu_hit(&m, &l, cx, l.y + 1.5f * l.row_height) == 1, "menu: second row", 1, 1);
    check(menu_hit(&m, &l, cx, l.y + 2.99f * l.row_height) == 2, "menu: last row's bottom", 2, 2);
    check(menu_hit(&m, &l, cx, l.y + 3.01f * l.row_height) == MENU_OUTSIDE, "menu: below", 0, 0);
    check(menu_hit(&m, &l, cx, l.y - 1.0f) == MENU_OUTSIDE, "menu: above", 0, 0);
    check(menu_hit(&m, &l, l.x - 1.0f, l.y + 10.0f) == MENU_OUTSIDE, "menu: left", 0, 0);
    check(menu_hit(&m, &l, l.x + l.width + 1.0f, l.y + 10.0f) == MENU_OUTSIDE, "menu: right", 0, 0);

    /* More than fit: pages, the last row turning them. */
    menu_clear(&m);
    char name[32];
    for (int i = 0; i < 20; ++i) {
        snprintf(name, sizeof(name), "Model %d", i);
        menu_add(&m, name);
    }
    l = menu_layout(&m, 2400.0f, 1080.0f);
    check(l.more && l.rows == 7 && l.per_page == 6, "menu: a page and a more row", (float)l.rows, 7);
    check(l.y >= 0.0f && l.y + (float)l.rows * l.row_height <= 1080.0f, "menu: the page fits", l.y, 0);
    float last = l.y + ((float)l.rows - 0.5f) * l.row_height;
    check(menu_hit(&m, &l, cx, last) == MENU_MORE, "menu: more row", 0, 0);
    check(menu_hit(&m, &l, cx, last + l.row_height) == MENU_OUTSIDE, "menu: below a full page", 0, 0);
    menu_next_page(&m, &l);
    check(m.first == 6 && menu_hit(&m, &l, cx, l.y + 0.5f * l.row_height) == 6, "menu: second page", (float)m.first, 6);
    menu_next_page(&m, &l);
    menu_next_page(&m, &l);
    check(m.first == 18, "menu: last page", (float)m.first, 18);
    check(menu_hit(&m, &l, cx, l.y + 2.5f * l.row_height) == MENU_OUTSIDE, "menu: past the last item", 0, 0);
    menu_next_page(&m, &l);
    check(m.first == 0, "menu: back to the first page", (float)m.first, 0);
    /* The keyboard: moving the highlight turns the page, and wraps. */
    menu_move(&m, &l, -1);
    check(m.highlight == 19 && m.first == 18, "menu: up from none wraps to the end", (float)m.highlight, 19);
    menu_move(&m, &l, 1);
    check(m.highlight == 0 && m.first == 0, "menu: down from the end wraps", (float)m.highlight, 0);
    m.highlight = 13;
    menu_show_highlight(&m, &l);
    check(m.first == 12, "menu: the highlight's page", (float)m.first, 12);
    /* Long names are cut, and a full menu takes no more. */
    menu_clear(&m);
    char long_name[200];
    memset(long_name, 'x', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = '\0';
    menu_add(&m, long_name);
    check(strlen(m.items[0]) == MENU_ITEM_LENGTH - 1, "menu: long names cut", (float)strlen(m.items[0]), MENU_ITEM_LENGTH - 1);
    for (int i = 0; i < MENU_ITEMS_MAX + 5; ++i) menu_add(&m, "x");
    check(m.count == MENU_ITEMS_MAX, "menu: full", (float)m.count, MENU_ITEMS_MAX);
    l = menu_layout(&m, 2400.0f, 1080.0f);
    check(l.width <= 2400.0f - 2.0f * 54.0f + 0.5f, "menu: never wider than the screen", l.width, 2292);

    /* The gyroscope: the phone turned left (counter-clockwise seen from
     * above, about the screen's up axis) turns the camera left; tipped back
     * (its top towards the user) looks up. Upright, up is the device's y. */
    float yaw = 0.0f, pitch = 0.0f;
    gyro_to_look(0, 0.0f, 1.0f, 0.5f, &yaw, &pitch);
    check_near("gyro: upright, turning left", yaw, -0.5f);
    check_near("gyro: upright, no pitch", pitch, 0.0f);
    yaw = pitch = 0.0f;
    gyro_to_look(0, 2.0f, 0.0f, 0.5f, &yaw, &pitch);
    check_near("gyro: upright, tipping back", pitch, 1.0f);
    /* Top to the left (ROTATION_90): the screen's up is the device's x. */
    yaw = pitch = 0.0f;
    gyro_to_look(1, 1.0f, 0.0f, 1.0f, &yaw, &pitch);
    check_near("gyro: 90, turning left", yaw, -1.0f);
    check_near("gyro: 90, no pitch", pitch, 0.0f);
    yaw = pitch = 0.0f;
    gyro_to_look(1, 0.0f, -1.0f, 1.0f, &yaw, &pitch);
    check_near("gyro: 90, tipping back is about -y", pitch, 1.0f);
    /* Top to the right (ROTATION_270): the other way round. */
    yaw = pitch = 0.0f;
    gyro_to_look(3, 1.0f, 1.0f, 1.0f, &yaw, &pitch);
    check_near("gyro: 270 yaw", yaw, 1.0f);
    check_near("gyro: 270 pitch", pitch, 1.0f);
    yaw = pitch = 0.0f;
    gyro_to_look(2, 1.0f, 1.0f, 1.0f, &yaw, &pitch);
    check_near("gyro: 180 yaw", yaw, 1.0f);
    check_near("gyro: 180 pitch", pitch, -1.0f);
    /* It adds up over readings. */
    gyro_to_look(2, 1.0f, 1.0f, 1.0f, &yaw, &pitch);
    check_near("gyro: adds up", yaw, 2.0f);
}

int main(void) {
    test_adaptive_resolution();
    test_texture_cache();
    test_inverse_and_halton();
    test_step_and_linear();
    test_clamp_before_first_key();
    test_slerp();
    test_cubic();
    test_hierarchy_and_skin();
    test_weights_and_morph_bounds();
    test_cross_fade();
    test_node_mask_and_find();
    test_mix_layers_and_mask();
    test_additive();
    test_sync_advance();
    test_mix_weights();
    test_gait();
    test_character();
    test_collision();
    test_jumping();
    test_foot_ik();
    test_light_clusters();
    test_effects();
    test_flipbooks();
    test_scenes();
    test_scene_edit();
    test_scene_edit_structure();
    test_navigation();
    test_astc();
    test_menu_and_gyro();
    if (failures) {
        printf("%d check(s) failed\n", failures);
        return 1;
    }
    printf("animation tests passed\n");
    return 0;
}
