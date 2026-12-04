// Distort > warps and cuts: Warp (Twirl, Pinch, Ripple, Wave), Curve Stretch, Glass, Slit-Scan,
// Mosaic, Scramble.
#include <numeric>

#include "core/Curve.h"
#include "nodes/creative/Creative.h"

using namespace creative;

namespace {

ParamDesc centerX(float def = 0.5f) { return ParamDesc::FloatFree("Center X", def, 0.0f, 1.0f); }
ParamDesc centerY(float def = 0.5f) { return ParamDesc::FloatFree("Center Y", def, 0.0f, 1.0f); }

// ---------------------------------------------------------------- Warp

// Photoshop's Distort filters around a point: Twirl turns the middle, Pinch squeezes it in (or
// bulges it out, negative), Ripple sends rings out from it; Wave wobbles the whole image.
class WarpNode : public Node {
public:
    enum { Type, CenterX, CenterY, Radius, Amount, Wavelength, Phase };
    enum { Twirl, Pinch, Ripple, Wave };
    REFRACTORY_NODE({"distort.warp", "Warp", "Distort",
                  {{"Image", PinType::Image}, {"Amount", PinType::Channel, Amount}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Enum("Type", Twirl, {"Twirl", "Pinch", "Ripple", "Wave"}), centerX(), centerY(),
                   ParamDesc::Float("Radius", 0.35f, 0.01f, 2.0f), ParamDesc::Float("Amount", 0.5f, -1.0f, 1.0f),
                   ParamDesc::Float("Wavelength", 80.0f, 2.0f, 1000.0f), ParamDesc::FloatFree("Phase", 0.0f, 0.0f, 1.0f)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h;
        const ChannelPtr amt = channelOr(in[1], paramF(Amount));
        const ChannelSampler sa = paramSampler(*this, 1, amt, w, h);
        const int type = paramI(Type);
        const float cx = paramF(CenterX) * w, cy = paramF(CenterY) * h;
        const float R = std::max(1.0f, paramF(Radius) * std::max(w, h));
        const float lambda = std::max(1.0f, px(ctx, paramF(Wavelength)));
        float phase = paramF(Phase);
        if (!std::isfinite(phase)) phase = 0;
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float*, float* d) {
            const float amount = sa(x, y);
            const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            const float r = std::hypot(dx, dy);
            float qx = x + 0.5f, qy = y + 0.5f;
            if (type == Wave) {
                qx += amount * lambda * 0.5f * std::sin(2 * kPi * ((y + 0.5f) / lambda - phase));
                qy += amount * lambda * 0.5f * std::sin(2 * kPi * ((x + 0.5f) / lambda - phase));
            } else if (r < R && r > 1e-6f) {
                const float rn = r / R, f = 1.0f - rn;
                if (type == Twirl) {
                    const float a = amount * 2 * kPi * f * f, c = std::cos(a), s = std::sin(a);
                    qx = cx + c * dx - s * dy, qy = cy + s * dx + c * dy;
                } else {
                    float k;
                    if (type == Pinch) {
                        k = std::pow(rn, std::exp(-amount * 1.5f)) / rn;
                    } else {
                        const float fall = f * f * (3 - 2 * f);
                        k = (r + amount * 0.5f * lambda * std::sin(2 * kPi * (r / lambda - phase)) * fall) / r;
                    }
                    qx = cx + dx * k, qy = cy + dy * k;
                }
            }
            sample(*src, qx, qy, d);
        })));
    }
};

// ---------------------------------------------------------------- Curve Stretch

// Remaps positions through curves: the Horizontal curve says which column (0..1) each column
// shows, the Vertical one which row. A steep part of the curve squeezes, a flat part stretches.
class CurveStretchNode : public Node {
public:
    enum { Axis, Curves };
    REFRACTORY_NODE({"distort.curve_stretch", "Curve Stretch", "Distort",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Enum("Axis", 0, {"Horizontal", "Vertical", "Both"}),
                   ParamDesc::CurveKeys("Curves", {"x:Horizontal", "y:Vertical"},
                                        nlohmann::json{{"x", {{0.0, 0.0}, {1.0, 1.0}}}, {"y", {{0.0, 0.0}, {1.0, 1.0}}}})}})
    void evaluate(EvalContext&, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h, axis = paramI(Axis);
        auto lut = [&](const char* key) {
            const nlohmann::json& c = params[Curves];
            return curveLut(curveFromJson(c.is_object() && c.contains(key) ? c[key] : nlohmann::json()), 4096);
        };
        const std::vector<float> lx = lut("x"), ly = lut("y");
        const bool sx = axis != 1, sy = axis != 0;
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float*, float* d) {
            const float u = (x + 0.5f) / w, v = (y + 0.5f) / h;
            sample(*src, (sx ? lutLookup(lx, u) : u) * w, (sy ? lutLookup(ly, v) : v) * h, d);
        })));
    }
};

