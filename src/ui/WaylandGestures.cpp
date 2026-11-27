#include "ui/WaylandGestures.h"

#ifdef REFRACTORY_WAYLAND_GESTURES

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WAYLAND
#include <GLFW/glfw3native.h>

#include <cstring>

#include "pointer-gestures-unstable-v1-client-protocol.h"
#include "ui/ScrollInput.h"

namespace waylandgestures {

namespace {

// Our own objects, created on the default event queue, which GLFW dispatches with its own.
// A second wl_pointer on the same seat is allowed: the compositor sends gestures to every pinch
// object the focused client made for the seat. Events on objects without a listener (this
// pointer's motion and buttons) are dropped by libwayland.
wl_seat* g_seat = nullptr;
zwp_pointer_gestures_v1* g_gestures = nullptr;
wl_pointer* g_pointer = nullptr;
zwp_pointer_gesture_pinch_v1* g_pinch = nullptr;
bool g_hasPointer = false;
double g_lastScale = 1.0;

void seatCapabilities(void*, wl_seat*, uint32_t caps) { g_hasPointer = caps & WL_SEAT_CAPABILITY_POINTER; }
// Bound at version 1, which only sends capabilities (name came in version 2).
const wl_seat_listener kSeatListener = {seatCapabilities, nullptr};

void global(void*, wl_registry* r, uint32_t name, const char* iface, uint32_t) {
    if (!g_seat && std::strcmp(iface, wl_seat_interface.name) == 0) {
        g_seat = static_cast<wl_seat*>(wl_registry_bind(r, name, &wl_seat_interface, 1));
        wl_seat_add_listener(g_seat, &kSeatListener, nullptr);
    } else if (!g_gestures && std::strcmp(iface, zwp_pointer_gestures_v1_interface.name) == 0) {
        g_gestures = static_cast<zwp_pointer_gestures_v1*>(wl_registry_bind(r, name, &zwp_pointer_gestures_v1_interface, 1));
    }
}
void globalRemove(void*, wl_registry*, uint32_t) {}
const wl_registry_listener kRegistryListener = {global, globalRemove};

// The scale is relative to the pinch's start: each update zooms by its change since the last.
void pinchBegin(void*, zwp_pointer_gesture_pinch_v1*, uint32_t, uint32_t, wl_surface*, uint32_t) { g_lastScale = 1.0; }
void pinchUpdate(void*, zwp_pointer_gesture_pinch_v1*, uint32_t, wl_fixed_t, wl_fixed_t, wl_fixed_t scale, wl_fixed_t) {
    const double s = wl_fixed_to_double(scale);
    if (s <= 0.0 || g_lastScale <= 0.0) return;
    scrollinput::addPinch(s / g_lastScale);
    g_lastScale = s;
}
void pinchEnd(void*, zwp_pointer_gesture_pinch_v1*, uint32_t, uint32_t, int32_t) { g_lastScale = 1.0; }
const zwp_pointer_gesture_pinch_v1_listener kPinchListener = {pinchBegin, pinchUpdate, pinchEnd};

}  // namespace

void init(GLFWwindow*) {
    if (g_pinch || glfwGetPlatform() != GLFW_PLATFORM_WAYLAND) return;
    wl_display* display = glfwGetWaylandDisplay();
    if (!display) return;
    wl_registry* registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &kRegistryListener, nullptr);
    wl_display_roundtrip(display);  // the globals
    wl_display_roundtrip(display);  // the seat's capabilities
    // Asking a seat without a pointer for one is a protocol error, which would end the connection.
    if (!g_seat || !g_gestures || !g_hasPointer) return;
    g_pointer = wl_seat_get_pointer(g_seat);
    g_pinch = zwp_pointer_gestures_v1_get_pinch_gesture(g_gestures, g_pointer);
    zwp_pointer_gesture_pinch_v1_add_listener(g_pinch, &kPinchListener, nullptr);
}

}  // namespace waylandgestures

#else

namespace waylandgestures {
void init(GLFWwindow*) {}
}  // namespace waylandgestures

#endif
