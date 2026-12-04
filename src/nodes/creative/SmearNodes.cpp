// Stylize > smears: Pixel Sort, Smear (drips that keep the brightest or darkest colour), Mask
// Smear (a selection dragged into a trail), Flow Smear (streaks along the picture's edges), and
// the anisotropic Kuwahara filter the Kuwahara node offers.
#include "nodes/creative/Creative.h"

using namespace creative;

namespace {

ParamDesc angleParam(float def) { return ParamDesc::FloatFree("Angle", def, -180.0f, 180.0f); }
// Angle as Blender gives it: 0 points right, 90 up. Returned in pixel axes (y down).
void direction(float deg, float& dx, float& dy) {
    const float a = deg * kDeg;
    dx = std::cos(a), dy = -std::sin(a);
}

// ---------------------------------------------------------------- Pixel Sort

// Kim Asendorf's pixel sorting: along each row (or column), runs of pixels whose brightness (or
// hue...) lies between Low and High are sorted, which smears them into streaks.
class PixelSortNode : public Node {
public:
    enum { Direction, SortBy, Low, High, InvertRange, MaxLength, Breaks, Seed };
    enum { Luminance, Hue, Saturation, Red, Green, Blue };
    REFRACTORY_NODE({"stylize.pixel_sort", "Pixel Sort", "Stylize",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel}, {"Effect Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Enum("Direction", 0, {"Right", "Left", "Down", "Up"}),
                   ParamDesc::Enum("Sort By", Luminance, {"Luminance", "Hue", "Saturation", "Red", "Green", "Blue"}),
                   ParamDesc::Float("Low", 0.25f, 0.0f, 1.0f), ParamDesc::Float("High", 0.8f, 0.0f, 1.0f),
                   ParamDesc::Bool("Invert Range", false), ParamDesc::Float("Max Length", 0.0f, 0.0f, 5000.0f),
                   ParamDesc::Float("Breaks", 0.0f, 0.0f, 1.0f), ParamDesc::Float("Seed", 0.0f, 0.0f, 100.0f)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h;
        const MaskIn mask(in[1], w, h);
        const int dir = paramI(Direction), by = paramI(SortBy);
        const float lo = paramF(Low), hi = paramF(High);
        const bool invert = paramB(InvertRange);
        const int maxLen = paramF(MaxLength) > 0 ? std::max(2, int(px(ctx, paramF(MaxLength)))) : INT32_MAX;
        const float breaks = paramF(Breaks) * 0.05f;
        const uint32_t seed = seedParam(*this, Seed);
        const bool lin = ctx.linear();
        auto key = [&](const float* p) {
            float e[3];
            for (int k = 0; k < 3; ++k) e[k] = encode(lin, p[k]);
            switch (by) {
                case Hue:
                case Saturation: {
                    float hh, s, v;
                    rgbToHsv(std::clamp(e[0], 0.0f, 1.0f), std::clamp(e[1], 0.0f, 1.0f), std::clamp(e[2], 0.0f, 1.0f), hh, s, v);
                    return by == Hue ? hh : s;
                }
                case Red: return e[0];
                case Green: return e[1];
                case Blue: return e[2];
                default: return std::clamp(luminance(e[0], e[1], e[2]), 0.0f, 1.0f);
            }
        };
        auto result = std::make_shared<Image>(*src);
        const bool rowsMode = dir < 2, reverse = dir == 1 || dir == 3;
        const int lines = rowsMode ? h : w, len = rowsMode ? w : h;
        parallelFor(lines, [&](int line) {
            std::vector<size_t> idx(static_cast<size_t>(len));
            std::vector<float> keys(static_cast<size_t>(len));
            std::vector<int> order;
            std::vector<float> buf;
            for (int i = 0; i < len; ++i) {
                const int t = reverse ? len - 1 - i : i;
                const int x = rowsMode ? t : line, y = rowsMode ? line : t;
                idx[size_t(i)] = size_t(y) * w + x;
                keys[size_t(i)] = key(src->pixel(idx[size_t(i)]));
            }
            auto qualifies = [&](int i) {
                const size_t p = idx[size_t(i)];
                const int x = int(p % w), y = int(p / w);
                const bool in = keys[size_t(i)] >= lo && keys[size_t(i)] <= hi;
                return in != invert && mask(x, y) > 0.5f;
            };
            int i = 0;
            while (i < len) {
                if (!qualifies(i)) {
                    ++i;
                    continue;
                }
                int j = i + 1;
                while (j < len && j - i < maxLen && qualifies(j)) {
                    const size_t p = idx[size_t(j)];
                    if (breaks > 0 && rnd(int(p % w), int(p / w), seed, 9) < breaks) break;
                    ++j;
                }
                if (j - i > 1) {
                    order.resize(size_t(j - i));
                    for (int k = 0; k < j - i; ++k) order[size_t(k)] = i + k;
                    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return keys[size_t(a)] < keys[size_t(b)]; });
                    buf.resize(size_t(j - i) * 4);
                    for (int k = 0; k < j - i; ++k) std::copy_n(src->pixel(idx[size_t(order[size_t(k)])]), 4, &buf[size_t(k) * 4]);
                    for (int k = 0; k < j - i; ++k) std::copy_n(&buf[size_t(k) * 4], 4, result->pixel(idx[size_t(i + k)]));
                }
                i = j;
            }
        });
        out[0] = Value(ImagePtr(result));
    }
};