// ---------------------------------------------------------------- Glass

// Looking through textured glass: Reeded (fluted strips, each showing a squeezed slice of what
// is behind), Blocks (glass bricks), Waves (rippled glass) or a Sphere lens.
class GlassNode : public Node {
public:
    enum { Type, Size, Angle, Refraction, Dispersion, Frost, Highlight, CenterX, CenterY, Radius };
    enum { Reeded, Blocks, Waves, Sphere };
    REFRACTORY_NODE({"distort.glass", "Glass", "Distort",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Enum("Type", Reeded, {"Reeded", "Blocks", "Waves", "Sphere"}),
                   ParamDesc::Float("Size", 40.0f, 2.0f, 1000.0f), ParamDesc::FloatFree("Angle", 0.0f, -180.0f, 180.0f),
                   ParamDesc::Float("Refraction", 1.0f, 0.0f, 4.0f), ParamDesc::Float("Dispersion", 0.1f, 0.0f, 1.0f),
                   ParamDesc::Float("Frost", 0.0f, 0.0f, 40.0f), ParamDesc::Float("Highlight", 0.2f, 0.0f, 1.0f),
                   centerX().when(Type, Sphere), centerY().when(Type, Sphere),
                   ParamDesc::Float("Radius", 0.35f, 0.01f, 1.5f).when(Type, Sphere)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h, type = paramI(Type);
        const float S = std::max(1.0f, px(ctx, paramF(Size)));
        const float a = paramF(Angle) * kDeg, nx = std::cos(a), ny = std::sin(a);
        const float refr = paramF(Refraction), disp = paramF(Dispersion), frost = px(ctx, paramF(Frost));
        const float hl = paramF(Highlight);
        const float cx = paramF(CenterX) * w, cy = paramF(CenterY) * h;
        const float R = std::max(1.0f, paramF(Radius) * std::max(w, h));
        // A flute's profile: offset (in flute widths) and its slope for shading, from 0..1 across.
        auto flute = [&](float t, float& slope) {
            const float f = t - std::floor(t), s = 2 * f - 1;
            slope = s;
            return refr * 0.5f * (s + 0.3f * s * s * s) / 1.3f;
        };
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float*, float* d) {
            const float px0 = x + 0.5f, py0 = y + 0.5f;
            float ox = 0, oy = 0, shade = 0, spec = 0;
            if (type == Sphere) {
                const float dx = px0 - cx, dy = py0 - cy, rn = std::hypot(dx, dy) / R;
                if (rn < 1) {
                    const float z = std::sqrt(1 - rn * rn), k = 1.0f / (1.0f + refr * z) - 1.0f;
                    ox = dx * k, oy = dy * k;
                    // A light from the upper left.
                    const float l = (-0.4f * dx / R - 0.5f * dy / R + 0.77f * z) / 1.0f;
                    spec = std::pow(std::max(0.0f, l), 24.0f);
                    shade = (1 - z) * 0.5f;
                }
            } else {
                const float u = (px0 * nx + py0 * ny) / S;
                float slope = 0;
                if (type == Waves) {
                    const float o = refr * 0.25f * std::sin(2 * kPi * u);
                    slope = std::cos(2 * kPi * u);
                    ox = -o * S * nx, oy = -o * S * ny;
                    shade = 0.15f * (1 - slope);
                    spec = std::pow(std::max(0.0f, slope), 30.0f);
                } else {
                    const float o = flute(u, slope);
                    ox = o * S * nx, oy = o * S * ny;
                    shade = slope * slope;
                    spec = std::pow(std::max(0.0f, 1.0f - std::fabs(slope + 0.45f) * 4.0f), 2.0f);
                    if (type == Blocks) {
                        float slope2;
                        const float v = (-px0 * ny + py0 * nx) / S, o2 = flute(v, slope2);
                        ox += -o2 * S * ny, oy += o2 * S * nx;
                        shade = std::max(shade, slope2 * slope2);
                        spec = std::max(spec, std::pow(std::max(0.0f, 1.0f - std::fabs(slope2 + 0.45f) * 4.0f), 2.0f));
                    }
                }
            }
            if (frost > 0) {
                ox += (rnd(x, y, 7) * 2 - 1) * frost;
                oy += (rnd(x, y, 7, 1) * 2 - 1) * frost;
            }
            if (disp > 0) {
                float c[4];
                for (int k = 0; k < 3; ++k) {
                    const float m = 1.0f + (1 - k) * disp;  // red bends least... and blue most
                    sample(*src, px0 + ox * m, py0 + oy * m, c);
                    d[k] = c[k];
                    if (k == 1) d[3] = c[3];
                }
            } else {
                sample(*src, px0 + ox, py0 + oy, d);
            }
            for (int k = 0; k < 3; ++k) d[k] = d[k] * (1.0f - 0.35f * hl * shade) + hl * spec * 0.6f;
        })));
    }
};

