#ifndef ENGINE_WINDOW_ANDROID_H
#define ENGINE_WINDOW_ANDROID_H

#include "platform/window.h"

struct ANativeWindow;
struct AInputEvent;

/* The window Android gives the app, or NULL when it takes it away. */
void window_android_set_native(Window* window, struct ANativeWindow* native);
/* Feeds a touch event to the controls. Returns true if it was used (other
 * events, such as the back button while the menu is closed, are left to
 * Android). */
bool window_android_handle_input(Window* window, const struct AInputEvent* event);
/* True once after the user held a finger still on the left half: time to
 * show the file picker (which needs Java, see android_main.c). */
bool window_android_take_picker_request(Window* window);
/* The back gesture, from EngineActivity (Android 13 and later): closes the
 * menu, which is the only time EngineActivity asks for it. */
void window_android_back(Window* window);
/* A gyroscope reading (radians a second about the device's x and y, see
 * gyro.h), `dt` seconds after the last, on a screen turned `rotation`
 * quarter turns: added to the next controls' look. */
void window_android_add_gyro(Window* window, int rotation, float gx, float gy, float dt);

#endif
