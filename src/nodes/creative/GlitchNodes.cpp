// Stylize > glitch: RGB Split, Scanline Glitch, Block Glitch, JPEG Glitch.
#include "nodes/creative/Creative.h"

using namespace creative;

namespace {

// ---------------------------------------------------------------- RGB Split

// Pulls the red and blue channels apart: sideways along Angle (Offset), or outwards from the
// centre like a cheap lens (Radial).
class RgbSplitNode : public Node {
public:
    enum { Mode, Amount, Angle, CenterX, CenterY };
    REFRACTORY_NODE({"stylize.rgb_split", "RGB Split", "Stylize",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Enum("Mode", 0, {"Offset", "Radial"}), ParamDesc::FloatFree("Amount", 8.0f, -100.0f, 100.0f),
                   ParamDesc::FloatFree("Angle", 0.0f, -180.0f, 180.0f).when(Mode, 0),
                   ParamDesc::FloatFree("Center X", 0.5f, 0.0f, 1.0f).when(Mode, 1),
                   ParamDesc::FloatFree("Center Y", 0.5f, 0.0f, 1.0f).when(Mode, 1)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int w = src->w, h = src->h;
        const bool radial = paramI(Mode) == 1;
        const float amt = px(ctx, paramF(Amount));
        const float a = paramF(Angle) * kDeg, dx = std::cos(a) * amt, dy = -std::sin(a) * amt;
        const float cx = paramF(CenterX) * w, cy = paramF(CenterY) * h;
        const float k = amt / std::max(1.0f, 0.5f * std::hypot(float(w), float(h)));
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float* s, float* d) {
            const float px0 = x + 0.5f, py0 = y + 0.5f;
            float r[4], b[4];
            if (radial) {
                sample(*src, cx + (px0 - cx) * (1 - k), cy + (py0 - cy) * (1 - k), r);
                sample(*src, cx + (px0 - cx) * (1 + k), cy + (py0 - cy) * (1 + k), b);
            } else {
                sample(*src, px0 - dx, py0 - dy, r);
                sample(*src, px0 + dx, py0 + dy, b);
            }
            d[0] = r[0], d[1] = s[1], d[2] = b[2];
            d[3] = std::max(s[3], std::max(r[3], b[3]));
        })));
    }
};

// ---------------------------------------------------------------- Scanline Glitch

// Bands of rows shoved sideways, as a broken video signal tears: Density of the bands move, each
// by up to Amount pixels; Smoothness adds a slow wave over all rows, Color Split pulls red and
// blue apart in the moved bands.
class ScanlineGlitchNode : public Node {
public:
    enum { Amount, LineHeight, Density, Smoothness, ColorSplit, Wrap, Seed };
    REFRACTORY_NODE({"stylize.scanline_glitch", "Scanline Glitch", "Stylize",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Float("Amount", 40.0f, 0.0f, 1000.0f), ParamDesc::Float("Line Height", 6.0f, 1.0f, 200.0f),
                   ParamDesc::Float("Density", 0.3f, 0.0f, 1.0f), ParamDesc::Float("Smoothness", 0.0f, 0.0f, 1.0f),
                   ParamDesc::Float("Color Split", 0.2f, 0.0f, 1.0f), ParamDesc::Bool("Wrap", true),
                   ParamDesc::Float("Seed", 0.0f, 0.0f, 100.0f)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const int h = src->h;
        const float amt = px(ctx, paramF(Amount)), lh = std::max(1.0f, px(ctx, paramF(LineHeight)));
        const float density = paramF(Density), smooth = paramF(Smoothness), split = paramF(ColorSplit);
        const int edge = paramB(Wrap) ? EdgeRepeat : EdgeClamp;
        const uint32_t seed = seedParam(*this, Seed);
        std::vector<float> shift(size_t(std::max(1, h)));
        std::vector<char> moved(size_t(std::max(1, h)));
        for (int y = 0; y < h; ++y) {
            const int band = int((y + 0.5f) / lh);
            const bool on = rnd(band, 0, seed, 1) < density;
            float s = on ? (rnd(band, 0, seed, 2) * 2 - 1) * amt : 0.0f;
            if (smooth > 0) s += smooth * amt * (noise::fbm((y + 0.5f) / std::max(1, h) * 6.0f, 0.5f, 2.0f, 0.5f, 2.0f, seed) - 0.5f) * 2;
            shift[size_t(y)] = s;
            moved[size_t(y)] = on;
        }
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float*, float* d) {
            const float s = shift[size_t(y)], px0 = x + 0.5f - s, py0 = y + 0.5f;
            const float sp = moved[size_t(y)] ? split * s : 0.0f;
            if (sp == 0) {
                sample(*src, px0, py0, d, edge);
                return;
            }
            float r[4], b[4];
            sample(*src, px0, py0, d, edge);
            sample(*src, px0 - sp, py0, r, edge);
            sample(*src, px0 + sp, py0, b, edge);
            d[0] = r[0], d[2] = b[2];
        })));
    }
};