// ---------------------------------------------------------------- Slit-Scan

// One column (or row) of pixels stretched across the image, as a slit-scan camera smears what
// passes its slit. Wobble moves the slit along its length for wavy streaks; Length stops the
// streaks short of the edge (appended 2026-12-04: 1, its default, is the old to-the-edge look).
class SlitScanNode : public Node {
public:
    enum { Direction, Position, Side, Wobble, WobbleScale, Fade, Seed, Length };
    REFRACTORY_NODE({"distort.slit_scan", "Slit-Scan", "Distort",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Enum("Direction", 0, {"Horizontal", "Vertical"}), ParamDesc::Float("Position", 0.5f, 0.0f, 1.0f),
                   ParamDesc::Enum("Side", 0, {"After", "Before", "Both"}), ParamDesc::Float("Wobble", 0.0f, 0.0f, 500.0f),
                   ParamDesc::Float("Wobble Scale", 4.0f, 0.1f, 50.0f), ParamDesc::Float("Fade", 0.0f, 0.0f, 1.0f),
                   ParamDesc::Float("Seed", 0.0f, 0.0f, 100.0f), ParamDesc::Float("Length", 1.0f, 0.0f, 1.0f)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const bool vert = paramI(Direction) == 1;
        const int w = src->w, h = src->h;
        const int len = vert ? h : w, across = vert ? w : h;
        const float slit = paramF(Position) * len;
        const float length = paramF(Length) * len;  // how far the streaks reach from the slit
        const int side = paramI(Side);
        const float wob = px(ctx, paramF(Wobble)), scale = paramF(WobbleScale), fade = paramF(Fade);
        const uint32_t seed = seedParam(*this, Seed);
        // The slit's offset along each line across it.
        std::vector<float> off(size_t(std::max(1, across)));
        for (int i = 0; i < across; ++i)
            off[size_t(i)] = wob > 0 ? (noise::fbm((i + 0.5f) / across * scale, 0.37f, 2.0f, 0.5f, 2.0f, seed) - 0.5f) * 2 * wob : 0;
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float* s, float* d) {
            const float along = (vert ? y : x) + 0.5f;
            const int line = vert ? x : y;
            const bool after = along >= slit;
            const float dist = std::fabs(along - slit);
            if ((side == 0 && !after) || (side == 1 && after) || dist > length) {
                for (int k = 0; k < 4; ++k) d[k] = s[k];
                return;
            }
            const float p = slit + off[size_t(line)];
            if (vert) sample(*src, x + 0.5f, p, d);
            else sample(*src, p, y + 0.5f, d);
            if (fade > 0) {
                const float reach = std::min(after ? len - slit : slit, length);
                const float t = reach > 0 ? std::min(dist / reach, 1.0f) : 0;
                const float a = std::clamp(1.0f - fade * t, 0.0f, 1.0f);
                for (int k = 0; k < 4; ++k) d[k] = s[k] + (d[k] - s[k]) * a;
            }
        })));
    }
};

// ---------------------------------------------------------------- Mosaic

