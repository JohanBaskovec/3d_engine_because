/* Unit tests for animation playback (animation.c): keyframe interpolation,
 * the node hierarchy and skinned bounds. Runs on the CPU only. */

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

int main(void) {
    test_step_and_linear();
    test_clamp_before_first_key();
    test_slerp();
    test_cubic();
    test_hierarchy_and_skin();
    test_weights_and_morph_bounds();
    test_cross_fade();
    if (failures) {
        printf("%d check(s) failed\n", failures);
        return 1;
    }
    printf("animation tests passed\n");
    return 0;
}
