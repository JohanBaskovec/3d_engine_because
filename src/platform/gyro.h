#ifndef ENGINE_GYRO_H
#define ENGINE_GYRO_H

/*
 * Gyroscope look: turning the phone turns the camera, as if it were a window
 * into the scene. A gyroscope measures how fast the device turns, in radians
 * a second, about the device's own axes: x to the right and y up the screen
 * as the device stands in its natural (portrait) orientation, z out of the
 * screen, each counter-clockwise seen from the axis's tip (the right-hand
 * rule).
 *
 * Held sideways, the screen's axes aren't the device's: Android reports how
 * the screen is turned (Surface.ROTATION_90: the device turned a quarter
 * counter-clockwise, its top to the left), and the rates are turned the same
 * way into the screen's right and up. Then turning about the screen's up axis
 * is yaw (counter-clockwise, to the left, is negative: the camera's yaw grows
 * to the right), and turning about its right axis is pitch (counter-clockwise
 * tips the top of the phone towards the user, the camera on its back up:
 * positive). Rolling about z is ignored: the camera has no roll.
 *
 * Plain C, so it's unit-tested on desktops.
 */

/* `rotation`: 0, 1, 2 or 3 quarter turns (Surface.ROTATION_0 ... _270);
 * `gx`, `gy`: rates in radians a second; `dt`: seconds since the last
 * reading. Adds to *yaw and *pitch, in radians (+ = right, up). */
static inline void gyro_to_look(int rotation, float gx, float gy, float dt, float* yaw, float* pitch) {
    float right, up; /* rates about the screen's right and up axes */
    switch (rotation & 3) {
        case 1: right = -gy; up = gx; break;  /* top to the left: the screen's right is the device's -y */
        case 2: right = -gx; up = -gy; break; /* upside down */
        case 3: right = gy; up = -gx; break;  /* top to the right */
        default: right = gx; up = gy; break;  /* upright */
    }
    *yaw -= up * dt;
    *pitch += right * dt;
}

#endif