// Cuts the picture into cells (Voronoi shards, triangles, hexagons or squares) and nudges each
// one: moved, turned and scaled at random, with grout between them.
class MosaicNode : public Node {
public:
    enum { Pattern, CellSize, Offset, Rotation, Scale, Gap, GapColor, TransparentGap, Flat, Seed };
    enum { Voronoi, Triangles, Hexagons, Squares };
    REFRACTORY_NODE({"distort.mosaic", "Mosaic", "Distort",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Enum("Pattern", Voronoi, {"Voronoi", "Triangles", "Hexagons", "Squares"}),
                   ParamDesc::Float("Cell Size", 60.0f, 4.0f, 1000.0f), ParamDesc::Float("Offset", 0.25f, 0.0f, 2.0f),
                   ParamDesc::Float("Rotation", 15.0f, 0.0f, 180.0f), ParamDesc::Float("Scale", 0.15f, 0.0f, 1.0f),
                   ParamDesc::Float("Gap", 2.0f, 0.0f, 50.0f), ParamDesc::Color("Gap Color", 0.02f, 0.02f, 0.02f),
                   ParamDesc::Bool("Transparent Gap", false), ParamDesc::Bool("Flat", false),
                   ParamDesc::Float("Seed", 0.0f, 0.0f, 100.0f)}})

    struct Cell {
        int ix = 0, iy = 0;
        float cx = 0, cy = 0;  // centre, pixels
        float border = 1e9f;   // distance to the cell's edge, pixels
    };
    static Cell cellAt(int pattern, float x, float y, float S, uint32_t seed) {
        Cell c;
        const float qx = x / S, qy = y / S;
        if (pattern == Squares || pattern == Triangles) {
            const float fx0 = std::floor(qx), fy0 = std::floor(qy);
            const float fx = qx - fx0, fy = qy - fy0;
            c.ix = int(fx0), c.iy = int(fy0);
            if (pattern == Squares) {
                c.cx = (fx0 + 0.5f) * S, c.cy = (fy0 + 0.5f) * S;
                c.border = std::min(std::min(fx, 1 - fx), std::min(fy, 1 - fy)) * S;
            } else {
                const bool lower = fx > fy;
                c.ix = c.ix * 2 + (lower ? 1 : 0);
                c.cx = (fx0 + (lower ? 2.0f / 3 : 1.0f / 3)) * S, c.cy = (fy0 + (lower ? 1.0f / 3 : 2.0f / 3)) * S;
                const float diag = std::fabs(fx - fy) * 0.70710678f;
                c.border = (lower ? std::min(std::min(fy, 1 - fx), diag) : std::min(std::min(fx, 1 - fy), diag)) * S;
            }
            return c;
        }
        // Nearest and second nearest site: the border is about half their difference.
        float d1 = 1e9f, d2 = 1e9f;
        auto consider = [&](float sx, float sy, int ix, int iy) {
            const float dd = std::hypot(sx - qx, sy - qy);
            if (dd < d1) {
                d2 = d1, d1 = dd;
                c.ix = ix, c.iy = iy, c.cx = sx * S, c.cy = sy * S;
            } else if (dd < d2) {
                d2 = dd;
            }
        };
        if (pattern == Hexagons) {
            // Two rectangular lattices, the second offset by half a cell, make a hexagonal one.
            const float rowH = 1.7320508f;
            const int bi = int(std::floor(qx)), bj = int(std::floor(qy / rowH));
            for (int j = -1; j <= 2; ++j)
                for (int i = -1; i <= 2; ++i) {
                    consider(float(bi + i), (bj + j) * rowH, (bi + i) * 2, bj + j);
                    consider(bi + i + 0.5f, (bj + j + 0.5f) * rowH, (bi + i) * 2 + 1, bj + j);
                }
        } else {
            const int bi = int(std::floor(qx)), bj = int(std::floor(qy));
            for (int j = -1; j <= 1; ++j)
                for (int i = -1; i <= 1; ++i) {
                    const int ix = bi + i, iy = bj + j;
                    consider(ix + 0.1f + 0.8f * rnd(ix, iy, seed, 1), iy + 0.1f + 0.8f * rnd(ix, iy, seed, 2), ix, iy);
                }
        }
        c.border = (d2 - d1) * 0.5f * S;
        return c;
    }

    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int pattern = paramI(Pattern);
        const float S = std::max(2.0f, px(ctx, paramF(CellSize)));
        const float offJ = paramF(Offset) * S, rotJ = paramF(Rotation) * kDeg, scJ = paramF(Scale);
        const float gap = px(ctx, paramF(Gap)) * 0.5f;
        float gc[3];
        paramC(GapColor, gc);
        const bool clear = paramB(TransparentGap), flat = paramB(Flat);
        const uint32_t seed = seedParam(*this, Seed);
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float*, float* d) {
            const float px0 = x + 0.5f, py0 = y + 0.5f;
            const Cell c = cellAt(pattern, px0, py0, S, seed);
            const float a = (rnd(c.ix, c.iy, seed, 3) * 2 - 1) * rotJ;
            const float sc = std::max(0.1f, 1.0f + (rnd(c.ix, c.iy, seed, 4) * 2 - 1) * scJ);
            const float ox = (rnd(c.ix, c.iy, seed, 5) * 2 - 1) * offJ, oy = (rnd(c.ix, c.iy, seed, 6) * 2 - 1) * offJ;
            float lx = flat ? 0 : (px0 - c.cx) / sc, ly = flat ? 0 : (py0 - c.cy) / sc;
            const float ca = std::cos(a), sa = std::sin(a);
            sample(*src, c.cx + ox + ca * lx - sa * ly, c.cy + oy + sa * lx + ca * ly, d);
            if (gap > 0) {
                const float cover = std::clamp(c.border - gap + 0.5f, 0.0f, 1.0f);
                if (clear) {
                    d[3] *= cover;
                } else {
                    for (int k = 0; k < 3; ++k) d[k] = gc[k] + (d[k] - gc[k]) * cover;
                    d[3] = 1 + (d[3] - 1) * cover;
                }
            }
        })));
    }
};

