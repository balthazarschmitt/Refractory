#pragma once
// Mouse wheel or trackpad? The canvases (Node Editor, viewers, Library compare) zoom with a
// mouse wheel, Blender style, but a trackpad's two-finger scroll should pan them, with Ctrl+scroll
// (and a pinch, on systems that send it as Ctrl+wheel) to zoom, as Blender does on a trackpad.
//
// GLFW doesn't say where a scroll came from, so Auto guesses from the values: a wheel moves in
// whole detents (1 on Windows and X11, 1.5 on Wayland's 15 units per step) on one axis, while a
// trackpad sends small fractional amounts, often on both axes. One trackpad-like event marks the
// next half second as trackpad too, so a swipe that happens to hit a round value doesn't zoom.

#include <chrono>
#include <cmath>

namespace scrollinput {

enum Mode { Auto = 0, Mouse, Trackpad, kModeCount };
inline const char* modeName(int m) {
    static constexpr const char* kNames[] = {"Auto", "Mouse Wheel", "Trackpad"};
    return m >= 0 && m < kModeCount ? kNames[m] : kNames[0];
}

struct State {
    Mode mode = Auto;
    bool lastTrackpad = false;
    std::chrono::steady_clock::time_point trackpadUntil{};
    float pendingPinch = 1.0f, framePinch = 1.0f;
};
inline State& state() {
    static State s;
    return s;
}

inline void setMode(int m) { state().mode = m >= 0 && m < kModeCount ? Mode(m) : Auto; }
inline int mode() { return state().mode; }

// Called with every OS scroll event (GLFW's offsets), before ImGui sees it.
inline void feed(double x, double y) {
    State& s = state();
    const auto now = std::chrono::steady_clock::now();
    const double v = std::abs(y);
    const bool wheelLike = x == 0.0 && v >= 1.0 && std::abs(v * 2.0 - std::round(v * 2.0)) < 1e-6;
    if (!wheelLike) s.trackpadUntil = now + std::chrono::milliseconds(500);
    s.lastTrackpad = !wheelLike || now < s.trackpadUntil;
}

// Whether this frame's wheel (io.MouseWheel, io.MouseWheelH) should pan rather than zoom.
inline bool trackpad() {
    const State& s = state();
    return s.mode == Trackpad || (s.mode == Auto && s.lastTrackpad);
}

// A trackpad pinch (ui/WaylandGestures.cpp; Windows sends it as Ctrl+wheel instead): the factor
// the fingers spread by since the last event. Collected between frames.
inline void addPinch(double factor) { state().pendingPinch *= float(factor); }
// Before ImGui::NewFrame: makes the pinch collected since the last frame this frame's.
inline void newFrame() {
    State& s = state();
    s.framePinch = s.pendingPinch;
    s.pendingPinch = 1.0f;
}
// This frame's pinch zoom factor (1 for none). Canvases multiply their zoom by it, around the cursor.
inline float pinch() { return state().framePinch; }

// Screen pixels to pan per unit of scroll: GLFW's unit is 10 of Wayland's (about a pixel each), so
// the content follows the fingers.
inline constexpr float kPanPixels = 10.0f;

}  // namespace scrollinput
