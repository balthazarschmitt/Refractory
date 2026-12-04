// Distort > repeats: Step and Repeat, Echo, Tile, Droste, Kaleidoscope, Mirror, Polar Coordinates.
// Positions (Center X/Y, Region X/Y) are fractions of the image (0..1 across and down), so the
// viewer's handles and the preview match the export; offsets are full-resolution pixels.
#include "nodes/creative/Creative.h"

using namespace creative;

namespace {

ParamDesc centerX(float def = 0.5f) { return ParamDesc::FloatFree("Center X", def, 0.0f, 1.0f); }
ParamDesc centerY(float def = 0.5f) { return ParamDesc::FloatFree("Center Y", def, 0.0f, 1.0f); }

// ---------------------------------------------------------------- Step and Repeat / Echo

// Copies of the image (or of the part a Mask selects), each one step further along: moved by
// Offset, scaled by Scale and turned by Rotation about the centre, all compounding per copy.
// Step and Repeat lays copies out in a row; Echo nests them for tunnels and feedback trails.
class RepeatBase : public Node {
protected:
    enum { Copies, OffsetX, OffsetY, Scale, Rotation, CenterX, CenterY, Fade, BlendMode, Order };
    static std::vector<ParamDesc> makeParams(int copies, float ox, float scale, float rot, int blend, int order) {
        return {ParamDesc::Int("Copies", copies, 1, 50),
                ParamDesc::FloatFree("Offset X", ox, -500.0f, 500.0f),
                ParamDesc::FloatFree("Offset Y", 0.0f, -500.0f, 500.0f),
                ParamDesc::Float("Scale", scale, 0.1f, 2.0f),
                ParamDesc::Float("Rotation", rot, -180.0f, 180.0f),
                centerX(),
                centerY(),
                ParamDesc::Float("Fade", 0.0f, 0.0f, 1.0f),
                ParamDesc::Enum("Blend", blend, blendNames()),
                ParamDesc::Enum("Order", order, {"In Front", "Behind"})};
    }

public:
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h;
        const MaskIn mask(in[1], w, h);
        const int n = std::clamp(paramI(Copies), 1, 50);
        const float ox = px(ctx, paramF(OffsetX)), oy = px(ctx, paramF(OffsetY));
        const float sc = std::clamp(paramF(Scale), 0.1f, 2.0f), rot = paramF(Rotation) * kDeg;
        const float cx = paramF(CenterX) * w, cy = paramF(CenterY) * h;
        const float fade = paramF(Fade);
        const int mode = paramI(BlendMode);
        const bool behind = paramI(Order) == 1;
        // Inverse of copy k's transform: q = c + R(-k rot) (p - c - k off) / s^k.
        struct Inv {
            float c, s, k, tx, ty, opacity;
        };
        std::vector<Inv> inv(size_t(n) + 1);
        for (int k = 1; k <= n; ++k) {
            const float a = -k * rot, f = std::pow(sc, -float(k));
            inv[k] = {std::cos(a) * f, std::sin(a) * f, float(k), k * ox, k * oy, 1.0f - fade * float(k) / n};
        }
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float* s, float* d) {
            for (int c = 0; c < 4; ++c) d[c] = s[c];
            const float px0 = x + 0.5f, py0 = y + 0.5f;
            auto stamp = [&](int k) {
                const Inv& t = inv[k];
                const float dx = px0 - cx - t.tx, dy = py0 - cy - t.ty;
                const float qx = cx + t.c * dx - t.s * dy, qy = cy + t.s * dx + t.c * dy;
                float c[4];
                sample(*src, qx, qy, c, EdgeTransparent);
                blendOnto(mode, d, c, c[3] * mask.at(qx, qy, w, h) * t.opacity);
            };
            if (!behind) {
                for (int k = 1; k <= n; ++k) stamp(k);
            } else {
                for (int k = n; k >= 1; --k) stamp(k);
                // The original selection back on top.
                const float a = mask(x, y) * s[3];
                for (int c = 0; c < 3; ++c) d[c] += (s[c] - d[c]) * a;
            }
        })));
    }
};

