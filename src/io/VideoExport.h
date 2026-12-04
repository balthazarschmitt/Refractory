#pragma once
// Writing a video project to a movie file (File > Export Video, --render out.mp4): each frame is
// evaluated at full resolution and piped as 16-bit RGB into the user's ffmpeg, which encodes it
// with the source clip's sound. Settings come from the Video Output node.
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

struct EvalContext;
class Graph;
class Node;

namespace video {

struct ExportSettings {
    int preset = 0;  // VideoOutputNode::Preset
    int range = 0;   // VideoOutputNode::Range
    int quality = 18;
    int longEdge = 0;
    bool audio = true;
    int frameStart = 1, frameEnd = 1;  // scene frames, inclusive

    static ExportSettings fromNode(const Node& videoOutput, int frameStart, int frameEnd);
    const char* extension() const;  // ".mp4" or ".mov"
    bool hdr() const;               // HLG or PQ (never for H.264)
    bool alpha() const;             // ProRes 4444
};

// The sound to carry: a clip's audio stream, placed as its Movie Clip places the picture.
struct AudioPlan {
    std::string path;      // "" = no sound
    std::string codec;     // the clip's audio codec (ffprobe's name)
    double start = 0;      // seconds into the clip at the export's first frame (>= 0)
    double delay = 0;      // seconds of silence before the clip's sound starts
    double duration = 0;   // the export's length in seconds
    bool copy = false;     // copied unchanged (see planAudio)
};

// The audio for exporting frames [s.frameStart, s.frameEnd] of g at fps: the first Movie Clip
// with sound that feeds outputId. It is copied when the export starts at the clip's first frame
// and the container takes its codec; otherwise it is cut sample-exactly and re-encoded.
AudioPlan planAudio(const Graph& g, int outputId, const ExportSettings& s, int fpsNum, int fpsDen);

// The ffmpeg command line that encodes w x h frames piped on stdin (rgb48le, or rgba64le with
// alpha) into outPath.
std::vector<std::string> encoderArgs(const ExportSettings& s, int w, int h, int fpsNum, int fpsDen, const AudioPlan& audio,
                                     const std::string& outPath);

// The encoder an ExportSettings needs (libx264, libx265, prores_ks), and whether the installed
// ffmpeg has it.
const char* encoderName(const ExportSettings& s);
bool encoderAvailable(const ExportSettings& s);

// Renders and encodes. g is the project (animation is resolved into it frame by frame, so pass
// a copy the UI isn't drawing); base holds the device and image cache. progress(done, total) is
// called after each frame. False with err on failure or when cancelled (err "cancelled"); a
// partial file is removed.
bool exportVideo(Graph& g, int outputId, const std::string& outPath, const ExportSettings& s, const EvalContext& base,
                 std::string& err, const std::atomic<bool>* cancel = nullptr,
                 const std::function<void(int, int)>& progress = {});

// File > Export Video: exportVideo on a background thread so the UI never freezes. It renders a
// copy of the project (the JSON it was started with), as Exporter does for photos.
class ExportJob {
public:
    ~ExportJob();
    // gpu: run GPU nodes on the device (at full precision), as the viewers do.
    void start(const nlohmann::json& graph, int outputId, const std::string& outPath, const ExportSettings& s, bool gpu);
    void cancel() { cancel_ = true; }
    bool busy() const { return busy_; }
    void wait();  // blocks until the job ends (tests)

    struct Progress {
        int done = 0, total = 0;
        double elapsed = 0;     // seconds since start (frozen when it ends)
        double remaining = -1;  // estimated seconds left; -1 until a frame is done
    };
    Progress progress() const;
    // Set once busy() turns false: how the last job ended.
    struct Result {
        bool finished = false, ok = false, cancelled = false;
        std::string error, path;
        double seconds = 0;
    };
    Result result() const;

private:
    std::thread thread_;
    std::atomic<bool> cancel_{false}, busy_{false};
    mutable std::mutex mutex_;
    Progress progress_;
    Result result_;
    double startTime_ = 0;
};

}  // namespace video
