// Stylize > print and graphic looks: Halftone, Dither, Gradient Map, Risograph, Contour Lines,
// ASCII. Screens and palettes work on display-encoded values (as printed or seen), so linear
// projects are encoded first and decoded after.
#include "core/Ramp.h"
#include "nodes/creative/Creative.h"

std::vector<float> glyphCell(int codepoint, int cw, int ch);  // filter/Watermark.cpp

using namespace creative;

namespace {

// Ink coverage (0..1) of a screen cell's spot at `local` (-0.5..0.5 cell units), for a tone
// needing `cover` of the cell inked. aa: the edge's softness in cell units.
float spot(int shape, float lx, float ly, float cover, float aa) {
    cover = std::clamp(cover, 0.0f, 1.0f);
    float m, t;
    switch (shape) {
        case 1: m = std::fabs(ly), t = cover * 0.5f; break;                                  // line
        case 2: m = std::max(std::fabs(lx), std::fabs(ly)), t = std::sqrt(cover) * 0.5f; break;  // square
        case 3: m = std::fabs(lx) + std::fabs(ly), t = std::sqrt(cover * 0.5f); break;          // diamond
        default: m = std::hypot(lx, ly), t = std::sqrt(cover / kPi); break;                    // dot
    }
    if (cover <= 0) return 0.0f;
    if (cover >= 1) return 1.0f;
    return std::clamp((t - m) / aa + 0.5f, 0.0f, 1.0f);
}

// ---------------------------------------------------------------- Halftone

// A print screen: the picture as dots (or lines, squares, diamonds) of one ink (Mono), the four
// process inks at their screen angles (CMYK), or red, green and blue light (RGB).
class HalftoneNode : public Node {
public:
    enum { Mode, Shape, CellSize, Angle, DotScale, Softness, Ink, Paper };
    enum { Mono, Cmyk, Rgb };
    REFRACTORY_NODE({"stylize.halftone", "Halftone", "Stylize",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Enum("Mode", Mono, {"Mono", "CMYK", "RGB"}),
                   ParamDesc::Enum("Shape", 0, {"Dot", "Line", "Square", "Diamond"}),
                   ParamDesc::Float("Cell Size", 10.0f, 2.0f, 200.0f), ParamDesc::FloatFree("Angle", 45.0f, -90.0f, 90.0f),
                   ParamDesc::Float("Dot Scale", 1.0f, 0.5f, 1.5f), ParamDesc::Float("Softness", 0.3f, 0.0f, 1.0f),
                   ParamDesc::Color("Ink", 0.0f, 0.0f, 0.0f).when(Mode, Mono),
                   ParamDesc::Color("Paper", 1.0f, 1.0f, 1.0f).when(Mode, Mono)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const bool lin = ctx.linear();
        const int mode = paramI(Mode), shape = paramI(Shape);
        const float S = std::max(1.5f, px(ctx, paramF(CellSize)));
        const float base = paramF(Angle) * kDeg, scale = paramF(DotScale);
        const float aa = std::max(1.0f / S, paramF(Softness) * 0.5f);
        float ink[3], paper[3];
        paramC(Ink, ink);
        paramC(Paper, paper);
        // Each cell's tone is its average: the picture blurred about a cell wide.
        Image blur = *src;
        imageops::blurImage(blur, S * 0.35f, S * 0.35f);
        // Screen angles: CMYK's 15/75/0/45 degrees turned with Angle.
        const float angles[4] = {base - 30 * kDeg, base + 30 * kDeg, base - 45 * kDeg, base};
        auto screen = [&](float x, float y, float a, int ch, bool cmyk, float& cover) {
            const float ca = std::cos(a), sa = std::sin(a);
            const float qx = (ca * x + sa * y) / S, qy = (-sa * x + ca * y) / S;
            const float cx = std::floor(qx) + 0.5f, cy = std::floor(qy) + 0.5f;
            float c[4];
            sample(blur, (ca * cx - sa * cy) * S, (sa * cx + ca * cy) * S, c);
            float e[3];
            for (int k = 0; k < 3; ++k) e[k] = std::clamp(encode(lin, c[k]), 0.0f, 1.0f);
            float tone;
            if (!cmyk) {
                tone = ch < 0 ? 1.0f - luminance(e[0], e[1], e[2]) : e[ch];
            } else {
                const float k = 1.0f - std::max(e[0], std::max(e[1], e[2]));
                tone = ch == 3 ? k : k >= 1 ? 0.0f : (1.0f - e[ch] - k) / (1.0f - k);
            }
            cover = spot(shape, qx - cx, qy - cy, tone * scale * scale, aa);
        };
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float* s, float* d) {
            const float px0 = x + 0.5f, py0 = y + 0.5f;
            float e[3];
            if (mode == Mono) {
                float cv;
                screen(px0, py0, base, -1, false, cv);
                for (int k = 0; k < 3; ++k) d[k] = paper[k] + (ink[k] - paper[k]) * cv;
                d[3] = s[3];
                return;
            }
            if (mode == Cmyk) {
                float cv[4];
                for (int k = 0; k < 4; ++k) screen(px0, py0, angles[k], k, true, cv[k]);
                for (int k = 0; k < 3; ++k) e[k] = (1.0f - cv[k]) * (1.0f - cv[3]);
            } else {
                for (int k = 0; k < 3; ++k) screen(px0, py0, base + (k - 1) * 30 * kDeg, k, false, e[k]);
            }
            for (int k = 0; k < 3; ++k) d[k] = decode(lin, e[k]);
            d[3] = s[3];
        })));
    }
};

