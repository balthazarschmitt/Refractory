#pragma once
// Video transfer curves and primaries, between a clip's code values (after FFmpeg's YUV to RGB,
// 0..1) and the working space (scene-linear Rec.709, 1.0 = diffuse white).
//
// SDR clips are display-referred: Rec.709 video is decoded with BT.1886's 2.4 gamma, as a
// reference monitor shows it (and as DaVinci Resolve's Rec.709 Gamma 2.4 does). HDR clips use
// absolute light: PQ is in nits and HLG is shown on a 1000-nit display (BT.2100's OOTF, system
// gamma 1.2). Both are divided by BT.2408's reference white (203 nits, kHdrReferenceWhite), so
// white paper lands on 1.0 in either and highlights go above it.
namespace vcolor {

enum Transfer { Rec709 = 0, SRGB, HLG, PQ, Linear, kTransferCount };
enum Primaries { P709 = 0, P2020, kPrimariesCount };

// FFmpeg's color_transfer / color_primaries names (ffprobe) to ours. Unknown or unset names give
// Rec.709, as players assume for untagged video.
Transfer transferFromName(const char* ffmpegName);
Primaries primariesFromName(const char* ffmpegName);
// The names FFmpeg's encoder flags take (-color_trc, -color_primaries, -colorspace).
const char* transferName(Transfer t);
const char* primariesName(Primaries p);

// One RGB pixel, code values 0..1, to linear Rec.709 in place. HLG's OOTF mixes the channels
// (it scales by the pixel's brightness), so the whole pixel is converted at once. Out-of-gamut
// colours from Rec.2020 are pulled into Rec.709 by hue-preserving compression.
void decodePixel(Transfer t, Primaries p, float rgb[3]);
// Linear Rec.709 (1.0 = reference white) to code values 0..1 for an export, the inverse of
// decodePixel. HDR exports keep values above 1 up to the format's peak (PQ 10,000 nits, HLG
// 1000); SDR exports must be view-transformed first and are clipped to 0..1.
void encodePixel(Transfer t, Primaries p, float rgb[3]);

// Single-channel curves, for tests and tables. HLG here is only the OETF (no OOTF).
float hlgOetfInverse(float e);  // signal 0..1 to scene light 0..1
float hlgOetf(float e);
float pqDecodeNits(float signal);  // signal 0..1 to nits

}  // namespace vcolor
