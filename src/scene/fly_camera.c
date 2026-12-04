#include "scene/fly_camera.h"

#define MAX_PITCH vm_radians(89.0f)

FlyCamera fly_camera_create(Vec3 position, Vec3 look_at) {
    FlyCamera cam = {
        .position = position,
        .move_speed = 3.0f,
        .look_sensitivity = 0.0025f,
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

void fly_camera_update(FlyCamera* cam, Window* window, float dt) {
    /* Mouse-look while the right button is held. */
    bool looking = window_mouse_button_down(window, GLFW_MOUSE_BUTTON_RIGHT);
    window_capture_mouse(window, looking);
    if (looking) {
        cam->yaw += (float)window->mouse.dx * cam->look_sensitivity;
        cam->pitch -= (float)window->mouse.dy * cam->look_sensitivity;
        if (cam->pitch > MAX_PITCH) cam->pitch = MAX_PITCH;
        if (cam->pitch < -MAX_PITCH) cam->pitch = -MAX_PITCH;
        cam->yaw = fmodf(cam->yaw, 2.0f * VM_PI);
    }

    /* Each wheel notch changes speed by ~20%. */
    if (window->mouse.scroll_dy != 0.0) {
        cam->move_speed *= powf(1.2f, (float)window->mouse.scroll_dy);
        if (cam->move_speed < 0.01f) cam->move_speed = 0.01f;
        if (cam->move_speed > 1000.0f) cam->move_speed = 1000.0f;
    }

    /* Movement: forward/right on the camera's horizontal plane feels natural
     * for walking; using the full look direction feels like flying. We fly. */
    Vec3 forward = fly_camera_forward(cam);
    Vec3 right = vec3(cosf(cam->yaw), 0.0f, sinf(cam->yaw));
    Vec3 up = vec3(0.0f, 1.0f, 0.0f);

    Vec3 move = vec3(0.0f, 0.0f, 0.0f);
    if (window_key_down(window, GLFW_KEY_W)) move = vec3_add(move, forward);
    if (window_key_down(window, GLFW_KEY_S)) move = vec3_sub(move, forward);
    if (window_key_down(window, GLFW_KEY_D)) move = vec3_add(move, right);
    if (window_key_down(window, GLFW_KEY_A)) move = vec3_sub(move, right);
    if (window_key_down(window, GLFW_KEY_SPACE) || window_key_down(window, GLFW_KEY_E)) move = vec3_add(move, up);
    if (window_key_down(window, GLFW_KEY_LEFT_CONTROL) || window_key_down(window, GLFW_KEY_Q)) {
        move = vec3_sub(move, up);
    }

    if (vec3_length(move) > 0.0f) {
        float speed = cam->move_speed;
        if (window_key_down(window, GLFW_KEY_LEFT_SHIFT) || window_key_down(window, GLFW_KEY_RIGHT_SHIFT)) {
            speed *= 4.0f;
        }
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