// ---------------------------------------------------------------- Dither

// Few colours with the in-between tones made of patterns: ordered (Bayer) dithering, error
// diffusion (Floyd-Steinberg, Atkinson) or random noise. Pixel Size makes the pixels chunky.
class DitherNode : public Node {
public:
    enum { Method, Palette, Levels, PixelSize, Color1, Color2, Strength, Seed };
    enum { Bayer2, Bayer4, Bayer8, FloydSteinberg, Atkinson, Random };
    enum { BlackWhite, TwoColors, Grayscale, RgbLevels };
    REFRACTORY_NODE({"stylize.dither", "Dither", "Stylize",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Enum("Method", Bayer4, {"Bayer 2x2", "Bayer 4x4", "Bayer 8x8", "Floyd-Steinberg", "Atkinson", "Random"}),
                   ParamDesc::Enum("Palette", BlackWhite, {"Black and White", "Two Colors", "Grayscale", "RGB"}),
                   ParamDesc::Int("Levels", 2, 2, 16), ParamDesc::Float("Pixel Size", 1.0f, 1.0f, 32.0f),
                   ParamDesc::Color("Dark", 0.02f, 0.02f, 0.05f).when(Palette, TwoColors),
                   ParamDesc::Color("Light", 0.9f, 0.8f, 0.6f).when(Palette, TwoColors),
                   ParamDesc::Float("Strength", 1.0f, 0.0f, 1.0f), ParamDesc::Float("Seed", 0.0f, 0.0f, 100.0f)}})
    static float bayer(int n, int x, int y) {
        // Recursive Bayer index, normalized to (0, 1).
        // The finest bit is the most significant: neighbours get far-apart thresholds.
        int v = 0;
        for (int bit = 1; bit < n; bit *= 2) {
            const int bx = (x & bit) != 0, by = (y & bit) != 0;
            v = v * 4 + (((bx ^ by) << 1) | by);
        }
        return (v + 0.5f) / float(n * n);
    }
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const bool lin = ctx.linear();
        const int method = paramI(Method), palette = paramI(Palette);
        const int levels = palette == BlackWhite || palette == TwoColors ? 2 : std::clamp(paramI(Levels), 2, 16);
        const int P = std::max(1, int(std::round(px(ctx, paramF(PixelSize)))));
        const float strength = paramF(Strength);
        const uint32_t seed = seedParam(*this, Seed);
        float c1[3], c2[3];
        paramC(Color1, c1);
        paramC(Color2, c2);
        int cols, rows;
        auto small = cellAverage(*src, P, P, cols, rows);
        const bool color = palette == RgbLevels;
        const int chans = color ? 3 : 1;
        // Encoded tones to quantize.
        std::vector<float> v(size_t(cols) * rows * chans);
        for (int i = 0; i < cols * rows; ++i) {
            const float* p = small->pixel(size_t(i));
            if (color)
                for (int k = 0; k < 3; ++k) v[size_t(i) * 3 + k] = std::clamp(encode(lin, p[k]), 0.0f, 1.0f);
            else
                v[size_t(i)] = lumaEncoded(lin, p);
        }
        const float L = float(levels - 1);
        auto quant = [&](float t) { return std::clamp(std::round(t * L), 0.0f, L) / L; };
        if (method == FloydSteinberg || method == Atkinson) {
            // Error diffusion runs in scan order over the whole (small) image.
            for (int c = 0; c < chans; ++c)
                for (int y = 0; y < rows; ++y)
                    for (int x = 0; x < cols; ++x) {
                        float& t = v[(size_t(y) * cols + x) * chans + c];
                        const float old = t, q = quant(old), err = (old - q) * strength;
                        t = q;
                        auto spread = [&](int dx, int dy, float f) {
                            const int nx = x + dx, ny = y + dy;
                            if (nx >= 0 && nx < cols && ny < rows) v[(size_t(ny) * cols + nx) * chans + c] += err * f;
                        };
                        if (method == FloydSteinberg) {
                            spread(1, 0, 7 / 16.0f), spread(-1, 1, 3 / 16.0f), spread(0, 1, 5 / 16.0f), spread(1, 1, 1 / 16.0f);
                        } else {
                            static const int kAt[6][2] = {{1, 0}, {2, 0}, {-1, 1}, {0, 1}, {1, 1}, {0, 2}};
                            for (const auto& a : kAt) spread(a[0], a[1], 1 / 8.0f);
                        }
                    }
        } else {
            const int n = method == Bayer2 ? 2 : method == Bayer8 ? 8 : 4;
            parallelFor(rows, [&](int y) {
                for (int x = 0; x < cols; ++x)
                    for (int c = 0; c < chans; ++c) {
                        const float th = method == Random ? rnd(x, y, seed, uint32_t(c)) : bayer(n, x, y);
                        float& t = v[(size_t(y) * cols + x) * chans + c];
                        t = std::clamp(std::floor(t * L + 0.5f + (th - 0.5f) * strength), 0.0f, L) / L;
                    }
            });
        }
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float* s, float* d) {
            const size_t i = size_t(std::min(rows - 1, y / P)) * cols + std::min(cols - 1, x / P);
            if (color) {
                for (int k = 0; k < 3; ++k) d[k] = decode(lin, v[i * 3 + k]);
            } else if (palette == TwoColors) {
                for (int k = 0; k < 3; ++k) d[k] = c1[k] + (c2[k] - c1[k]) * v[i];
            } else {
                d[0] = d[1] = d[2] = decode(lin, v[i]);
            }
            d[3] = s[3];
        })));
    }
};