class StepRepeatNode : public RepeatBase {
public:
    REFRACTORY_NODE({"distort.step_repeat", "Step and Repeat", "Distort",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel}, {"Effect Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  makeParams(5, 80.0f, 1.0f, 0.0f, BlendOver, 1)})
};

class EchoNode : public RepeatBase {
public:
    REFRACTORY_NODE({"distort.echo", "Echo", "Distort",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel}, {"Effect Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  makeParams(12, 0.0f, 0.85f, 6.0f, BlendOver, 0)})
};

// ---------------------------------------------------------------- Tile

// Repeats one region of the picture across the whole image as a wallpaper.
class TileNode : public Node {
public:
    enum { RegionX, RegionY, RegionW, RegionH, Pattern, Scale, Rotation, OffsetX, OffsetY, Gap };
    enum { Grid, MirrorPattern, Brick, HalfDrop };
    REFRACTORY_NODE({"distort.tile", "Tile", "Distort",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Float("Region X", 0.5f, 0.0f, 1.0f), ParamDesc::Float("Region Y", 0.5f, 0.0f, 1.0f),
                   ParamDesc::Float("Region Width", 0.25f, 0.01f, 1.0f), ParamDesc::Float("Region Height", 0.25f, 0.01f, 1.0f),
                   ParamDesc::Enum("Pattern", Grid, {"Grid", "Mirror", "Brick", "Half Drop"}),
                   ParamDesc::Float("Scale", 1.0f, 0.05f, 4.0f), ParamDesc::Float("Rotation", 0.0f, -180.0f, 180.0f),
                   ParamDesc::FloatFree("Offset X", 0.0f, -1.0f, 1.0f), ParamDesc::FloatFree("Offset Y", 0.0f, -1.0f, 1.0f),
                   ParamDesc::Float("Gap", 0.0f, 0.0f, 0.5f)}})
    void evaluate(EvalContext&, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h;
        const float rw = std::max(1.0f, paramF(RegionW) * w), rh = std::max(1.0f, paramF(RegionH) * h);
        const float rcx = paramF(RegionX) * w, rcy = paramF(RegionY) * h;
        const float tw = rw * paramF(Scale), th = rh * paramF(Scale);
        const float a = -paramF(Rotation) * kDeg, ca = std::cos(a), sa = std::sin(a);
        const float ox = paramF(OffsetX), oy = paramF(OffsetY), gap = paramF(Gap);
        const int pattern = paramI(Pattern);
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float*, float* d) {
            const float dx = x + 0.5f - rcx, dy = y + 0.5f - rcy;
            float qx = (ca * dx - sa * dy) / tw + 0.5f + ox, qy = (sa * dx + ca * dy) / th + 0.5f + oy;
            if (pattern == Brick && (int(std::floor(qy)) & 1)) qx += 0.5f;
            if (pattern == HalfDrop && (int(std::floor(qx)) & 1)) qy += 0.5f;
            const float cx = std::floor(qx), cy = std::floor(qy);
            float fx = qx - cx, fy = qy - cy;
            if (pattern == MirrorPattern) {
                if (int64_t(cx) & 1) fx = 1.0f - fx;
                if (int64_t(cy) & 1) fy = 1.0f - fy;
            }
            if (gap > 0) {
                const float g = gap * 0.5f;
                if (fx < g || fx > 1 - g || fy < g || fy > 1 - g) {
                    d[0] = d[1] = d[2] = d[3] = 0;
                    return;
                }
                fx = (fx - g) / (1 - 2 * g), fy = (fy - g) / (1 - 2 * g);
            }
            sample(*src, rcx - rw * 0.5f + fx * rw, rcy - rh * 0.5f + fy * rh, d);
        })));
    }
};

// ---------------------------------------------------------------- Droste

// The picture inside itself, again and again (the Droste effect): the rectangle Inner Size
// across, around the centre, holds the whole image. Zoom (0..1, looping) flies into it; Twist and
// Rotation turn each level into a spiral.
class DrosteNode : public Node {
public:
    enum { CenterX, CenterY, Inner, Zoom, Twist, Rotation };
    REFRACTORY_NODE({"distort.droste", "Droste", "Distort",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {centerX(), centerY(), ParamDesc::Float("Inner Size", 0.5f, 0.05f, 0.95f),
                   ParamDesc::FloatFree("Zoom", 0.0f, 0.0f, 1.0f), ParamDesc::Float("Twist", 0.0f, -2.0f, 2.0f),
                   ParamDesc::Float("Rotation", 0.0f, -180.0f, 180.0f)}})
    void evaluate(EvalContext&, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h;
        const float cx = paramF(CenterX) * w, cy = paramF(CenterY) * h;
        const float s = paramF(Inner), ls = std::log(s);
        float zoom = paramF(Zoom);
        if (!std::isfinite(zoom)) zoom = 0;
        zoom -= std::floor(zoom);
        const float twist = paramF(Twist), rotLevel = paramF(Rotation) * kDeg;
        const float hw = w * 0.5f, hh = h * 0.5f;
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float*, float* d) {
            float dx = (x + 0.5f - cx) / hw, dy = (y + 0.5f - cy) / hh;
            const float m = std::max(std::fabs(dx), std::fabs(dy));
            if (m < 1e-12f) {
                sample(*src, cx, cy, d);
                return;
            }
            const float t = std::log(m) / ls + zoom;  // levels deep, continuous
            const float k = std::clamp(std::floor(t), -40.0f, 60.0f);
            const float f = std::pow(s, zoom - k);
            dx *= f, dy *= f;
            const float a = k * rotLevel + twist * 2 * kPi * t;
            float qx = dx * hw, qy = dy * hh;
            if (a != 0) {
                const float c = std::cos(a), sn = std::sin(a);
                const float rx = c * qx - sn * qy, ry = sn * qx + c * qy;
                qx = rx, qy = ry;
            }
            sample(*src, cx + qx, cy + qy, d, EdgeMirror);
        })));
    }
};

// ---------------------------------------------------------------- Kaleidoscope