// ---------------------------------------------------------------- Smear

// Drips and streaks: pixels past Threshold leave a trail along Angle for up to Length pixels.
// Lighten keeps the brighter of trail and picture (light runs over dark), Darken the darker,
// and Smear drags the colour over everything below the threshold.
class SmearNode : public Node {
public:
    enum { Angle, Length, Mode, Threshold, Fade };
    enum { Lighten, Darken, Drag };
    REFRACTORY_NODE({"stylize.smear", "Smear", "Stylize",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel}, {"Effect Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {angleParam(-90.0f), ParamDesc::Float("Length", 200.0f, 1.0f, 3000.0f),
                   ParamDesc::Enum("Mode", Lighten, {"Lighten", "Darken", "Smear"}),
                   ParamDesc::Float("Threshold", 0.5f, 0.0f, 1.0f), ParamDesc::Float("Fade", 1.0f, 0.0f, 1.0f)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const MaskIn mask(in[1], src->w, src->h);
        float dx, dy;
        direction(paramF(Angle), dx, dy);
        const float decay = 1.0f / std::max(1.0f, px(ctx, paramF(Length)));
        const int mode = paramI(Mode);
        const float thr = paramF(Threshold), fade = paramF(Fade);
        const bool lin = ctx.linear();
        out[0] = Value(ImagePtr(sweep(*src, dx, dy, [&](int x, int y, const float* s, const Carry& pred, Carry& c, float* d) {
            const float ks = lumaEncoded(lin, s), kp = lumaEncoded(lin, pred.c);
            const float ps = pred.s - decay;
            const bool live = ps > 0;
            const bool brighter = mode == Darken ? ks <= thr : ks >= thr;
            const float m = brighter ? mask(x, y) : 0.0f;
            const float alpha = live ? (1.0f - fade) + fade * ps : 0.0f;
            bool show;
            if (mode == Lighten) show = live && kp > ks;
            else if (mode == Darken) show = live && kp < ks;
            else show = live && m <= 0;
            for (int k = 0; k < 4; ++k) d[k] = show ? s[k] + (pred.c[k] - s[k]) * alpha : s[k];
            // Does this pixel start (or take over) a trail?
            bool take;
            if (mode == Lighten) take = m > 0 && (!live || ks >= kp);
            else if (mode == Darken) take = m > 0 && (!live || ks <= kp);
            else take = m > 0;
            if (take) {
                std::copy_n(s, 4, c.c);
                c.s = m;
            } else {
                std::copy_n(pred.c, 4, c.c);
                c.s = std::max(0.0f, ps);
            }
        })));
    }
};

// ---------------------------------------------------------------- Mask Smear

// Drags the part of the picture a Mask selects along Angle: Stretch pulls its edge into a solid
// trail, Echo leaves copies every Spacing pixels.
class MaskSmearNode : public Node {
public:
    enum { Angle, Length, Mode, Spacing, Fade, OnTop };
    REFRACTORY_NODE({"stylize.mask_smear", "Mask Smear", "Stylize",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel}, {"Effect Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {angleParam(0.0f), ParamDesc::Float("Length", 300.0f, 1.0f, 4000.0f),
                   ParamDesc::Enum("Mode", 0, {"Stretch", "Echo"}),
                   ParamDesc::Float("Spacing", 40.0f, 2.0f, 500.0f).when(Mode, 1),
                   ParamDesc::Float("Fade", 0.5f, 0.0f, 1.0f), ParamDesc::Bool("Original on Top", true)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h;
        const MaskIn mask(in[1], w, h);
        float dx, dy;
        direction(paramF(Angle), dx, dy);
        const float L = std::max(1.0f, px(ctx, paramF(Length)));
        const float fade = paramF(Fade);
        const bool onTop = paramB(OnTop);
        if (paramI(Mode) == 0) {
            const float decay = 1.0f / L;
            out[0] = Value(ImagePtr(sweep(*src, dx, dy, [&](int x, int y, const float* s, const Carry& pred, Carry& c, float* d) {
                const float m = mask(x, y);
                const float ps = pred.s - decay;
                const float a = ps > 0 ? (1.0f - fade) + fade * ps : 0.0f;
                for (int k = 0; k < 4; ++k) d[k] = s[k] + (pred.c[k] - s[k]) * a;
                if (onTop)
                    for (int k = 0; k < 4; ++k) d[k] += (s[k] - d[k]) * m;
                for (int k = 0; k < 4; ++k) c.c[k] = ps > 0 ? pred.c[k] + (s[k] - pred.c[k]) * m : s[k];
                c.s = std::max(m, std::max(0.0f, ps));
            })));
            return;
        }
        const float spacing = std::max(1.0f, px(ctx, paramF(Spacing)));
        const int n = std::clamp(int(L / spacing), 1, 200);
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float* s, float* d) {
            std::copy_n(s, 4, d);
            for (int k = n; k >= 1; --k) {
                const float qx = x + 0.5f - dx * spacing * k, qy = y + 0.5f - dy * spacing * k;
                float c[4];
                sample(*src, qx, qy, c, EdgeTransparent);
                const float a = mask.at(qx, qy, w, h) * c[3] * (1.0f - fade * float(k) / n);
                for (int j = 0; j < 4; ++j) d[j] += (c[j] - d[j]) * a;
            }
            if (onTop) {
                const float m = mask(x, y);
                for (int j = 0; j < 4; ++j) d[j] += (s[j] - d[j]) * m;
            }
        })));
    }
};

