/* Unit tests for animation playback (animation.c): keyframe interpolation,
 * the node hierarchy, skinned bounds, layers (mixed, masked, additive) and
 * synchronised cycles. Runs on the CPU only. */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "render/animation.h"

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

int main(void) {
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
    if (failures) {
        printf("%d check(s) failed\n", failures);
        return 1;
    }
    printf("animation tests passed\n");
    return 0;
}