// ---------------------------------------------------------------- Scramble

// Cuts the image into a grid and shuffles, turns or flips a share (Amount) of the tiles.
class ScrambleNode : public Node {
public:
    enum { Columns, Rows, Amount, Mode, Seed };
    enum { Shuffle, Rotate, FlipMode, All };
    REFRACTORY_NODE({"distort.scramble", "Scramble", "Distort",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Int("Columns", 8, 1, 64), ParamDesc::Int("Rows", 8, 1, 64),
                   ParamDesc::Float("Amount", 0.5f, 0.0f, 1.0f), ParamDesc::Enum("Mode", Shuffle, {"Shuffle", "Rotate", "Flip", "All"}),
                   ParamDesc::Float("Seed", 0.0f, 0.0f, 100.0f)}})
    void evaluate(EvalContext&, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h;
        const int cols = std::clamp(paramI(Columns), 1, 64), rows = std::clamp(paramI(Rows), 1, 64);
        const float amount = paramF(Amount);
        const int mode = paramI(Mode);
        const uint32_t seed = seedParam(*this, Seed);
        const int n = cols * rows;
        std::vector<int> from(static_cast<size_t>(n)), turn(static_cast<size_t>(n), 0), flip(static_cast<size_t>(n), 0);
        std::iota(from.begin(), from.end(), 0);
        std::vector<int> picked;
        for (int i = 0; i < n; ++i)
            if (rnd(i, 0, seed, 1) < amount) picked.push_back(i);
        if (mode == Shuffle || mode == All) {
            // Fisher-Yates over the picked tiles, with the seed's own sequence.
            std::vector<int> perm = picked;
            for (int i = int(perm.size()) - 1; i > 0; --i) std::swap(perm[size_t(i)], perm[size_t(std::min(i, int(rnd(i, 1, seed, 2) * (i + 1))))]);
            for (size_t i = 0; i < picked.size(); ++i) from[size_t(picked[i])] = perm[i];
        }
        for (int i : picked) {
            if (mode == Rotate || mode == All) turn[size_t(i)] = 1 + std::min(2, int(rnd(i, 2, seed, 3) * 3));
            if (mode == FlipMode || mode == All) flip[size_t(i)] = 1 + std::min(2, int(rnd(i, 3, seed, 4) * 3));
        }
        const float tw = float(w) / cols, th = float(h) / rows;
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float*, float* d) {
            const int tx = std::min(cols - 1, int((x + 0.5f) / tw)), ty = std::min(rows - 1, int((y + 0.5f) / th));
            const int t = ty * cols + tx;
            float fx = (x + 0.5f) / tw - tx, fy = (y + 0.5f) / th - ty;
            for (int k = 0; k < turn[size_t(t)]; ++k) {  // quarter turns, squeezed to the tile
                const float nx = fy, ny = 1 - fx;
                fx = nx, fy = ny;
            }
            if (flip[size_t(t)] & 1) fx = 1 - fx;
            if (flip[size_t(t)] & 2) fy = 1 - fy;
            const int sx = from[size_t(t)] % cols, sy = from[size_t(t)] / cols;
            // Stay inside the source tile: bilinear taps across its edge would bleed a neighbour.
            const float qx = std::clamp((sx + fx) * tw, sx * tw + 0.5f, (sx + 1) * tw - 0.5f);
            const float qy = std::clamp((sy + fy) * th, sy * th + 0.5f, (sy + 1) * th - 0.5f);
            sample(*src, qx, qy, d);
        })));
    }
};

}  // namespace

void registerWarpNodes(NodeRegistry& r) {
    r.add<WarpNode>();
    r.add<CurveStretchNode>();
    r.add<GlassNode>();
    r.add<SlitScanNode>();
    r.add<MosaicNode>();
    r.add<ScrambleNode>();
}