// ---------------------------------------------------------------- Flow Smear

// Streaks that follow the picture's own edges (line integral convolution along the edge
// direction), like brushed paint or wind. A Flow channel sets the direction instead (0..1 is a
// full turn), for example from a Noise Texture.
class FlowSmearNode : public Node {
public:
    enum { Length, Smoothness, Mode };
    REFRACTORY_NODE({"stylize.flow_smear", "Flow Smear", "Stylize",
                  {{"Image", PinType::Image}, {"Flow", PinType::Channel}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Float("Length", 40.0f, 1.0f, 300.0f), ParamDesc::Float("Smoothness", 3.0f, 0.5f, 20.0f),
                   ParamDesc::Enum("Mode", 0, {"Average", "Lighten", "Darken"})}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h, mode = paramI(Mode);
        const bool lin = ctx.linear();
        ChannelPtr flowCh = toChannel(in[1]);
        FlowField f;
        if (!flowCh) f = flowField(*src, std::max(0.5f, px(ctx, paramF(Smoothness))), lin);
        const ChannelSampler fs{flowCh ? flowCh.get() : nullptr, w, h};
        auto tangent = [&](float x, float y, float& tx, float& ty) {
            const int ix = std::clamp(int(x), 0, w - 1), iy = std::clamp(int(y), 0, h - 1);
            if (flowCh) {
                const float a = fs(ix, iy) * 2 * kPi;
                tx = std::cos(a), ty = std::sin(a);
            } else {
                const size_t i = size_t(iy) * w + ix;
                tx = f.tx[i], ty = f.ty[i];
            }
        };
        const float half = std::max(1.0f, px(ctx, paramF(Length))) * 0.5f;
        const int steps = std::clamp(int(std::ceil(half)), 1, 48);
        const float step = half / steps;
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float* s, float* d) {
            double acc[4] = {s[0], s[1], s[2], s[3]};
            double wsum = 1.0;
            float best[4] = {s[0], s[1], s[2], s[3]};
            float bestKey = lumaEncoded(lin, s);
            for (int sign = -1; sign <= 1; sign += 2) {
                float pxp = x + 0.5f, pyp = y + 0.5f, tx, ty;
                tangent(pxp, pyp, tx, ty);
                tx *= sign, ty *= sign;
                for (int i = 1; i <= steps; ++i) {
                    pxp += tx * step, pyp += ty * step;
                    if (pxp < 0 || pyp < 0 || pxp >= w || pyp >= h) break;
                    float nx, ny;
                    tangent(pxp, pyp, nx, ny);
                    if (nx * tx + ny * ty < 0) nx = -nx, ny = -ny;  // orientation has no sign: keep going
                    tx = nx, ty = ny;
                    float c[4];
                    sample(*src, pxp, pyp, c);
                    if (mode == 0) {
                        const double wt = 1.0 - double(i) / (steps + 1);
                        for (int k = 0; k < 4; ++k) acc[k] += c[k] * wt;
                        wsum += wt;
                    } else {
                        const float kc = lumaEncoded(lin, c);
                        if (mode == 1 ? kc > bestKey : kc < bestKey) bestKey = kc, std::copy_n(c, 4, best);
                    }
                }
            }
            for (int k = 0; k < 4; ++k) d[k] = mode == 0 ? float(acc[k] / wsum) : best[k];
        })));
    }
};

}  // namespace

