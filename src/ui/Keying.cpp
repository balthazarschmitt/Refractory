#include "ui/Keying.h"

#include "graph/Animate.h"
#include "graph/Node.h"
#include "ui/Theme.h"

namespace keying {

namespace {
bool g_enabled = false;
float g_frame = 1.0f;
}  // namespace

void setContext(bool on, float f) {
    g_enabled = on;
    g_frame = f;
}
bool enabled() { return g_enabled; }
float frame() { return g_frame; }

bool keyable(const Node& n, int i) {
    return g_enabled && i >= 0 && i < int(n.info().params.size()) && anim::animatable(n.info().params[i].kind);
}

State state(const Node& n, int i) {
    if (!g_enabled) return None;
    const auto it = n.animation.find(i);
    if (it == n.animation.end() || it->second.empty()) return None;
    if (anim::changedFromCurve(n, i, g_frame)) return Changed;
    return it->second.find(g_frame) >= 0 ? OnKey : Animated;
}

ImU32 tint(State s) {
    switch (s) {
        case Animated: return theme::col(theme::KeyAnimated);
        case OnKey: return theme::col(theme::KeyOnFrame);
        case Changed: return theme::col(theme::KeyChanged);
        default: return 0;
    }
}

bool insert(Node& n, int i) {
    if (!keyable(n, i)) return false;
    const std::vector<float> v = anim::valueOf(n, i);
    anim::FCurve& c = n.animation[i];
    const int k = c.find(g_frame);
    if (k >= 0 && c.keys()[k].value == v) return false;
    c.insert(g_frame, v);
    return true;
}

bool remove(Node& n, int i) {
    const auto it = n.animation.find(i);
    if (!g_enabled || it == n.animation.end() || !it->second.remove(g_frame)) return false;
    if (it->second.empty()) n.animation.erase(it);
    return true;
}

bool clear(Node& n, int i) { return g_enabled && n.animation.erase(i) > 0; }

bool hoverKeys(Node& n, int i, bool hovered) {
    if (!hovered || !keyable(n, i)) return false;
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || io.KeyCtrl || io.KeyShift || !ImGui::IsKeyPressed(ImGuiKey_I, false)) return false;
    return io.KeyAlt ? remove(n, i) : insert(n, i);
}

bool menuItems(Node& n, int i, bool separator) {
    if (!keyable(n, i)) return false;
    bool changed = false;
    const auto it = n.animation.find(i);
    const bool animated = it != n.animation.end();
    const bool onKey = animated && it->second.find(g_frame) >= 0;
    if (separator) ImGui::Separator();
    if (ImGui::MenuItem(onKey ? "Replace Keyframe" : "Insert Keyframe", "I")) changed |= insert(n, i);
    if (ImGui::MenuItem("Delete Keyframe", "Alt+I", false, onKey)) changed |= remove(n, i);
    if (ImGui::MenuItem("Clear Keyframes", nullptr, false, animated)) changed |= clear(n, i);
    return changed;
}

}  // namespace keying
