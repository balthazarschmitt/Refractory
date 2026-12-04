#pragma once
// Shared pieces of the creative nodes (Distort and Stylize menus): sampling with edge modes,
// blend modes for stacked copies, perceptual values for thresholds, and a directional sweep
// for smears.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "core/ColorMath.h"
#include "core/Noise.h"
#include "nodes/ImageOps.h"
#include "nodes/NodeUtil.h"

namespace creative {

using namespace nodeutil;
using namespace colormath;

constexpr float kPi = 3.14159265f;
constexpr float kDeg = kPi / 180.0f;

// What a sample past the image's edge gives.
enum Edge { EdgeClamp = 0, EdgeTransparent, EdgeRepeat, EdgeMirror };

inline float wrapCoord(float v, float size) {
    v = std::fmod(v, size);
    return v < 0 ? v + size : v;
}
inline float mirrorCoord(float v, float size) {
    const float p = wrapCoord(v, 2.0f * size);
    return p < size ? p : 2.0f * size - p;
}

// Bilinear sample at pixel position (x, y) (pixel centres at +0.5), with an edge mode.
inline void sample(const Image& img, float x, float y, float out[4], int edge = EdgeClamp) {
    if (!std::isfinite(x) || !std::isfinite(y)) x = y = 0.0f;
    if (edge == EdgeRepeat) x = wrapCoord(x, float(img.w)), y = wrapCoord(y, float(img.h));
    else if (edge == EdgeMirror) x = mirrorCoord(x, float(img.w)), y = mirrorCoord(y, float(img.h));
    imageops::sampleBilinear(img, x, y, out, edge == EdgeTransparent);
}

// Uniform hash in [0, 1).
inline float rnd(int x, int y, uint32_t seed, uint32_t salt = 0) { return noise::hashFloat(x, y, seed, salt); }
inline uint32_t seedParam(const Node& n, int param) { return uint32_t(std::max(0, int(std::round(n.paramF(param))))); }

// Thresholds, sorting keys and print screens work on display-encoded values, as the eye sees
// them: scene-linear projects encode first.
inline float encode(bool linear, float v) { return linear ? linearToSrgb(std::clamp(v, 0.0f, 1.0f)) : v; }
inline float decode(bool linear, float v) { return linear ? srgbToLinear(v) : v; }
inline float lumaEncoded(bool linear, const float* p) {
    return encode(linear, std::clamp(luminance(p[0], p[1], p[2]), 0.0f, 1.0f));
}

// sRGB hex colour (presets) in the working space.
inline void hexColor(bool linear, uint32_t hex, float out[3]) {
    const float c[3] = {((hex >> 16) & 255) / 255.0f, ((hex >> 8) & 255) / 255.0f, (hex & 255) / 255.0f};
    for (int k = 0; k < 3; ++k) out[k] = decode(linear, c[k]);
}

// Blend modes for stacked copies (Step and Repeat, Echo).
enum Blend { BlendOver = 0, BlendAdd, BlendScreen, BlendMultiply, BlendDifference, BlendLighten, BlendDarken };
inline const std::vector<std::string>& blendNames() {
    static const std::vector<std::string> n = {"Over", "Add", "Screen", "Multiply", "Difference", "Lighten", "Darken"};
    return n;
}
inline float blendChannel(int mode, float a, float b) {
    switch (mode) {
        case BlendAdd: return a + b;
        case BlendScreen: return 1.0f - (1.0f - a) * (1.0f - b);
        case BlendMultiply: return a * b;
        case BlendDifference: return std::fabs(a - b);
        case BlendLighten: return std::max(a, b);
        case BlendDarken: return std::min(a, b);
        default: return b;
    }
}
// dst = dst blended with src at opacity `a` (src's own alpha included by the caller).
inline void blendOnto(int mode, float* dst, const float* src, float a) {
    if (a <= 0.0f) return;
    for (int k = 0; k < 3; ++k) dst[k] += (blendChannel(mode, dst[k], src[k]) - dst[k]) * a;
    dst[3] = dst[3] + (1.0f - dst[3]) * a;
}

// Mask input of a node: a sampler, or null when the pin is unconnected (no mask: everything).
struct MaskIn {
    ChannelPtr ch;
    ChannelSampler s{nullptr, 1, 1};
    bool any = false;
    MaskIn(const Value& v, int w, int h) {
        ch = toChannel(v);
        if (ch) any = true, s = ChannelSampler{ch.get(), w, h, 0.0f, 1.0f};
    }
    float operator()(int x, int y) const { return any ? s(x, y) : 1.0f; }
    // Bilinear at a pixel position (for masks moved with the picture).
    float at(float x, float y, int w, int h) const {
        if (!any) return 1.0f;
        if (ch->constant) return std::clamp(ch->value, 0.0f, 1.0f);
        if (ch->w != w || ch->h != h) return (*this)(std::clamp(int(x), 0, w - 1), std::clamp(int(y), 0, h - 1));
        if (x < 0 || y < 0 || x > w || y > h) return 0.0f;
        const float v = imageops::sampleBilinear(ch->data, w, h, x - 0.5f, y - 0.5f);
        return std::isnan(v) ? 0.0f : std::clamp(v, 0.0f, 1.0f);
    }
};

// Copies of an image transposed (x <-> y), so sweeps along x can run as sweeps along y.
inline std::shared_ptr<Image> transposed(const Image& src) {
    auto out = std::make_shared<Image>(src.h, src.w);
    parallelFor(src.w, [&](int x) {
        for (int y = 0; y < src.h; ++y) {
            const float* s = src.pixel(size_t(y) * src.w + x);
            float* d = out->pixel(size_t(x) * src.h + y);
            d[0] = s[0], d[1] = s[1], d[2] = s[2], d[3] = s[3];
        }
    });
    return out;
}
inline std::vector<float> transposed(const std::vector<float>& c, int w, int h) {
    std::vector<float> out(c.size());
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) out[size_t(x) * h + y] = c[size_t(y) * w + x];
    return out;
}

