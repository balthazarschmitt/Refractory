#include "graph/Animate.h"

#include <algorithm>
#include <cmath>

#include "graph/Graph.h"
#include "nodes/group/GroupNodes.h"

namespace anim {

bool animatable(ParamKind k) {
    return k == ParamKind::Float || k == ParamKind::Int || k == ParamKind::Bool || k == ParamKind::Enum ||
           k == ParamKind::Color;
}

int width(const ParamDesc& d) {
    if (d.kind == ParamKind::Color) return d.def.is_array() ? std::max(1, int(d.def.size())) : 3;
    return 1;
}

bool stepped(ParamKind k) { return k == ParamKind::Bool || k == ParamKind::Enum; }

std::vector<float> valueOf(const Node& n, int i) {
    const auto& ps = n.info().params;
    if (i < 0 || i >= int(ps.size()) || i >= int(n.params.size())) return {};
    const ParamDesc& d = ps[size_t(i)];
    const nlohmann::json& v = n.params[size_t(i)];
    std::vector<float> out(size_t(width(d)), 0.0f);
    if (d.kind == ParamKind::Color) {
        for (size_t c = 0; c < out.size(); ++c)
            if (v.is_array() && c < v.size() && v[c].is_number()) out[c] = v[c].get<float>();
    } else if (v.is_boolean()) {
        out[0] = v.get<bool>() ? 1.0f : 0.0f;
    } else if (v.is_number()) {
        out[0] = v.get<float>();
    }
    return out;
}

nlohmann::json toParam(const ParamDesc& d, const std::vector<float>& v) {
    if (v.empty()) return d.def;
    auto clampF = [&](float x) {
        if (!std::isfinite(x)) x = d.def.is_number() ? d.def.get<float>() : 0.0f;
        return std::clamp(x, d.hardMin, d.hardMax);
    };
    switch (d.kind) {
    case ParamKind::Float: return clampF(v[0]);
    case ParamKind::Int:
    case ParamKind::Enum: return int(std::lround(clampF(v[0])));
    case ParamKind::Bool: return v[0] >= 0.5f;
    case ParamKind::Color: {
        nlohmann::json a = nlohmann::json::array();
        for (float x : v) a.push_back(std::isfinite(x) ? std::clamp(x, d.hardMin, d.hardMax) : 0.0f);
        return a;
    }
    default: return d.def;
    }
}

void setValue(Node& n, int i, const std::vector<float>& v) {
    const auto& ps = n.info().params;
    if (i < 0 || i >= int(ps.size()) || i >= int(n.params.size()) || v.empty() || !animatable(ps[size_t(i)].kind)) return;
    n.params[size_t(i)] = toParam(ps[size_t(i)], v);
}

bool changedFromCurve(const Node& n, int i, float frame) {
    auto it = n.animation.find(i);
    if (it == n.animation.end() || it->second.empty() || i >= int(n.params.size())) return false;
    const ParamDesc& d = n.info().params[size_t(i)];
    // Compared as the param would hold it (rounded, clamped).
    return toParam(d, it->second.evaluate(frame, stepped(d.kind))) != n.params[size_t(i)];
}

bool resolve(Graph& g, float frame) {
    bool changed = false;
    for (const auto& [id, n] : g.nodes()) {
        for (const auto& [i, curve] : n->animation) {
            if (curve.empty() || i < 0 || i >= int(n->params.size())) continue;
            const ParamDesc& d = n->info().params[size_t(i)];
            if (!animatable(d.kind)) continue;
            const nlohmann::json before = n->params[size_t(i)];
            setValue(*n, i, curve.evaluate(frame, stepped(d.kind)));
            changed = changed || n->params[size_t(i)] != before;
        }
        if (auto* grp = dynamic_cast<GroupNode*>(n.get())) changed = resolve(grp->inner(), frame) || changed;
    }
    return changed;
}

bool hasAnimation(const Graph& g) {
    for (const auto& [id, n] : g.nodes()) {
        for (const auto& [i, c] : n->animation)
            if (!c.empty()) return true;
        if (auto* grp = dynamic_cast<const GroupNode*>(n.get()); grp && hasAnimation(grp->inner())) return true;
    }
    return false;
}

}  // namespace anim

namespace anim {

int autoKey(Graph& g, const nlohmann::json& before, float frame) {
    if (!before.is_object()) return 0;
    const auto bn = before.find("nodes");
    if (bn == before.end() || !bn->is_array()) return 0;
    int keyed = 0;
    for (const nlohmann::json& o : *bn) {
        if (!o.is_object() || !o.contains("id") || !o["id"].is_number_integer()) continue;
        Node* n = g.find(o["id"].get<int>());
        if (!n || o.value("type", std::string()) != n->info().type) continue;  // new or replaced
        if (auto* grp = dynamic_cast<GroupNode*>(n)) {
            if (const auto e = o.find("extra"); e != o.end() && e->is_object() && e->contains("graph"))
                keyed += autoKey(grp->inner(), (*e)["graph"], frame);
        }
        const auto bp = o.find("params");
        if (bp == o.end() || !bp->is_object()) continue;
        const auto& descs = n->info().params;
        for (size_t i = 0; i < descs.size(); ++i) {
            if (!animatable(descs[i].kind)) continue;
            const auto was = bp->find(descs[i].name);
            if (was != bp->end() && *was == n->params[i]) continue;
            FCurve& c = n->animation[int(i)];
            const std::vector<float> v = valueOf(*n, int(i));
            const int k = c.find(frame);
            if (k >= 0 && c.keys()[size_t(k)].value == v) continue;
            c.insert(frame, v);
            ++keyed;
        }
    }
    return keyed;
}

}  // namespace anim