// ---------------------------------------------------------------- Gradient Map

struct PresetStop {
    float pos;
    uint32_t hex;
};
const std::vector<std::vector<PresetStop>>& gradientPresets() {
    static const std::vector<std::vector<PresetStop>> p = {
        {},                                                                                                 // Custom
        {{0, 0x000000}, {0.2f, 0x20008C}, {0.4f, 0xC0007A}, {0.6f, 0xFF5A00}, {0.8f, 0xFFD200}, {1, 0xFFFFFF}},  // Thermal
        {{0, 0x10002A}, {0.35f, 0x7A0F3C}, {0.6f, 0xFF3D6E}, {0.8f, 0xFFB3C1}, {1, 0xFFF5E0}},                // Infrared
        {{0, 0x120024}, {0.25f, 0x00FF85}, {0.5f, 0xFFF200}, {0.75f, 0xFF00C8}, {1, 0x00E5FF}},               // Acid
        {{0, 0x1A0033}, {0.35f, 0x7B2FF7}, {0.65f, 0xFF71CE}, {1, 0x01CDFE}},                                 // Vaporwave
        {{0, 0x102A6B}, {1, 0x9BE7FF}},                                                                     // Duotone Blue
        {{0, 0x3B0A1E}, {1, 0xFF8A65}},                                                                     // Duotone Red
        {{0, 0x1E120A}, {0.5f, 0x8A6A44}, {1, 0xF5E6C8}},                                                   // Sepia
        {{0, 0x000000}, {0.3f, 0x3A0CA3}, {0.55f, 0xF72585}, {0.8f, 0x4CC9F0}, {1, 0xFFFFFF}},                // Neon
        {{0, 0x0D0221}, {0.3f, 0x541388}, {0.55f, 0xF0544F}, {0.8f, 0xFFB627}, {1, 0xFFF3B0}},                // Sunset
        {{0, 0x001219}, {0.35f, 0x005F73}, {0.6f, 0x0A9396}, {0.8f, 0x94D2BD}, {1, 0xE9F5DB}},                // Ocean
        {{0, 0x000000}, {0.45f, 0x1A1A1A}, {0.7f, 0x8C8C8C}, {1, 0xFFFFFF}},                                  // Noir
    };
    return p;
}