namespace creative {

std::shared_ptr<Image> anisotropicKuwahara(const Image& src, float radius, float sharpness, float alignment, bool linear) {
    const int w = src.w, h = src.h;
    const FlowField f = flowField(src, 2.0f, linear);
    const float q = std::clamp(sharpness, 1.0f, 18.0f), alpha = std::max(0.05f, alignment);
    // Sector weights (Kyprianidis et al. 2010, polynomial weighting) on the unit disc.
    const float zeta = 0.33f, zeroCross = 0.58f;
    const float eta = (zeta + std::cos(zeroCross)) / (std::sin(zeroCross) * std::sin(zeroCross));
    const int stride = std::max(1, int(std::round(radius / 10.0f)));
    auto fetch = [&](int x, int y) { return src.pixel(size_t(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)); };
    return nodeutil::mapImage(src, [&](int x, int y, const float* s, float* d) {
        const size_t i = size_t(y) * w + x;
        const float A = f.aniso[i];
        const float a = radius * std::clamp((alpha + A) / alpha, 0.1f, 2.0f);
        const float b = radius * std::clamp(alpha / (alpha + A), 0.1f, 2.0f);
        const float phi = -std::atan2(f.ty[i], f.tx[i]);
        const float cp = std::cos(phi), sp = std::sin(phi);
        // SR maps an offset into the kernel's unit disc.
        const float s00 = cp / a, s01 = -sp / a, s10 = sp / b, s11 = cp / b;
        const int mx = int(std::sqrt(a * a * cp * cp + b * b * sp * sp));
        const int my = int(std::sqrt(a * a * sp * sp + b * b * cp * cp));
        double m[8][4] = {}, sq[8][3] = {};
        for (int oy = -my; oy <= my; oy += stride)
            for (int ox = -mx; ox <= mx; ox += stride) {
                float vx = s00 * ox + s01 * oy, vy = s10 * ox + s11 * oy;
                const float r2 = vx * vx + vy * vy;
                if (r2 > 1.0f) continue;
                const float* c = fetch(x + ox, y + oy);
                float wk[8], sum = 0;
                auto four = [&](float ux, float uy, int base) {
                    const float vxx = zeta - eta * ux * ux, vyy = zeta - eta * uy * uy;
                    float z;
                    z = std::max(0.0f, uy + vxx), wk[base] = z * z;
                    z = std::max(0.0f, -ux + vyy), wk[base + 2] = z * z;
                    z = std::max(0.0f, -uy + vxx), wk[base + 4] = z * z;
                    z = std::max(0.0f, ux + vyy), wk[(base + 6) % 8] = z * z;
                };
                four(vx, vy, 0);
                four(0.70710678f * (vx - vy), 0.70710678f * (vx + vy), 1);
                for (float v : wk) sum += v;
                if (sum <= 0) continue;
                const float g = std::exp(-0.78f * r2) / sum;
                for (int k = 0; k < 8; ++k) {
                    const double wt = wk[k] * g;
                    for (int j = 0; j < 3; ++j) {
                        const float cj = std::isfinite(c[j]) ? c[j] : 0.0f;
                        m[k][j] += cj * wt, sq[k][j] += double(cj) * cj * wt;
                    }
                    m[k][3] += wt;
                }
            }
        // Each sector's mean, weighted by how flat it is: (sigma_min / sigma_k)^q.
        double sig[8], smin = 1e30;
        for (int k = 0; k < 8; ++k) {
            if (m[k][3] <= 0) {
                sig[k] = -1;
                continue;
            }
            double var = 0;
            for (int j = 0; j < 3; ++j) {
                const double mean = m[k][j] / m[k][3];
                var += std::fabs(sq[k][j] / m[k][3] - mean * mean);
            }
            sig[k] = std::sqrt(var) + 1e-6;
            smin = std::min(smin, sig[k]);
        }
        double acc[3] = {0, 0, 0}, wsum = 0;
        for (int k = 0; k < 8; ++k) {
            if (sig[k] < 0) continue;
            const double wt = std::pow(smin / sig[k], double(q));
            for (int j = 0; j < 3; ++j) acc[j] += m[k][j] / m[k][3] * wt;
            wsum += wt;
        }
        for (int j = 0; j < 3; ++j) d[j] = wsum > 0 ? float(acc[j] / wsum) : s[j];
        d[3] = s[3];
    });
}

}  // namespace creative

void registerSmearNodes(NodeRegistry& r) {
    r.add<PixelSortNode>();
    r.add<SmearNode>();
    r.add<MaskSmearNode>();
    r.add<FlowSmearNode>();
}
