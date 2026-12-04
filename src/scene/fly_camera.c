#include "scene/fly_camera.h"

#define MAX_PITCH vm_radians(89.0f)

FlyCamera fly_camera_create(Vec3 position, Vec3 look_at) {
    FlyCamera cam = {
        .position = position,
        .move_speed = 3.0f,
        .fov_y_radians = vm_radians(60.0f),
        .near_z = 0.05f,
        .far_z = 200.0f,
    };
    Vec3 dir = vec3_normalize(vec3_sub(look_at, position));
    cam.yaw = atan2f(dir.x, -dir.z);
    cam.pitch = asinf(dir.y);
    return cam;
}

Vec3 fly_camera_forward(const FlyCamera* cam) {
    float cp = cosf(cam->pitch);
    return vec3(cp * sinf(cam->yaw), sinf(cam->pitch), -cp * cosf(cam->yaw));
}

void fly_camera_update(FlyCamera* cam, const Controls* controls, float dt) {
    cam->yaw += controls->look_yaw;
    cam->pitch += controls->look_pitch;
    if (cam->pitch > MAX_PITCH) cam->pitch = MAX_PITCH;
    if (cam->pitch < -MAX_PITCH) cam->pitch = -MAX_PITCH;
    cam->yaw = fmodf(cam->yaw, 2.0f * VM_PI);

    /* Each step (a mouse wheel notch) changes speed by ~20%. */
    if (controls->speed_steps != 0.0f) {
        cam->move_speed *= powf(1.2f, controls->speed_steps);
        if (cam->move_speed < 0.01f) cam->move_speed = 0.01f;
        if (cam->move_speed > 1000.0f) cam->move_speed = 1000.0f;
    }

    /* Movement: forward/right on the camera's horizontal plane feels natural
     * for walking; using the full look direction feels like flying. We fly. */
    Vec3 forward = fly_camera_forward(cam);
    Vec3 right = vec3(cosf(cam->yaw), 0.0f, sinf(cam->yaw));
    Vec3 up = vec3(0.0f, 1.0f, 0.0f);
    Vec3 move = vec3_add(vec3_add(vec3_scale(right, controls->move_right), vec3_scale(up, controls->move_up)),
                         vec3_scale(forward, controls->move_forward));

    float amount = vec3_length(move);
    if (amount > 0.0f) {
        /* A touch stick pushed halfway moves at half speed; keys (and
         * diagonals) move at full speed. */
        if (amount > 1.0f) amount = 1.0f;
        float speed = cam->move_speed * amount * (controls->fast ? 4.0f : 1.0f);
        cam->position = vec3_add(cam->position, vec3_scale(vec3_normalize(move), speed * dt));
    }
}

Camera fly_camera_to_camera(const FlyCamera* cam) {
    return (Camera){
        .position = cam->position,
        .target = vec3_add(cam->position, fly_camera_forward(cam)),
        .up = vec3(0.0f, 1.0f, 0.0f),
        .fov_y_radians = cam->fov_y_radians,
        .near_z = cam->near_z,
        .far_z = cam->far_z,
    };
}
