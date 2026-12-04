#pragma once
// Keyframing from the UI, as in Blender: I over a setting inserts a key on the current frame,
// Alt+I deletes it, and the right-click menu offers Insert Keyframe, Delete Keyframe and Clear
// Keyframes. Animated settings are tinted: yellow on a key, green between keys, orange when
// changed since (a change that is lost on the next frame unless keyed, or Auto Keying is on).
// Keys exist only in video projects; the App sets the context every frame.
#include <imgui.h>

class Node;

namespace keying {

// Whether keys can be set (a video project) and the playhead's frame.
void setContext(bool enabled, float frame);
bool enabled();
float frame();

enum State { None, Animated, OnKey, Changed };
// The param's state at the current frame (None outside video projects or without keys).
State state(const Node& n, int param);
// The theme's colour for a state (0 for None).
ImU32 tint(State s);
// Whether keys can be set on this param here (a video project and an animatable kind).
bool keyable(const Node& n, int param);

// Each returns whether the node's keys changed.
bool insert(Node& n, int param);  // a key with the current value on the current frame
bool remove(Node& n, int param);  // the key on the current frame
bool clear(Node& n, int param);   // every key (the value stays as it is now)

// I / Alt+I over a hovered param. Call with whether the param's row is hovered.
bool hoverKeys(Node& n, int param, bool hovered);
// Insert / Delete / Clear items for a context menu already open (nothing when not keyable),
// after a separator when they follow other items.
bool menuItems(Node& n, int param, bool separator = true);

}  // namespace keying