// State carried along a sweep: a colour and how much of it is left (0 none).
struct Carry {
    float c[4] = {0, 0, 0, 0};
    float s = 0.0f;
};

// Sweeps rows top to bottom (down) or bottom to top, so each pixel sees its predecessor one row
// back along a direction with `slope` pixels of x per row. fn(x, y, pred, out): pred is the
// predecessor's carry interpolated between its two neighbours (s = 0 past the image), and fn
// writes the pixel's own carry to `out`. Rows run one after another, the pixels of a row in
// parallel, so the cost is one pass over the image whatever the length of the trails.
template <typename Fn>
void sweepRows(int w, int h, bool down, float slope, std::vector<Carry>& carry, Fn&& fn) {
    carry.assign(size_t(w) * h, Carry{});
    for (int i = 0; i < h; ++i) {
        const int y = down ? i : h - 1 - i;
        const int py = down ? y - 1 : y + 1;
        parallelFor((w + 255) / 256, [&](int chunk) {
            const int x0 = chunk * 256, x1 = std::min(w, x0 + 256);
            for (int x = x0; x < x1; ++x) {
                Carry pred;
                if (i > 0) {
                    const float px = x - slope;
                    const int xa = int(std::floor(px));
                    const float t = px - xa;
                    const Carry* row = carry.data() + size_t(py) * w;
                    const Carry* a = xa >= 0 && xa < w ? &row[xa] : nullptr;
                    const Carry* b = xa + 1 >= 0 && xa + 1 < w ? &row[xa + 1] : nullptr;
                    const float wa = a ? 1.0f - t : 0.0f, wb = b ? t : 0.0f;
                    if (wa + wb > 0) {
                        for (int k = 0; k < 4; ++k) pred.c[k] = ((a ? a->c[k] * wa : 0) + (b ? b->c[k] * wb : 0)) / (wa + wb);
                        // Strength fades in at the image edge rather than jumping.
                        pred.s = (a ? a->s * wa : 0) + (b ? b->s * wb : 0);
                    }
                }
                fn(x, y, pred, carry[size_t(y) * w + x]);
            }
        });
    }
}

// Runs a sweep along any direction (dx, dy in pixels, y down) over an image: the image is
// transposed when the direction is mostly horizontal, so the sweep runs along rows. fn gets the
// pixel's coordinates in the oriented image, the source pixel, the predecessor's carry and
// returns the output pixel through `outPx` and the new carry through `out`.
// Returns the output image in the original orientation.
template <typename Fn>
std::shared_ptr<Image> sweep(const Image& src, float dx, float dy, Fn&& fn) {
    const bool horiz = std::fabs(dx) > std::fabs(dy);
    std::shared_ptr<Image> tmp;
    const Image* s = &src;
    if (horiz) {
        tmp = transposed(src);
        s = tmp.get();
        std::swap(dx, dy);
    }
    if (std::fabs(dy) < 1e-6f) dy = 1.0f;
    const bool down = dy > 0;
    const float slope = dx / std::fabs(dy);
    auto out = std::make_shared<Image>(s->w, s->h);
    std::vector<Carry> carry;
    sweepRows(s->w, s->h, down, slope, carry, [&](int x, int y, const Carry& pred, Carry& c) {
        const size_t i = size_t(y) * s->w + x;
        // Coordinates in the original image, for masks and maps.
        const int ox = horiz ? y : x, oy = horiz ? x : y;
        fn(ox, oy, s->pixel(i), pred, c, out->pixel(i));
    });
    return horiz ? transposed(*out) : out;
}

