#include "nodes/creative/Liquify.h"

#include "nodes/creative/Creative.h"

using namespace creative;

void LiquifyNode::evaluate(EvalContext&, const std::vector<Value>& in, std::vector<Value>& out) {
    ImagePtr src = toImage(in[0], 0, 0);
    if (!src) return;
    const int w = src->w, h = src->h;
    const float amount = paramF(Amount);
    if (strokes.empty() || amount == 0) {
        out[0] = Value(src);
        return;
    }
    // Backward map: the output at p shows the source at p + D(p). A dab with inverse transform
    // T maps D to D'(p) = D(T(p)) + T(p) - p over its circle.
    std::vector<float> dx(size_t(w) * h, 0.0f), dy(size_t(w) * h, 0.0f);
    std::vector<float> sx, sy;
    const float L = float(std::max(w, h));
    for (const Stroke& st : strokes) {
        const float r = std::max(1.0f, st.radius * L), s = std::clamp(st.strength, 0.0f, 1.0f);
        for (size_t i = 0; i < st.pts.size(); ++i) {
            const float cx = st.pts[i][0] * w, cy = st.pts[i][1] * h;
            float mx = 0, my = 0;
            if (st.tool == Push) {
                if (i == 0) continue;
                mx = (st.pts[i][0] - st.pts[i - 1][0]) * w * s, my = (st.pts[i][1] - st.pts[i - 1][1]) * h * s;
            }
            const int x0 = std::max(0, int(cx - r)), x1 = std::min(w - 1, int(cx + r));
            const int y0 = std::max(0, int(cy - r)), y1 = std::min(h - 1, int(cy + r));
            if (x0 > x1 || y0 > y1) continue;
            const int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
            // The dab reads the field as it was before it (its own writes are in the box).
            sx.resize(size_t(bw) * bh), sy.resize(size_t(bw) * bh);
            for (int y = 0; y < bh; ++y) {
                std::copy_n(&dx[size_t(y0 + y) * w + x0], bw, &sx[size_t(y) * bw]);
                std::copy_n(&dy[size_t(y0 + y) * w + x0], bw, &sy[size_t(y) * bw]);
            }
            auto field = [&](float qx, float qy, float& ox, float& oy) {
                // Bilinear over the snapshot inside the box, the live field outside (unchanged there).
                const float fx = qx - 0.5f, fy = qy - 0.5f;
                if (fx >= x0 && fx <= x1 && fy >= y0 && fy <= y1) {
                    ox = imageops::sampleBilinear(sx, bw, bh, fx - x0, fy - y0);
                    oy = imageops::sampleBilinear(sy, bw, bh, fx - x0, fy - y0);
                } else {
                    ox = imageops::sampleBilinear(dx, w, h, fx, fy);
                    oy = imageops::sampleBilinear(dy, w, h, fx, fy);
                }
            };
            parallelFor(bh, [&](int yy) {
                const int y = y0 + yy;
                for (int x = x0; x <= x1; ++x) {
                    const float px0 = x + 0.5f, py0 = y + 0.5f;
                    const float ex = px0 - cx, ey = py0 - cy, d2 = (ex * ex + ey * ey) / (r * r);
                    if (d2 >= 1) continue;
                    const float f = (1 - d2) * (1 - d2);
                    float qx = px0, qy = py0;
                    switch (st.tool) {
                        case Push: qx -= mx * f, qy -= my * f; break;
                        case TwirlCW:
                        case TwirlCCW: {
                            const float a = (st.tool == TwirlCW ? -1.0f : 1.0f) * s * 0.25f * f;
                            const float c = std::cos(a), sn = std::sin(a);
                            qx = cx + c * ex - sn * ey, qy = cy + sn * ex + c * ey;
                            break;
                        }
                        default: {
                            const float k = 1.0f + (st.tool == Pinch ? 1.0f : -1.0f) * s * 0.08f * f;
                            qx = cx + ex * k, qy = cy + ey * k;
                            break;
                        }
                    }
                    float ox, oy;
                    field(qx, qy, ox, oy);
                    dx[size_t(y) * w + x] = ox + qx - px0;
                    dy[size_t(y) * w + x] = oy + qy - py0;
                }
            });
        }
    }
    out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float*, float* d) {
        const size_t i = size_t(y) * w + x;
        sample(*src, x + 0.5f + dx[i] * amount, y + 0.5f + dy[i] * amount, d);
    })));
}

void LiquifyNode::saveExtra(nlohmann::json& j) const {
    nlohmann::json arr = nlohmann::json::array();
    for (const Stroke& s : strokes) {
        nlohmann::json pts = nlohmann::json::array();
        for (const auto& p : s.pts) pts.push_back({p[0], p[1]});
        arr.push_back({{"tool", s.tool}, {"radius", s.radius}, {"strength", s.strength}, {"pts", pts}});
    }
    j["strokes"] = arr;
}

void LiquifyNode::loadExtra(const nlohmann::json& j) {
    strokes.clear();
    auto it = j.find("strokes");
    if (it == j.end() || !it->is_array()) return;
    for (const auto& o : *it) {
        if (!o.is_object()) continue;
        Stroke s;
        const auto num = [&](const char* k, float def) {
            auto v = o.find(k);
            return v != o.end() && v->is_number() && std::isfinite(v->get<float>()) ? v->get<float>() : def;
        };
        s.tool = std::clamp(int(num("tool", 0)), 0, int(Bloat));
        s.radius = std::clamp(num("radius", 0.08f), 0.001f, 1.0f);
        s.strength = std::clamp(num("strength", 0.5f), 0.0f, 1.0f);
        if (auto p = o.find("pts"); p != o.end() && p->is_array())
            for (const auto& q : *p)
                if (q.is_array() && q.size() == 2 && q[0].is_number() && q[1].is_number()) {
                    const float u = q[0].get<float>(), v = q[1].get<float>();
                    if (std::isfinite(u) && std::isfinite(v)) s.pts.push_back({u, v});
                }
        strokes.push_back(std::move(s));
    }
}

std::string LiquifyNode::signatureExtra() const {
    uint64_t hsh = 1469598103934665603ull;
    auto mix = [&](const void* p, size_t n) {
        const auto* b = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) hsh = (hsh ^ b[i]) * 1099511628211ull;
    };
    for (const Stroke& s : strokes) {
        mix(&s.tool, sizeof s.tool), mix(&s.radius, sizeof s.radius), mix(&s.strength, sizeof s.strength);
        if (!s.pts.empty()) mix(s.pts.data(), s.pts.size() * sizeof(s.pts[0]));
    }
    return "liquify:" + std::to_string(strokes.size()) + ":" + std::to_string(hsh);
}

void LiquifyNode::beginStroke(float u, float v) {
    Stroke s;
    s.tool = std::clamp(paramI(ToolParam), 0, int(Bloat));
    s.radius = paramF(Size);
    s.strength = paramF(Strength);
    s.pts.push_back({u, v});
    strokes.push_back(std::move(s));
}

bool LiquifyNode::extendStroke(float u, float v, int imageW, int imageH, bool hold) {
    if (strokes.empty()) return false;
    Stroke& s = strokes.back();
    const auto& last = s.pts.back();
    const float d = std::hypot((u - last[0]) * imageW, (v - last[1]) * imageH);
    // Push dabs every tenth of the radius, so a stroke drags smoothly.
    if (!hold && d < std::max(s.radius * std::max(imageW, imageH) * 0.1f, 1.0f)) return false;
    s.pts.push_back({u, v});
    return true;
}