// Recolours the picture by its brightness through a gradient: one of the presets or a ramp of
// one's own (Custom), like Photoshop's Gradient Map.
class GradientMapNode : public Node {
public:
    enum { Factor, Preset, Ramp, Reverse };
    REFRACTORY_NODE({"stylize.gradient_map", "Gradient Map", "Stylize",
                  {{"Image", PinType::Image}, {"Factor", PinType::Channel, Factor}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Float("Factor", 1.0f, 0.0f, 1.0f),
                   ParamDesc::Enum("Preset", 1, {"Custom", "Thermal", "Infrared", "Acid", "Vaporwave", "Duotone Blue",
                                                 "Duotone Red", "Sepia", "Neon", "Sunset", "Ocean", "Noir"}),
                   ParamDesc::Ramp("Ramp").when(Preset, 0), ParamDesc::Bool("Reverse", false)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const bool lin = ctx.linear();
        ColorRamp ramp;
        const int preset = std::clamp(paramI(Preset), 0, int(gradientPresets().size()) - 1);
        if (preset == 0) {
            ramp = rampFromJson(params[Ramp]);
        } else {
            for (const PresetStop& ps : gradientPresets()[size_t(preset)]) {
                RampStop st;
                st.pos = ps.pos;
                hexColor(lin, ps.hex, st.c);
                st.c[3] = 1;
                ramp.stops.push_back(st);
            }
        }
        const ChannelPtr fac = channelOr(in[1], paramF(Factor));
        const ChannelSampler sf = paramSampler(*this, 1, fac, src->w, src->h);
        const bool rev = paramB(Reverse);
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float* s, float* d) {
            float t = lumaEncoded(lin, s);
            if (rev) t = 1 - t;
            float c[4];
            ramp.eval(t, c);
            const float f = sf(x, y);
            for (int k = 0; k < 3; ++k) d[k] = s[k] + (c[k] - s[k]) * f;
            d[3] = s[3];
        })));
    }
};

// ---------------------------------------------------------------- Risograph