// The local orientation of a picture's edges: per pixel, the unit vector along the edges
// (tangent) and how strongly oriented the neighbourhood is (0 flat or isotropic .. 1 a clean
// edge). From the structure tensor of the encoded luminance, smoothed by `sigma` pixels.
struct FlowField {
    int w = 0, h = 0;
    std::vector<float> tx, ty, aniso, lambda1, lambda2;
};
inline FlowField flowField(const Image& src, float sigma, bool linear) {
    FlowField f;
    const int w = src.w, h = src.h;
    f.w = w, f.h = h;
    std::vector<float> lum(size_t(w) * h);
    parallelFor(h, [&](int y) {
        for (int x = 0; x < w; ++x) lum[size_t(y) * w + x] = lumaEncoded(linear, src.pixel(size_t(y) * w + x));
    });
    std::vector<float> exx(lum.size()), exy(lum.size()), eyy(lum.size());
    auto L = [&](int x, int y) { return lum[size_t(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)]; };
    parallelFor(h, [&](int y) {
        for (int x = 0; x < w; ++x) {
            // Sobel.
            const float gx = (L(x + 1, y - 1) + 2 * L(x + 1, y) + L(x + 1, y + 1) - L(x - 1, y - 1) - 2 * L(x - 1, y) - L(x - 1, y + 1)) * 0.25f;
            const float gy = (L(x - 1, y + 1) + 2 * L(x, y + 1) + L(x + 1, y + 1) - L(x - 1, y - 1) - 2 * L(x, y - 1) - L(x + 1, y - 1)) * 0.25f;
            const size_t i = size_t(y) * w + x;
            exx[i] = gx * gx, exy[i] = gx * gy, eyy[i] = gy * gy;
        }
    });
    if (sigma > 0.3f) {
        imageops::blurChannel(exx, w, h, sigma, sigma);
        imageops::blurChannel(exy, w, h, sigma, sigma);
        imageops::blurChannel(eyy, w, h, sigma, sigma);
    }
    f.tx.resize(lum.size()), f.ty.resize(lum.size()), f.aniso.resize(lum.size());
    f.lambda1.resize(lum.size()), f.lambda2.resize(lum.size());
    parallelFor(h, [&](int y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * w + x;
            const float E = exx[i], F = exy[i], G = eyy[i];
            const float root = std::sqrt((E - G) * (E - G) + 4 * F * F);
            const float l1 = 0.5f * (E + G + root), l2 = 0.5f * (E + G - root);
            // The eigenvector of the smaller eigenvalue runs along the edge.
            float vx = l1 - E, vy = -F;
            float len = std::hypot(vx, vy);
            if (len < 1e-12f) vx = 0, vy = 1, len = 1;
            f.tx[i] = vx / len, f.ty[i] = vy / len;
            f.aniso[i] = l1 + l2 > 1e-12f ? (l1 - l2) / (l1 + l2) : 0.0f;
            f.lambda1[i] = l1, f.lambda2[i] = l2;
        }
    });
    return f;
}

// Box average of an image over cells of cw x ch pixels (for print screens and ASCII cells).
inline std::shared_ptr<Image> cellAverage(const Image& src, int cw, int ch, int& cols, int& rows) {
    cw = std::max(1, cw), ch = std::max(1, ch);
    cols = (src.w + cw - 1) / cw, rows = (src.h + ch - 1) / ch;
    auto out = std::make_shared<Image>(cols, rows);
    parallelFor(rows, [&](int cy) {
        for (int cx = 0; cx < cols; ++cx) {
            double s[4] = {0, 0, 0, 0};
            int n = 0;
            for (int y = cy * ch; y < std::min(src.h, (cy + 1) * ch); ++y)
                for (int x = cx * cw; x < std::min(src.w, (cx + 1) * cw); ++x, ++n) {
                    const float* p = src.pixel(size_t(y) * src.w + x);
                    for (int k = 0; k < 4; ++k) s[k] += std::isfinite(p[k]) ? p[k] : 0.0f;
                }
            float* d = out->pixel(size_t(cy) * cols + cx);
            for (int k = 0; k < 4; ++k) d[k] = n ? float(s[k] / n) : 0.0f;
        }
    });
    return out;
}

// A param size in full-resolution pixels, at the evaluation's scale.
inline float px(const EvalContext& ctx, float v) { return v * ctx.scale; }

}  // namespace creative

namespace creative {
// Kyprianidis' anisotropic Kuwahara filter (polynomial sector weights): painterly strokes that
// follow the picture's edges. radius in pixels, sharpness (q) 1..18, alignment (alpha) how
// strongly the kernel stretches along edges. Implemented in SmearNodes.cpp; used by Kuwahara.
std::shared_ptr<Image> anisotropicKuwahara(const Image& src, float radius, float sharpness, float alignment, bool linear);
}  // namespace creative