// ---------------------------------------------------------------- Block Glitch

// Rectangles copied from elsewhere in the picture, some with their channels swapped or cut, as a
// corrupted file decodes. Layers stack grids of smaller blocks.
class BlockGlitchNode : public Node {
public:
    enum { BlockSize, Aspect, Amount, MaxOffset, ChannelGlitch, Layers, Seed };
    REFRACTORY_NODE({"stylize.block_glitch", "Block Glitch", "Stylize",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Float("Block Size", 48.0f, 4.0f, 1000.0f), ParamDesc::Float("Aspect", 3.0f, 0.1f, 10.0f),
                   ParamDesc::Float("Amount", 0.2f, 0.0f, 1.0f), ParamDesc::Float("Max Offset", 150.0f, 0.0f, 2000.0f),
                   ParamDesc::Float("Channel Glitch", 0.3f, 0.0f, 1.0f), ParamDesc::Int("Layers", 2, 1, 4),
                   ParamDesc::Float("Seed", 0.0f, 0.0f, 100.0f)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        const float bh0 = std::max(2.0f, px(ctx, paramF(BlockSize))), aspect = paramF(Aspect);
        const float amount = paramF(Amount), maxOff = px(ctx, paramF(MaxOffset)), chan = paramF(ChannelGlitch);
        const int layers = std::clamp(paramI(Layers), 1, 4);
        const uint32_t seed = seedParam(*this, Seed);
        out[0] = Value(ImagePtr(mapImage(*src, [&](int x, int y, const float* s, float* d) {
            std::copy_n(s, 4, d);
            for (int l = layers - 1; l >= 0; --l) {  // smaller blocks lie on top
                const float bh = std::max(2.0f, bh0 * std::pow(0.5f, float(l))), bw = std::max(2.0f, bh * aspect);
                const uint32_t ls = seed * 7919u + uint32_t(l) * 104729u;
                const float phx = rnd(l, 0, ls, 1), phy = rnd(l, 0, ls, 2);
                const int ix = int(std::floor((x + 0.5f) / bw + phx)), iy = int(std::floor((y + 0.5f) / bh + phy));
                if (rnd(ix, iy, ls, 3) >= amount) continue;
                const float ox = (rnd(ix, iy, ls, 4) * 2 - 1) * maxOff, oy = (rnd(ix, iy, ls, 5) * 2 - 1) * maxOff * 0.2f;
                float c[4];
                sample(*src, x + 0.5f + ox, y + 0.5f + oy, c, EdgeRepeat);
                if (rnd(ix, iy, ls, 6) < chan) {
                    switch (int(rnd(ix, iy, ls, 7) * 4)) {
                        case 0: c[1] = s[1], c[2] = s[2]; break;               // only red moved
                        case 1: std::swap(c[0], c[2]), std::swap(c[1], c[2]); break;  // channels rotated
                        case 2: c[int(rnd(ix, iy, ls, 8) * 3) % 3] = 0; break;  // one channel dropped
                        default: for (int k = 0; k < 3; ++k) c[k] = std::max(0.0f, 1.0f - c[k]); break;
                    }
                }
                std::copy_n(c, 4, d);
                break;
            }
        })));
    }
};

// ---------------------------------------------------------------- JPEG Glitch

// Crushed JPEG compression: the picture goes through the DCT of Block Size pixel blocks with
// Quality's quantization (and half-resolution colour), and Mosh drags blocks down from the ones
// above, as a datamoshed frame smears.
class JpegGlitchNode : public Node {
public:
    enum { Quality, BlockSize, Subsampling, Mosh, Seed };
    REFRACTORY_NODE({"stylize.jpeg_glitch", "JPEG Glitch", "Stylize",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Float("Quality", 10.0f, 1.0f, 100.0f), ParamDesc::Enum("Block Size", 0, {"8", "16", "32"}),
                   ParamDesc::Bool("Chroma Subsampling", true), ParamDesc::Float("Mosh", 0.0f, 0.0f, 1.0f),
                   ParamDesc::Float("Seed", 0.0f, 0.0f, 100.0f)}})