// Segments mirrored wedges around the centre, all showing the wedge at Source Angle.
class KaleidoscopeNode : public Node {
public:
    enum { CenterX, CenterY, Segments, Rotation, SourceAngle, Zoom };
    REFRACTORY_NODE({"distort.kaleidoscope", "Kaleidoscope", "Distort",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {centerX(), centerY(), ParamDesc::Int("Segments", 6, 2, 32),
                   ParamDesc::FloatFree("Rotation", 0.0f, -180.0f, 180.0f),
                   ParamDesc::FloatFree("Source Angle", 0.0f, -180.0f, 180.0f), ParamDesc::Float("Zoom", 1.0f, 0.1f, 10.0f)}})
    void evaluate(EvalContext&, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h;
        const float cx = paramF(CenterX) * w, cy = paramF(CenterY) * h;
        const float wedge = 2 * kPi / std::clamp(paramI(Segments), 2, 32);
        const float rot = paramF(Rotation) * kDeg, srcA = paramF(SourceAngle) * kDeg, zoom = paramF(Zoom);
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float*, float* d) {
            const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            const float r = std::hypot(dx, dy) / zoom;
            float a = std::atan2(dy, dx) - rot;
            if (!std::isfinite(a)) a = 0;
            a = std::fmod(a, wedge);
            if (a < 0) a += wedge;
            if (a > wedge * 0.5f) a = wedge - a;  // mirror every other half-wedge
            a += srcA;
            sample(*src, cx + r * std::cos(a), cy + r * std::sin(a), d, EdgeMirror);
        })));
    }
};

// ---------------------------------------------------------------- Mirror

// Reflects one side of a line onto the other (Two Axes: one quarter onto all four).
class MirrorNode : public Node {
public:
    enum { CenterX, CenterY, Angle, Axes, Flip, FlipSecond };
    REFRACTORY_NODE({"distort.mirror", "Mirror", "Distort",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {centerX(), centerY(), ParamDesc::FloatFree("Angle", 0.0f, -180.0f, 180.0f),
                   ParamDesc::Enum("Axes", 0, {"One", "Two"}), ParamDesc::Bool("Flip", false),
                   ParamDesc::Bool("Flip Second", false).when(Axes, 1)}})
    void evaluate(EvalContext&, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h;
        const float cx = paramF(CenterX) * w, cy = paramF(CenterY) * h;
        const float a = paramF(Angle) * kDeg;
        // Angle 0 is a vertical line (the left half is kept).
        const float nx = std::cos(a), ny = std::sin(a);
        const bool two = paramI(Axes) == 1, flip = paramB(Flip), flip2 = paramB(FlipSecond);
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float*, float* d) {
            float qx = x + 0.5f - cx, qy = y + 0.5f - cy;
            auto fold = [&](float ax, float ay, bool f) {
                const float sd = qx * ax + qy * ay;
                if ((sd > 0) != f) qx -= 2 * sd * ax, qy -= 2 * sd * ay;
            };
            fold(nx, ny, flip);
            if (two) fold(-ny, nx, flip2);
            sample(*src, cx + qx, cy + qy, d);
        })));
    }
};

// ---------------------------------------------------------------- Polar Coordinates

// Photoshop's Polar Coordinates: Rectangular to Polar bends the picture into a disc (its top
// row at the centre, its sides meeting at the seam); Polar to Rectangular unrolls a disc.
class PolarNode : public Node {
public:
    enum { Mode, CenterX, CenterY, Rotation, Repeat };
    REFRACTORY_NODE({"distort.polar", "Polar Coordinates", "Distort",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Enum("Mode", 0, {"Rectangular to Polar", "Polar to Rectangular"}), centerX(), centerY(),
                   ParamDesc::FloatFree("Rotation", 0.0f, -180.0f, 180.0f), ParamDesc::Int("Repeat", 1, 1, 16)}})
    void evaluate(EvalContext&, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h;
        const float cx = paramF(CenterX) * w, cy = paramF(CenterY) * h;
        const float rot = paramF(Rotation) * kDeg, rep = float(std::clamp(paramI(Repeat), 1, 16));
        const bool toPolar = paramI(Mode) == 0;
        const float hw = w * 0.5f, hh = h * 0.5f;
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float*, float* d) {
            if (toPolar) {
                const float dx = (x + 0.5f - cx) / hw, dy = (y + 0.5f - cy) / hh;
                float u = (std::atan2(dy, dx) - rot) / (2 * kPi) * rep;
                if (!std::isfinite(u)) u = 0;
                u -= std::floor(u);
                sample(*src, u * w, std::hypot(dx, dy) * h, d);
            } else {
                const float a = (x + 0.5f) / w * 2 * kPi / rep + rot, r = (y + 0.5f) / h;
                sample(*src, cx + r * std::cos(a) * hw, cy + r * std::sin(a) * hh, d);
            }
        })));
    }
};

}  // namespace

void registerRepeatNodes(NodeRegistry& r) {
    r.add<StepRepeatNode>();
    r.add<EchoNode>();
    r.add<TileNode>();
    r.add<DrosteNode>();
    r.add<KaleidoscopeNode>();
    r.add<MirrorNode>();
    r.add<PolarNode>();
}
