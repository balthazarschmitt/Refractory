#include "core/Animation.h"

#include <algorithm>
#include <cmath>

namespace anim {

void FCurve::sort() {
    std::stable_sort(keys_.begin(), keys_.end(), [](const Key& a, const Key& b) { return a.frame < b.frame; });
}

int FCurve::find(float frame) const {
    for (int i = 0; i < size(); ++i)
        if (std::fabs(keys_[size_t(i)].frame - frame) < 0.5f) return i;
    return -1;
}

void FCurve::insert(float frame, std::vector<float> value, int interp) {
    if (!std::isfinite(frame)) return;
    if (int i = find(frame); i >= 0) {
        keys_[size_t(i)].value = std::move(value);
        return;
    }
    keys_.push_back({frame, std::move(value), std::clamp(interp, 0, kInterpCount - 1)});
    sort();
}

bool FCurve::remove(float frame) {
    const int i = find(frame);
    if (i < 0) return false;
    keys_.erase(keys_.begin() + i);
    return true;
}

void FCurve::move(int i, float frame) {
    if (i < 0 || i >= size() || !std::isfinite(frame)) return;
    Key k = keys_[size_t(i)];
    keys_.erase(keys_.begin() + i);
    if (int j = find(frame); j >= 0) keys_.erase(keys_.begin() + j);
    k.frame = frame;
    keys_.push_back(std::move(k));
    sort();
}

void FCurve::setInterp(int i, int interp) {
    if (i >= 0 && i < size()) keys_[size_t(i)].interp = std::clamp(interp, 0, kInterpCount - 1);
}

namespace {

// Slope of the automatic clamped handle at key i, channel c, in value per frame. Blender's auto
// handles point along the line through the neighbouring keys (weighted by their distances, which
// for one channel is the Catmull-Rom style slope below); "clamped" makes them flat where the key
// is an extreme, and the first and last keys are flat with constant extrapolation.
float autoSlope(const std::vector<Key>& k, size_t i, size_t c) {
    if (i == 0 || i + 1 >= k.size()) return 0.0f;
    const float yp = k[i - 1].value[c], y = k[i].value[c], yn = k[i + 1].value[c];
    if ((y >= yp && y >= yn) || (y <= yp && y <= yn)) return 0.0f;
    const float dt = k[i + 1].frame - k[i - 1].frame;
    return dt > 0 ? (yn - yp) / dt : 0.0f;
}

}  // namespace

std::vector<float> FCurve::evaluate(float frame, bool stepped) const {
    if (keys_.empty()) return {};
    if (!(frame > keys_.front().frame)) return keys_.front().value;  // also NaN
    if (frame >= keys_.back().frame) return keys_.back().value;
    // The segment [i, i+1] holding the frame.
    size_t i = size_t(std::upper_bound(keys_.begin(), keys_.end(), frame,
                                       [](float f, const Key& k) { return f < k.frame; }) -
                      keys_.begin()) -
               1;
    const Key& a = keys_[i];
    const Key& b = keys_[i + 1];
    if (stepped || a.interp == Constant) return a.value;
    const float span = b.frame - a.frame;
    const float t = span > 0 ? (frame - a.frame) / span : 0.0f;
    std::vector<float> out(a.value.size());
    for (size_t c = 0; c < out.size(); ++c) {
        const float y0 = a.value[c], y1 = c < b.value.size() ? b.value[c] : y0;
        if (a.interp == Linear) {
            out[c] = y0 + (y1 - y0) * t;
            continue;
        }
        // Bezier with handles a third of the segment long in time: x then moves linearly with the
        // curve parameter, so the segment is the cubic Hermite with the handles' slopes.
        const float m0 = autoSlope(keys_, i, c) * span, m1 = autoSlope(keys_, i + 1, c) * span;
        const float t2 = t * t, t3 = t2 * t;
        out[c] = (2 * t3 - 3 * t2 + 1) * y0 + (t3 - 2 * t2 + t) * m0 + (-2 * t3 + 3 * t2) * y1 + (t3 - t2) * m1;
    }
    return out;
}

nlohmann::json FCurve::toJson() const {
    nlohmann::json a = nlohmann::json::array();
    for (const Key& k : keys_) a.push_back({k.frame, k.value, kInterpNames[std::clamp(k.interp, 0, kInterpCount - 1)]});
    return a;
}

FCurve FCurve::fromJson(const nlohmann::json& j, int width) {
    FCurve f;
    if (!j.is_array()) return f;
    for (const auto& o : j) {
        if (!o.is_array() || o.size() < 2 || !o[0].is_number()) continue;
        const float frame = o[0].get<float>();
        if (!std::isfinite(frame) || std::fabs(frame) > 1e7f) continue;
        std::vector<float> v(size_t(std::max(1, width)), 0.0f);
        bool ok = true;
        if (o[1].is_number()) {
            v[0] = o[1].get<float>();
        } else if (o[1].is_array()) {
            for (size_t c = 0; c < v.size() && c < o[1].size(); ++c) {
                if (o[1][c].is_number()) v[c] = o[1][c].get<float>();
                else if (o[1][c].is_boolean()) v[c] = o[1][c].get<bool>() ? 1.0f : 0.0f;
            }
        } else if (o[1].is_boolean()) {
            v[0] = o[1].get<bool>() ? 1.0f : 0.0f;
        } else {
            ok = false;
        }
        for (float x : v) ok = ok && std::isfinite(x);
        if (!ok) continue;
        int interp = Bezier;
        if (o.size() > 2 && o[2].is_string())
            for (int m = 0; m < kInterpCount; ++m)
                if (o[2].get<std::string>() == kInterpNames[m]) interp = m;
        f.insert(frame, std::move(v), interp);
    }
    return f;
}

}  // namespace anim