// A risograph print: the picture separated into two or three spot inks, each printed slightly
// out of register, with grainy uneven coverage on tinted paper.
class RisographNode : public Node {
public:
    enum { Ink1, Ink2, ThirdInk, Ink3, Paper, Misregistration, Grain, GrainSize, DotSize, Seed };
    REFRACTORY_NODE({"stylize.risograph", "Risograph", "Stylize",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  // Defaults are the scene-linear values of fluorescent pink, medium blue, yellow and cream paper.
                  {ParamDesc::Color("Ink 1", 1.0f, 0.065f, 0.434f), ParamDesc::Color("Ink 2", 0.0f, 0.188f, 0.521f),
                   ParamDesc::Bool("Third Ink", false), ParamDesc::Color("Ink 3", 1.0f, 0.807f, 0.0f).when(ThirdInk),
                   ParamDesc::Color("Paper", 0.913f, 0.871f, 0.791f), ParamDesc::Float("Misregistration", 4.0f, 0.0f, 50.0f),
                   ParamDesc::Float("Grain", 0.35f, 0.0f, 1.0f), ParamDesc::Float("Grain Size", 1.5f, 0.5f, 10.0f),
                   ParamDesc::Float("Dot Size", 0.0f, 0.0f, 50.0f), ParamDesc::Float("Seed", 0.0f, 0.0f, 100.0f)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const bool lin = ctx.linear();
        const int w = src->w, h = src->h;
        const int inks = paramB(ThirdInk) ? 3 : 2;
        float absorb[3][3], paper[3];
        const int inkParam[3] = {Ink1, Ink2, Ink3};
        for (int i = 0; i < 3; ++i) {
            float c[3];
            paramC(inkParam[i], c);
            for (int k = 0; k < 3; ++k) absorb[i][k] = 1.0f - std::clamp(encode(lin, c[k]), 0.0f, 1.0f);
        }
        paramC(Paper, paper);
        for (float& p : paper) p = std::clamp(encode(lin, p), 0.0f, 1.0f);
        // Separation: each ink takes what it can of the remaining darkness (relative to paper).
        std::vector<std::vector<float>> cover(size_t(inks), std::vector<float>(size_t(w) * h));
        parallelFor(h, [&](int y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * w + x;
                const float* p = src->pixel(i);
                float dark[3];
                for (int k = 0; k < 3; ++k) dark[k] = std::max(0.0f, 1.0f - std::clamp(encode(lin, p[k]), 0.0f, 1.0f) / std::max(paper[k], 1e-3f));
                for (int n = 0; n < inks; ++n) {
                    const float* a = absorb[n];
                    const float aa = a[0] * a[0] + a[1] * a[1] + a[2] * a[2];
                    float c = aa > 1e-6f ? (dark[0] * a[0] + dark[1] * a[1] + dark[2] * a[2]) / aa : 0.0f;
                    c = std::clamp(c, 0.0f, 1.0f);
                    for (int k = 0; k < 3; ++k) dark[k] = std::max(0.0f, dark[k] - c * a[k]);
                    cover[size_t(n)][i] = c;
                }
            }
        });
        const float mis = px(ctx, paramF(Misregistration)), grain = paramF(Grain);
        const float gs = std::max(0.5f, px(ctx, paramF(GrainSize))), dot = px(ctx, paramF(DotSize));
        const uint32_t seed = seedParam(*this, Seed);
        float off[3][2];
        for (int n = 0; n < 3; ++n) {
            const float a = rnd(n, 0, seed, 1) * 2 * kPi, r = n == 0 ? 0.0f : mis * (0.5f + 0.5f * rnd(n, 0, seed, 2));
            off[n][0] = std::cos(a) * r, off[n][1] = std::sin(a) * r;
        }
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float* s, float* d) {
            float e[3] = {paper[0], paper[1], paper[2]};
            for (int n = 0; n < inks; ++n) {
                const float qx = x + 0.5f - off[n][0], qy = y + 0.5f - off[n][1];
                float c = imageops::sampleBilinear(cover[size_t(n)], w, h, qx - 0.5f, qy - 0.5f);
                if (dot > 0) {
                    const float a = (15.0f + 30.0f * n) * kDeg, ca = std::cos(a), sa = std::sin(a);
                    const float u = (ca * qx + sa * qy) / dot, v = (-sa * qx + ca * qy) / dot;
                    c = spot(0, u - std::floor(u) - 0.5f, v - std::floor(v) - 0.5f, c, std::max(0.05f, 1.0f / dot));
                }
                if (grain > 0) {
                    const float n1 = noise::perlin(qx / gs, qy / gs, seed + 31 * uint32_t(n)) * 0.5f + 0.5f;
                    const float n2 = rnd(x, y, seed + uint32_t(n), 3);
                    c = std::clamp(c + (n1 * 0.6f + n2 * 0.4f - 0.5f) * grain, 0.0f, 1.0f) * (1.0f - grain * 0.25f * n2);
                }
                for (int k = 0; k < 3; ++k) e[k] *= 1.0f - c * absorb[n][k];
            }
            for (int k = 0; k < 3; ++k) d[k] = decode(lin, e[k]);
            d[3] = s[3];
        })));
    }
};

// ---------------------------------------------------------------- Contour Lines