    // Round trip of one plane (values 0..255) through the DCT and quantization table q (8x8).
    static void crush(std::vector<float>& plane, int w, int h, int n, const int* table, float quality) {
        const float S = quality < 50 ? 5000.0f / quality : 200.0f - 2.0f * quality;
        std::vector<float> Q(size_t(n) * n), C(size_t(n) * n);
        for (int v = 0; v < n; ++v)
            for (int u = 0; u < n; ++u) {
                const int t = table[std::min(7, v * 8 / n) * 8 + std::min(7, u * 8 / n)];
                Q[size_t(v) * n + u] = std::clamp(std::floor((t * S + 50.0f) / 100.0f), 1.0f, 255.0f) * (float(n) / 8.0f);
            }
        // Orthonormal DCT-II basis: C[k][i].
        for (int k = 0; k < n; ++k)
            for (int i = 0; i < n; ++i)
                C[size_t(k) * n + i] = std::sqrt((k ? 2.0f : 1.0f) / n) * std::cos(kPi * (2 * i + 1) * k / (2.0f * n));
        const int bx = (w + n - 1) / n, by = (h + n - 1) / n;
        parallelFor(by, [&](int byi) {
            std::vector<float> blk(size_t(n) * n), tmp(size_t(n) * n);
            for (int bxi = 0; bxi < bx; ++bxi) {
                for (int y = 0; y < n; ++y)
                    for (int x = 0; x < n; ++x) {
                        const int sx = std::min(w - 1, bxi * n + x), sy = std::min(h - 1, byi * n + y);
                        blk[size_t(y) * n + x] = plane[size_t(sy) * w + sx] - 128.0f;
                    }
                // Rows, then columns.
                for (int y = 0; y < n; ++y)
                    for (int k = 0; k < n; ++k) {
                        float s = 0;
                        for (int i = 0; i < n; ++i) s += C[size_t(k) * n + i] * blk[size_t(y) * n + i];
                        tmp[size_t(y) * n + k] = s;
                    }
                for (int x = 0; x < n; ++x)
                    for (int k = 0; k < n; ++k) {
                        float s = 0;
                        for (int i = 0; i < n; ++i) s += C[size_t(k) * n + i] * tmp[size_t(i) * n + x];
                        const float q = Q[size_t(k) * n + x];
                        blk[size_t(k) * n + x] = std::round(s / q) * q;
                    }
                // Inverse.
                for (int x = 0; x < n; ++x)
                    for (int i = 0; i < n; ++i) {
                        float s = 0;
                        for (int k = 0; k < n; ++k) s += C[size_t(k) * n + i] * blk[size_t(k) * n + x];
                        tmp[size_t(i) * n + x] = s;
                    }
                for (int y = 0; y < n; ++y)
                    for (int i = 0; i < n; ++i) {
                        float s = 0;
                        for (int k = 0; k < n; ++k) s += C[size_t(k) * n + i] * tmp[size_t(y) * n + k];
                        const int sx = bxi * n + i, sy = byi * n + y;
                        if (sx < w && sy < h) plane[size_t(sy) * w + sx] = s + 128.0f;
                    }
            }
        });
    }

    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override {
        ImagePtr src = toImage(in[0], 0, 0);
        if (!src) return;
        static const int kLuma[64] = {16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
                                      14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
                                      18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
                                      49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
        static const int kChroma[64] = {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99,
                                        24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
                                        99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
                                        99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};
        const int w = src->w, h = src->h;
        const bool lin = ctx.linear();
        // Block size in full-resolution pixels, so the preview's blocks match the export's.
        const int n = std::clamp(int(std::round((8 << std::clamp(paramI(BlockSize), 0, 2)) * ctx.scale)), 2, 32);
        const float quality = std::clamp(paramF(Quality), 1.0f, 100.0f);
        const bool sub = paramB(Subsampling);
        const size_t N = size_t(w) * h;
        std::vector<float> Y(N), Cb(N), Cr(N);
        parallelFor(h, [&](int y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * w + x;
                const float* p = src->pixel(i);
                const float r = encode(lin, p[0]) * 255, g = encode(lin, p[1]) * 255, b = encode(lin, p[2]) * 255;
                Y[i] = 0.299f * r + 0.587f * g + 0.114f * b;
                Cb[i] = -0.168736f * r - 0.331264f * g + 0.5f * b + 128;
                Cr[i] = 0.5f * r - 0.418688f * g - 0.081312f * b + 128;
                if (!std::isfinite(Y[i])) Y[i] = Cb[i] = Cr[i] = 128;
            }
        });
        crush(Y, w, h, n, kLuma, quality);
        const int cw = sub ? (w + 1) / 2 : w, ch = sub ? (h + 1) / 2 : h;
        for (std::vector<float>* c : {&Cb, &Cr}) {
            std::vector<float> small(size_t(cw) * ch);
            for (int y = 0; y < ch; ++y)
                for (int x = 0; x < cw; ++x) {
                    if (!sub) {
                        small[size_t(y) * cw + x] = (*c)[size_t(y) * w + x];
                        continue;
                    }
                    float s = 0;
                    int k = 0;
                    for (int dy = 0; dy < 2; ++dy)
                        for (int dx = 0; dx < 2; ++dx)
                            if (2 * x + dx < w && 2 * y + dy < h) s += (*c)[size_t(2 * y + dy) * w + 2 * x + dx], ++k;
                    small[size_t(y) * cw + x] = s / std::max(1, k);
                }
            crush(small, cw, ch, n, kChroma, quality);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) (*c)[size_t(y) * w + x] = small[size_t(sub ? y / 2 : y) * cw + (sub ? x / 2 : x)];
        }
        auto result = std::make_shared<Image>(w, h);
        parallelFor(h, [&](int y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * w + x;
                const float yy = Y[i], cb = Cb[i] - 128, cr = Cr[i] - 128;
                const float rgb[3] = {yy + 1.402f * cr, yy - 0.344136f * cb - 0.714136f * cr, yy + 1.772f * cb};
                float* d = result->pixel(i);
                for (int k = 0; k < 3; ++k) d[k] = decode(lin, std::clamp(rgb[k] / 255.0f, 0.0f, 1.0f));
                d[3] = src->pixel(i)[3];
            }
        });
        // Mosh: blocks repeat the block above them (already moshed, so the drag cascades),
        // sometimes from a block to the side.
        const float mosh = paramF(Mosh);
        if (mosh > 0) {
            const uint32_t seed = seedParam(*this, Seed);
            const int bx = (w + n - 1) / n, by = (h + n - 1) / n;
            for (int byi = 1; byi < by; ++byi)
                parallelFor(bx, [&](int bxi) {
                    if (rnd(bxi, byi, seed, 1) >= mosh) return;
                    const float side = rnd(bxi, byi, seed, 2);
                    const int sbx = std::clamp(bxi + (side < 0.15f ? -1 : side > 0.85f ? 1 : 0), 0, bx - 1);
                    for (int y = 0; y < n && byi * n + y < h; ++y)
                        for (int x = 0; x < n && bxi * n + x < w; ++x) {
                            const int sx = std::min(w - 1, sbx * n + x), sy = (byi - 1) * n + y;
                            std::copy_n(result->pixel(size_t(sy) * w + sx), 3, result->pixel(size_t(byi * n + y) * w + bxi * n + x));
                        }
                });
        }
        out[0] = Value(ImagePtr(result));
    }
};

}  // namespace

void registerGlitchNodes(NodeRegistry& r) {
    r.add<RgbSplitNode>();
    r.add<ScanlineGlitchNode>();
    r.add<BlockGlitchNode>();
    r.add<JpegGlitchNode>();
}
