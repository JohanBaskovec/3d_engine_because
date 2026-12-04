#ifndef ENGINE_FLY_CAMERA_H
#define ENGINE_FLY_CAMERA_H

#include "math/vmath.h"
#include "platform/window.h"
#include "render/renderer.h"

/*
 * Free-flying camera, steered by the platform's Controls (see window.h for
 * the keyboard and mouse, window_android.c for touch). It flies where it
 * looks: moving forward while looking up climbs.
 */
typedef struct FlyCamera {
    Vec3 position;
    float yaw;   /* radians; 0 looks down -Z, positive turns right */
    float pitch; /* radians; positive looks up */
    float move_speed;  /* units per second */
    float fov_y_radians;
    float near_z;
    float far_z;
} FlyCamera;

FlyCamera fly_camera_create(Vec3 position, Vec3 look_at);
void fly_camera_update(FlyCamera* cam, const Controls* controls, float dt);

Vec3 fly_camera_forward(const FlyCamera* cam);
/* Converts to the renderer's camera description. */
Camera fly_camera_to_camera(const FlyCamera* cam);

#endif