// Lines of equal brightness (or of a Height channel), like the contours of a map.
class ContourNode : public Node {
public:
    enum { Levels, LineWidth, Smoothing, Mode, LineColor, Background, Opacity };
    enum { OverImage, LinesOnly, Topo };
    REFRACTORY_NODE({"stylize.contour", "Contour Lines", "Stylize",
                  {{"Image", PinType::Image}, {"Height", PinType::Channel}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}, {"Lines", PinType::Channel}},
                  {ParamDesc::Int("Levels", 12, 2, 100), ParamDesc::Float("Line Width", 1.5f, 0.5f, 20.0f),
                   ParamDesc::Float("Smoothing", 2.0f, 0.0f, 50.0f),
                   ParamDesc::Enum("Mode", OverImage, {"Over Image", "Lines Only", "Topo"}),
                   ParamDesc::Color("Line Color", 0.0f, 0.0f, 0.0f), ParamDesc::Color("Background", 1.0f, 1.0f, 1.0f).when(Mode, LinesOnly),
                   ParamDesc::Float("Opacity", 1.0f, 0.0f, 1.0f)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        ChannelPtr height = toChannel(in[1]);
        int w, h;
        if (src) w = src->w, h = src->h;
        else if (height && !height->constant) w = height->w, h = height->h;
        else return;
        const bool lin = ctx.linear();
        const float levels = float(std::clamp(paramI(Levels), 2, 100));
        std::vector<float> v(size_t(w) * h);
        const ChannelSampler hs{height ? height.get() : nullptr, w, h};
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                v[size_t(y) * w + x] = (height ? hs(x, y) : lumaEncoded(lin, src->pixel(size_t(y) * w + x))) * levels;
        const float sigma = px(ctx, paramF(Smoothing));
        if (sigma > 0.3f) imageops::blurChannel(v, w, h, sigma, sigma);
        const float half = std::max(0.25f, px(ctx, paramF(LineWidth)) * 0.5f);
        auto lines = std::make_shared<Channel>(Channel::makeSized(w, h));
        auto V = [&](int x, int y) { return v[size_t(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)]; };
        parallelFor(h, [&](int y) {
            for (int x = 0; x < w; ++x) {
                const float f = V(x, y), g = std::hypot(V(x + 1, y) - V(x - 1, y), V(x, y + 1) - V(x, y - 1)) * 0.5f;
                float c = 0;
                if (std::isfinite(f) && g > 1e-5f) {
                    const float dist = std::fabs(f - std::round(f)) / g;  // pixels to the nearest contour
                    c = std::clamp(half + 0.5f - dist, 0.0f, 1.0f);
                }
                lines->data[size_t(y) * w + x] = c;
            }
        });
        const int mode = paramI(Mode);
        float lc[3], bg[3];
        paramC(LineColor, lc);
        paramC(Background, bg);
        const float op = paramF(Opacity);
        auto img = std::make_shared<Image>(w, h);
        parallelFor(h, [&](int y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * w + x;
                const float a = lines->data[i] * op;
                float* d = img->pixel(i);
                const float* s = src ? src->pixel(i) : nullptr;
                float base[4] = {bg[0], bg[1], bg[2], 1.0f};
                if (mode == OverImage && s) std::copy_n(s, 4, base);
                if (mode == Topo && s)
                    for (int k = 0; k < 3; ++k) base[k] = s[k] * 0.2f, base[3] = s[3];
                float col[3] = {lc[0], lc[1], lc[2]};
                if (mode == Topo) {
                    const float t = std::clamp(std::round(v[i]) / levels, 0.0f, 1.0f);
                    float r, g, b;
                    hsvToRgb(0.75f * (1.0f - t), 0.85f, 1.0f, r, g, b);
                    col[0] = decode(lin, r), col[1] = decode(lin, g), col[2] = decode(lin, b);
                }
                for (int k = 0; k < 3; ++k) d[k] = base[k] + (col[k] - base[k]) * a;
                d[3] = std::max(base[3], a);
            }
        });
        out[0] = Value(ImagePtr(img));
        out[1] = Value(ChannelPtr(lines));
    }
};

// ---------------------------------------------------------------- ASCII

