#pragma once
// Applying keyframes (core/Animation.h) to node params. Before a frame is evaluated, every
// animated param is set to its curve's value there, so nodes never see curves and the evaluation
// cache keys on the resolved values (unchanged values reuse cached results).
#include <vector>

#include "core/Animation.h"
#include "graph/Node.h"

class Graph;

namespace anim {

// Kinds a key can be set on: numbers, bools, enums and colours. Paths, text, curves and ramps
// aren't animatable.
bool animatable(ParamKind k);
// Entries in a key's value for a param of this kind (3 for colours, else 1).
int width(const ParamDesc& d);
// Bools and enums jump from key to key (Blender's Constant), whatever the key's interpolation.
bool stepped(ParamKind k);

// The param's current value as a key value.
std::vector<float> valueOf(const Node& n, int param);
// A key value as the param stores it, clamped to its hard range (ints and enums rounded).
nlohmann::json toParam(const ParamDesc& d, const std::vector<float>& v);
// Sets the param from a key value, clamped to its hard range (ints and enums rounded).
void setValue(Node& n, int param, const std::vector<float>& v);

// True when the param's current value differs from its curve's at `frame` (Blender's orange
// slider: changed since it was keyed, and lost when the frame changes unless keyed).
bool changedFromCurve(const Node& n, int param, float frame);

// Sets every animated param of the graph (groups included) to its value at `frame`. Returns
// whether any value changed.
bool resolve(Graph& g, float frame);
// Auto Keying (Blender's record button): keys every animatable param whose value differs from
// `before` (a toJson() of the same graph, before the edit) on `frame`, groups included. Nodes
// added since aren't keyed. Returns how many keys were set or changed.
int autoKey(Graph& g, const nlohmann::json& before, float frame);
// Whether any node of the graph (groups included) has keys.
bool hasAnimation(const Graph& g);

}  // namespace anim
