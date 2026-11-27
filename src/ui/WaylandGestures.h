#pragma once
// Trackpad pinch on Wayland. GLFW reports no gestures there (and Wayland compositors don't turn a
// pinch into Ctrl+wheel as Windows and macOS do), so this listens for the compositor's
// zwp_pointer_gestures_v1 pinch itself and feeds its scale to scrollinput::addPinch.
// Does nothing on other platforms, under X11, or where the compositor lacks the protocol.

struct GLFWwindow;

namespace waylandgestures {

// After the window exists. Its events then arrive through GLFW's own event polling.
void init(GLFWwindow* window);

}  // namespace waylandgestures
