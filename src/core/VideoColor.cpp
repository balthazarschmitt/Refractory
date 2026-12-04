#include "core/VideoColor.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/ColorScience.h"
#include "core/OutputSpace.h"

namespace vcolor {

namespace {

// BT.2100 HLG constants.
constexpr float kA = 0.17883277f, kB = 0.28466892f, kC = 0.55991073f;
constexpr float kHlgPeak = 1000.0f;  // nits of the display the OOTF assumes
constexpr float kHlgGamma = 1.2f;    // its system gamma at 1000 nits

// Rec.2020 luma, for HLG's OOTF (which works in Rec.2020 RGB).
float luma2020(const float c[3]) { return 0.2627f * c[0] + 0.6780f * c[1] + 0.0593f * c[2]; }

const outspace::Mat3& to2020() { return outspace::fromRec709(outspace::Rec2020); }

const outspace::Mat3& from2020() {
    static const outspace::Mat3 inv = [] {
        const auto& m = to2020();
        const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                           m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
        outspace::Mat3 r{};
        r[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) / det;
        r[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det;
        r[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det;
        r[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) / det;
        r[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det;
        r[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det;
        r[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) / det;
        r[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det;
        r[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det;
        return r;
    }();
    return inv;
}

float bt1886Decode(float v) { return std::pow(std::max(v, 0.0f), 2.4f); }
float bt1886Encode(float v) { return std::pow(std::clamp(v, 0.0f, 1.0f), 1.0f / 2.4f); }

float pqEncodeNits(float nits) { return outspace::pqEncode(nits); }

}  // namespace

Transfer transferFromName(const char* n) {
    if (!n) return Rec709;
    if (!std::strcmp(n, "arib-std-b67")) return HLG;
    if (!std::strcmp(n, "smpte2084")) return PQ;
    if (!std::strcmp(n, "iec61966-2-1") || !std::strcmp(n, "iec61966_2_1")) return SRGB;
    if (!std::strcmp(n, "linear")) return Linear;
    return Rec709;  // bt709, smpte170m, bt470bg, bt2020-10, unknown...
}

Primaries primariesFromName(const char* n) {
    return n && !std::strcmp(n, "bt2020") ? P2020 : P709;
}

const char* transferName(Transfer t) {
    switch (t) {
    case HLG: return "arib-std-b67";
    case PQ: return "smpte2084";
    case SRGB: return "iec61966-2-1";
    case Linear: return "linear";
    default: return "bt709";
    }
}

const char* primariesName(Primaries p) { return p == P2020 ? "bt2020" : "bt709"; }

float hlgOetfInverse(float e) {
    e = std::clamp(e, 0.0f, 1.0f);
    return e <= 0.5f ? e * e / 3.0f : (std::exp((e - kC) / kA) + kB) / 12.0f;
}

float hlgOetf(float l) {
    l = std::max(l, 0.0f);
    return l <= 1.0f / 12.0f ? std::sqrt(3.0f * l) : std::min(kA * std::log(12.0f * l - kB) + kC, 1.0f);
}

float pqDecodeNits(float s) {
    constexpr double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0, c1 = 3424.0 / 4096.0,
                     c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
    const double p = std::pow(std::clamp(double(s), 0.0, 1.0), 1.0 / m2);
    return float(10000.0 * std::pow(std::max(p - c1, 0.0) / (c2 - c3 * p), 1.0 / m1));
}

void decodePixel(Transfer t, Primaries p, float c[3]) {
    switch (t) {
    case Rec709:
        for (int k = 0; k < 3; ++k) c[k] = bt1886Decode(c[k]);
        break;
    case SRGB:
        for (int k = 0; k < 3; ++k) c[k] = float(outspace::decode(outspace::sRGB, std::clamp(c[k], 0.0f, 1.0f)));
        break;
    case PQ:
        for (int k = 0; k < 3; ++k) c[k] = pqDecodeNits(c[k]) / outspace::kHdrReferenceWhite;
        break;
    case HLG: {
        float e[3];
        for (int k = 0; k < 3; ++k) e[k] = hlgOetfInverse(c[k]);
        // OOTF in the signal's own primaries (Rec.2020 for HLG; the luma weights assume them).
        const float ys = luma2020(e);
        const float gain = ys > 0.0f ? kHlgPeak * std::pow(ys, kHlgGamma - 1.0f) : 0.0f;
        for (int k = 0; k < 3; ++k) c[k] = gain * e[k] / outspace::kHdrReferenceWhite;
        break;
    }
    case Linear:
    default: break;
    }
    if (p == P2020) {
        const float in[3] = {c[0], c[1], c[2]};
        outspace::apply(from2020(), in, c);
        colorsci::compressToGamut(c);
    }
}

void encodePixel(Transfer t, Primaries p, float c[3]) {
    if (p == P2020) {
        const float in[3] = {c[0], c[1], c[2]};
        outspace::apply(to2020(), in, c);
    }
    switch (t) {
    case Rec709:
        for (int k = 0; k < 3; ++k) c[k] = bt1886Encode(c[k]);
        break;
    case SRGB:
        for (int k = 0; k < 3; ++k) c[k] = outspace::encode(outspace::sRGB, std::clamp(c[k], 0.0f, 1.0f));
        break;
    case PQ:
        for (int k = 0; k < 3; ++k) c[k] = pqEncodeNits(std::max(c[k], 0.0f) * outspace::kHdrReferenceWhite);
        break;
    case HLG: {
        // Display light relative to the 1000-nit peak, clipped there (HLG can't go brighter).
        float d[3];
        for (int k = 0; k < 3; ++k) d[k] = std::clamp(c[k] * outspace::kHdrReferenceWhite / kHlgPeak, 0.0f, 1.0f);
        // Inverse OOTF: Yd = Ys^gamma, so the scene light is E = D * Yd^((1 - gamma) / gamma).
        const float yd = luma2020(d);
        const float k0 = yd > 0.0f ? std::pow(yd, (1.0f - kHlgGamma) / kHlgGamma) : 0.0f;
        for (int k = 0; k < 3; ++k) c[k] = hlgOetf(d[k] * k0);
        break;
    }
    case Linear:
    default: break;
    }
}

}  // namespace vcolor
