#pragma once
// Reading video clips through the user's FFmpeg (approach C of the video design): ffprobe for a
// clip's details, ffmpeg decoding frames into a pipe. Decoders sit behind video::Source so a
// library-based one (libavcodec) can replace the process later without touching callers.
//
// Frames are numbered from 0 at the clip's start, at the clip's own frame rate made constant
// (phones record variable frame rates; FFmpeg's fps filter evens them out, so frame n is always
// the same picture). Pixels are code values (FFmpeg's YUV to RGB, 0..1 in 16 bits): the Movie
// Clip node decodes the transfer curve, so changing its Color Space needs no new decode.
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/VideoColor.h"

namespace video {

struct Info {
    int w = 0, h = 0;  // as displayed (rotation applied)
    int fpsNum = 30, fpsDen = 1;
    int frames = 0;
    double duration = 0;  // seconds
    std::string codec, pixFmt;
    vcolor::Transfer transfer = vcolor::Rec709;
    vcolor::Primaries primaries = vcolor::P709;
    std::string matrix = "bt709";  // FFmpeg scale filter's in_color_matrix
    std::string trcTag, primariesTag;  // as tagged ("" when untagged or "unknown")
    bool fullRange = false;
    bool alpha = false;
    bool hasAudio = false;
    std::string audioCodec;
    int sampleRate = 0, channels = 0;
    double fps() const { return fpsDen > 0 && fpsNum > 0 ? double(fpsNum) / fpsDen : 30.0; }
};

// Whether a path looks like a clip Refractory opens (.mov, .mp4, .m4v).
bool isVideoPath(const std::string& pathU8);
// The file dialogs' filter for clips ("Videos|*.mov;*.mp4;*.m4v|All files|*.*").
extern const char* const kVideoFileFilter;
// Whether ffmpeg and ffprobe are on PATH, and the message to show when they aren't.
bool ffmpegAvailable();
const char* ffmpegMissingMessage();

// Reads a clip's details (cached per file and modification time). False with err on failure.
bool probe(const std::string& pathU8, Info& out, std::string& err);

// Size of a w x h frame fitted inside a long edge (never enlarged; edge 0 = full size).
void fitEdge(int w, int h, int edge, int& ow, int& oh);

// One decoded frame: 16-bit code values, 3 channels (4 with alpha), rows top first.
struct Frame {
    int w = 0, h = 0, channels = 3;
    std::vector<uint16_t> px;
    size_t bytes() const { return px.size() * 2; }
};
using FramePtr = std::shared_ptr<const Frame>;

class Source {
public:
    virtual ~Source() = default;
    virtual const Info& info() const = 0;
    // Frame n (0-based) scaled to w x h. Null with err when it can't be decoded; past the
    // clip's end, the last frame.
    virtual FramePtr frame(int n, int w, int h, std::string& err) = 0;
};

// Frames through decoder processes (one stream per output size, kept open for sequential reads,
// restarted for seeks). Hardware decoding is tried first and dropped for the clip if it fails.
std::unique_ptr<Source> openProcessSource(const std::string& pathU8, const Info& info);

// The shared frame cache: frames by (path, frame, size) within a memory budget, decoded through
// one Source per clip. Thread-safe; different clips decode in parallel.
class Cache {
public:
    static Cache& instance();
    // Frame n of the clip at w x h (decoding it if needed).
    FramePtr frame(const std::string& pathU8, int n, int w, int h, std::string& err);
    // Already decoded, without decoding (for the UI thread).
    FramePtr cached(const std::string& pathU8, int n, int w, int h);
    // Decodes frames [n, n + count) at w x h in the background (playback reading ahead). A newer
    // request replaces one not yet done.
    void prefetch(const std::string& pathU8, int n, int count, int w, int h);
    void setBudget(size_t bytes);
    void clear();

private:
    Cache() = default;
    struct Impl;
    Impl& impl();
};

}  // namespace video