// The picture redrawn as text: each cell becomes the character whose density matches its
// brightness.
class AsciiNode : public Node {
public:
    enum { CellSize, Characters, Custom, ColorMode, TextColor, Background, Invert, Contrast, Seed };
    enum { Standard, Detailed, Blocks, Binary, CustomChars };
    enum { Mono, ColoredText, ColoredCells };
    REFRACTORY_NODE({"stylize.ascii", "ASCII", "Stylize",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Float("Cell Size", 12.0f, 4.0f, 100.0f),
                   ParamDesc::Enum("Characters", Standard, {"Standard", "Detailed", "Blocks", "Binary", "Custom"}),
                   ParamDesc::Text("Custom", " .:oO@").when(Characters, CustomChars),
                   ParamDesc::Enum("Color Mode", Mono, {"Mono", "Colored Text", "Colored Cells"}),
                   ParamDesc::Color("Text Color", 1.0f, 1.0f, 1.0f), ParamDesc::Color("Background", 0.0f, 0.0f, 0.0f),
                   ParamDesc::Bool("Invert", false), ParamDesc::Float("Contrast", 1.0f, 0.2f, 5.0f),
                   ParamDesc::Float("Seed", 0.0f, 0.0f, 100.0f).when(Characters, Binary)}})

    static std::vector<int> utf8(const std::string& s) {
        std::vector<int> out;
        for (size_t i = 0; i < s.size();) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            const int n = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
            if (n < 0 || i + size_t(n) >= s.size() + (n == 0)) {
                ++i;
                continue;
            }
            int cp = n == 0 ? c : c & (0x3f >> n);
            for (int k = 1; k <= n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + size_t(k)]) & 0x3f);
            out.push_back(cp);
            i += size_t(n) + 1;
        }
        return out;
    }

    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const bool lin = ctx.linear();
        const int ch = std::max(4, int(std::round(px(ctx, paramF(CellSize)))));
        const int cw = std::max(2, int(std::round(ch * 0.6f)));
        const int set = paramI(Characters);
        std::vector<int> chars;
        switch (set) {
            case Detailed: chars = utf8(" .'`^\",:;Il!i><~+_-?][}{1)(|\\/tfjrxnuvczXYUJCLQ0OZmwqpdbkhao*#MW&8%B@$"); break;
            case Blocks: chars = {' ', 0x2591, 0x2592, 0x2593, 0x2588}; break;
            case Binary: chars = {'0', '1'}; break;
            case CustomChars: chars = utf8(paramS(Custom)); break;
            default: chars = utf8(" .:-=+*#%@"); break;
        }
        if (chars.empty()) chars = {' '};
        // Glyph masks; the block shades are patterns, as fonts rarely have them.
        std::vector<std::vector<float>> glyphs;
        for (int cp : chars) {
            std::vector<float> g;
            if (cp >= 0x2591 && cp <= 0x2593) {
                g.assign(size_t(cw) * ch, 0.0f);
                for (int y = 0; y < ch; ++y)
                    for (int x = 0; x < cw; ++x) {
                        const bool even = (x % 2 == 0) && (y % 2 == 0), check = (x + y) % 2 == 0;
                        g[size_t(y) * cw + x] = cp == 0x2591 ? even : cp == 0x2592 ? check : !even;
                    }
            } else if (cp == 0x2588) {
                g.assign(size_t(cw) * ch, 1.0f);
            } else {
                g = glyphCell(cp, cw, ch);
            }
            glyphs.push_back(std::move(g));
        }
        int cols, rows;
        auto cells = cellAverage(*src, cw, ch, cols, rows);
        const int mode = paramI(ColorMode);
        float tc[3], bg[3];
        paramC(TextColor, tc);
        paramC(Background, bg);
        const bool inv = paramB(Invert);
        const float gamma = paramF(Contrast);
        const uint32_t seed = seedParam(*this, Seed);
        const int n = int(chars.size());
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float* s, float* d) {
            const int cx = std::min(cols - 1, x / cw), cy = std::min(rows - 1, y / ch);
            const float* avg = cells->pixel(size_t(cy) * cols + cx);
            float b = std::pow(lumaEncoded(lin, avg), gamma);
            if (inv) b = 1 - b;
            float cover;
            const size_t gi = size_t(y - cy * ch) * cw + (x - cx * cw);
            if (set == Binary) {
                // Binary: random digits, as bright as the picture.
                cover = glyphs[rnd(cx, cy, seed) < 0.5f ? 0 : 1][gi] * b;
            } else {
                cover = glyphs[size_t(std::min(n - 1, int(b * n)))][gi];
            }
            for (int k = 0; k < 3; ++k) {
                const float text = mode == ColoredText ? avg[k] : tc[k];
                const float back = mode == ColoredCells ? avg[k] : bg[k];
                d[k] = back + (text - back) * cover;
            }
            d[3] = s[3];
        })));
    }
};

}  // namespace

void registerPrintNodes(NodeRegistry& r) {
    r.add<HalftoneNode>();
    r.add<DitherNode>();
    r.add<GradientMapNode>();
    r.add<RisographNode>();
    r.add<ContourNode>();
    r.add<AsciiNode>();
}
