#include "io/VideoExport.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <future>
#include <memory>
#include <set>

#include "core/ColorManagement.h"
#include "core/OutputSpace.h"
#include "core/Parallel.h"
#include "core/VideoColor.h"
#include "graph/Animate.h"
#include "graph/Evaluator.h"
#include "graph/Graph.h"
#include "gpu/Device.h"
#include "io/ImageCache.h"
#include "io/Export.h"
#include "io/Paths.h"
#include "io/Process.h"
#include "io/Video.h"
#include "nodes/io/VideoNodes.h"

namespace video {

namespace {

std::string rate(int num, int den) { return std::to_string(num) + "/" + std::to_string(den); }

std::string seconds(double s) {
    char b[32];
    std::snprintf(b, sizeof b, "%.6f", std::max(s, 0.0));
    return b;
}

bool isMp4(const ExportSettings& s) { return s.preset == VideoOutputNode::PresetWeb || s.preset == VideoOutputNode::PresetWebHdr; }

// Whether the container takes the audio codec unchanged (and players and editors read it there).
bool copyable(const ExportSettings& s, const std::string& codec) {
    static const std::set<std::string> mp4 = {"aac", "mp3", "alac", "ac3", "eac3"};
    static const std::set<std::string> mov = {"aac", "alac", "pcm_s16le", "pcm_s16be", "pcm_s24le", "pcm_s24be", "pcm_f32le"};
    return (isMp4(s) ? mp4 : mov).count(codec) > 0;
}

// The Movie Clips that feed nodeId, nearest first (inputs in pin order, breadth first).
std::vector<const MovieClipNode*> clipsFeeding(const Graph& g, int nodeId) {
    std::vector<const MovieClipNode*> out;
    std::vector<int> queue = {nodeId};
    std::set<int> seen = {nodeId};
    for (size_t q = 0; q < queue.size(); ++q) {
        const Node* n = g.find(queue[q]);
        if (!n) continue;
        if (auto* clip = dynamic_cast<const MovieClipNode*>(n)) out.push_back(clip);
        for (int pin = 0; pin < int(n->info().inputs.size()); ++pin)
            if (const Link* l = g.inputLink(n->id, pin); l && seen.insert(l->fromNode).second) queue.push_back(l->fromNode);
    }
    return out;
}

}  // namespace

ExportSettings ExportSettings::fromNode(const Node& n, int frameStart, int frameEnd) {
    ExportSettings s;
    s.preset = std::clamp(n.paramI(0), 0, int(VideoOutputNode::PresetProRes4444));
    s.range = std::clamp(n.paramI(1), 0, int(VideoOutputNode::RangePQ));
    s.quality = std::clamp(n.paramI(2), 0, 51);
    s.longEdge = std::max(0, n.paramI(3));
    s.audio = n.paramB(4);
    s.frameStart = frameStart;
    s.frameEnd = std::max(frameStart, frameEnd);
    return s;
}

const char* ExportSettings::extension() const { return isMp4(*this) ? ".mp4" : ".mov"; }

bool ExportSettings::hdr() const { return preset != VideoOutputNode::PresetWeb && range != VideoOutputNode::RangeSDR; }

bool ExportSettings::alpha() const { return preset == VideoOutputNode::PresetProRes4444; }

const char* encoderName(const ExportSettings& s) {
    switch (s.preset) {
    case VideoOutputNode::PresetWeb: return "libx264";
    case VideoOutputNode::PresetWebHdr: return "libx265";
    default: return "prores_ks";
    }
}

bool encoderAvailable(const ExportSettings& s) {
    static std::string list;
    static bool listed = false;
    if (!listed) {
        listed = proc::run({"ffmpeg", "-hide_banner", "-encoders"}, list) == 0;
        if (!listed) return false;
    }
    return list.find(std::string(" ") + encoderName(s) + " ") != std::string::npos;
}

AudioPlan planAudio(const Graph& g, int outputId, const ExportSettings& s, int fpsNum, int fpsDen) {
    AudioPlan a;
    if (!s.audio) return a;
    const double fps = fpsDen > 0 && fpsNum > 0 ? double(fpsNum) / fpsDen : 30.0;
    for (const MovieClipNode* clip : clipsFeeding(g, outputId)) {
        Info info;
        if (!clip->clipInfo(info) || !info.hasAudio) continue;
        a.path = clip->paramS(0);
        a.codec = info.audioCodec;
        const int startFrame = clip->paramI(2), offset = clip->paramI(3);
        // The picture shows clip frame (scene frame - Start Frame + Offset), at the clip's own
        // rate: the sound follows the same mapping.
        if (s.frameStart >= startFrame) {
            a.start = double(s.frameStart - startFrame + offset) / info.fps();
        } else {
            a.start = double(offset) / info.fps();
            a.delay = double(startFrame - s.frameStart) / fps;
        }
        a.duration = double(s.frameEnd - s.frameStart + 1) / fps;
        // Copying can only cut at packet boundaries, so only a sound that starts at its own
        // beginning is copied.
        a.copy = a.start == 0 && a.delay == 0 && copyable(s, a.codec);
        break;
    }
    return a;
}

std::vector<std::string> encoderArgs(const ExportSettings& s, int w, int h, int fpsNum, int fpsDen, const AudioPlan& audio,
                                     const std::string& outPath) {
    int ow = w, oh = h;
    fitEdge(w, h, s.longEdge, ow, oh);
    // 4:2:0 and 4:2:2 need even sizes.
    ow = std::max(2, ow & ~1);
    oh = std::max(2, oh & ~1);

    std::vector<std::string> a = {"ffmpeg", "-y", "-nostdin", "-hide_banner", "-v", "error",
                                  "-f", "rawvideo", "-pix_fmt", s.alpha() ? "rgba64le" : "rgb48le",
                                  "-video_size", std::to_string(w) + "x" + std::to_string(h),
                                  "-framerate", rate(fpsNum, fpsDen), "-i", "-"};
    const bool sound = !audio.path.empty();
    if (sound) {
        // Input seeking: decoded and then trimmed to the exact sample.
        if (audio.start > 0) a.insert(a.end(), {"-ss", seconds(audio.start)});
        a.insert(a.end(), {"-i", audio.path});
    }
    a.insert(a.end(), {"-map", "0:v:0"});
    if (sound) a.insert(a.end(), {"-map", "1:a:0"});

    const bool hdr = s.hdr();
    const char* matrix = hdr ? "bt2020" : "bt709";
    const char* pixFmt = "yuv420p";
    switch (s.preset) {
    case VideoOutputNode::PresetWeb: pixFmt = "yuv420p"; break;
    case VideoOutputNode::PresetWebHdr: pixFmt = "yuv420p10le"; break;
    case VideoOutputNode::PresetProRes: pixFmt = "yuv422p10le"; break;
    default: pixFmt = "yuva444p10le"; break;
    }
    const char* prim = hdr ? "bt2020" : "bt709";
    const char* trc = !hdr ? "bt709" : s.range == VideoOutputNode::RangeHLG ? "arib-std-b67" : "smpte2084";
    const char* space = hdr ? "bt2020nc" : "bt709";
    // setparams tags the frames themselves: piped RGB frames carry "unspecified" primaries and
    // transfer, which override the -color_* encoder flags below in FFmpeg 7.
    a.insert(a.end(), {"-vf", "scale=" + std::to_string(ow) + ":" + std::to_string(oh) +
                                  ":flags=bicubic+accurate_rnd+full_chroma_int:out_color_matrix=" + matrix +
                                  ":out_range=tv,format=" + pixFmt + ",setparams=range=tv:color_primaries=" + prim +
                                  ":color_trc=" + trc + ":colorspace=" + space});
    const std::string crf = std::to_string(s.quality);
    switch (s.preset) {
    case VideoOutputNode::PresetWeb:
        // No -profile: x264 picks High for 8-bit 4:2:0, and a fixed High would refuse CRF 0
        // (lossless needs High 4:4:4 Predictive).
        a.insert(a.end(), {"-c:v", "libx264", "-preset", "medium", "-crf", crf});
        break;
    case VideoOutputNode::PresetWebHdr: {
        // x265 writes the colour tags into the stream only through its own params; "hvc1" is
        // the tag Apple's players need for HEVC in .mp4.
        std::string x = std::string("log-level=error:colorprim=") + prim + ":transfer=" + trc + ":colormatrix=" + space +
                        ":range=limited";
        if (s.range == VideoOutputNode::RangePQ)
            x += ":hdr10=1:repeat-headers=1:master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)"
                 "L(10000000,50):max-cll=1000,400";
        a.insert(a.end(), {"-c:v", "libx265", "-preset", "medium", "-crf", crf, "-tag:v", "hvc1", "-x265-params", x});
        break;
    }
    case VideoOutputNode::PresetProRes:
        a.insert(a.end(), {"-c:v", "prores_ks", "-profile:v", "3", "-vendor", "apl0"});
        break;
    default:
        a.insert(a.end(), {"-c:v", "prores_ks", "-profile:v", "4", "-alpha_bits", "16", "-vendor", "apl0"});
        break;
    }
    a.insert(a.end(), {"-color_primaries", prim, "-color_trc", trc, "-colorspace", space, "-color_range", "tv"});

    if (sound) {
        if (audio.copy) {
            a.insert(a.end(), {"-c:a", "copy"});
        } else {
            if (audio.delay > 0) {
                const long ms = std::lround(audio.delay * 1000.0);
                a.insert(a.end(), {"-af", "adelay=" + std::to_string(ms) + ":all=1"});
            }
            if (isMp4(s))
                a.insert(a.end(), {"-c:a", "aac", "-b:a", "320k"});
            else
                a.insert(a.end(), {"-c:a", "pcm_s24le"});
        }
    }
    // The picture sets the length: the sound is cut to it (and a shorter one ends early).
    a.insert(a.end(), {"-t", seconds(double(s.frameEnd - s.frameStart + 1) * fpsDen / fpsNum)});
    if (isMp4(s)) a.insert(a.end(), {"-movflags", "+faststart"});
    a.push_back(outPath);
    return a;
}

namespace {

// One rendered frame as the 16-bit code values the encoder reads.
std::shared_ptr<std::vector<uint16_t>> codeValues(const ImagePtr& scene, const ColorManagement& cm, const ExportSettings& s) {
    const int ch = s.alpha() ? 4 : 3;
    auto out = std::make_shared<std::vector<uint16_t>>(scene->pixelCount() * ch);
    auto q = [](float v) { return uint16_t(std::lround(std::clamp(std::isfinite(v) ? v : 0.0f, 0.0f, 1.0f) * 65535.0f)); };
    if (!s.hdr()) {
        // SDR: what the viewer shows (the view transform's sRGB display values), which players
        // show unchanged for Rec.709 video.
        const ImagePtr disp = colormgmt::displayImage(scene, cm);
        parallelFor(disp->h, [&](int y) {
            for (int x = 0; x < disp->w; ++x) {
                const size_t i = size_t(y) * disp->w + x;
                const float* p = disp->pixel(i);
                uint16_t* d = out->data() + i * ch;
                for (int c = 0; c < ch; ++c) d[c] = q(p[c]);
            }
        });
        return out;
    }
    // HDR: scene light with the exposure, no view transform (as photo exports in Rec.2100 PQ).
    const vcolor::Transfer t = s.range == VideoOutputNode::RangeHLG ? vcolor::HLG : vcolor::PQ;
    const float exposure = std::exp2(cm.exposure);
    parallelFor(scene->h, [&](int y) {
        for (int x = 0; x < scene->w; ++x) {
            const size_t i = size_t(y) * scene->w + x;
            const float* p = scene->pixel(i);
            float c[3];
            for (int k = 0; k < 3; ++k) c[k] = (std::isfinite(p[k]) ? p[k] : 0.0f) * exposure;
            vcolor::encodePixel(t, vcolor::P2020, c);
            uint16_t* d = out->data() + i * ch;
            for (int k = 0; k < 3; ++k) d[k] = q(c[k]);
            if (ch == 4) d[3] = q(p[3]);
        }
    });
    return out;
}

}  // namespace

bool exportVideo(Graph& g, int outputId, const std::string& outPath, const ExportSettings& s, const EvalContext& base,
                 std::string& err, const std::atomic<bool>* cancel, const std::function<void(int, int)>& progress) {
    if (!ffmpegAvailable()) {
        err = ffmpegMissingMessage();
        return false;
    }
    if (!encoderAvailable(s)) {
        err = std::string("This FFmpeg has no ") + encoderName(s) + " encoder: install a full FFmpeg build, or pick another preset.";
        return false;
    }
    if (!g.find(outputId)) {
        err = "The project has no Video Output node";
        return false;
    }
    const VideoSettings vs = g.video.value_or(VideoSettings{});
    if (!g.video) g.video = vs;
    EvalContext ctx = base;
    ctx.proxy = false;
    ctx.roi = nullptr;
    ctx.cancel = cancel;  // a slow frame stops part way instead of finishing first
    initContextSize(g, ctx);
    Evaluator ev;
    ev.releaseIntermediates = true;
    const AudioPlan audio = planAudio(g, outputId, s, vs.fpsNum, vs.fpsDen);

    proc::Process enc;
    std::future<bool> writing;  // the previous frame, written while the next one renders
    int w = 0, h = 0;
    const int total = s.frameEnd - s.frameStart + 1;
    auto fail = [&](const std::string& why) {
        if (writing.valid()) writing.wait();
        enc.kill();
        enc.wait();
        std::error_code ec;
        std::filesystem::remove(u8ToPath(outPath), ec);
        err = why;
        return false;
    };
    try {
        for (int f = s.frameStart; f <= s.frameEnd; ++f) {
            if (cancel && cancel->load()) return fail("cancelled");
            g.video->frame = f;
            anim::resolve(g, f);
            ctx.frame = f;
            ImagePtr img = ev.evaluateDisplay(g, outputId, ctx);
            if (cancel && cancel->load()) return fail("cancelled");
            if (!img) return fail("Video Output produced no image at frame " + std::to_string(f) + " (is its input connected?)");
            if (f == s.frameStart) {
                w = img->w, h = img->h;
                proc::Process::Options o;
                o.pipeStdin = true;
                o.pipeStdout = false;
                if (!enc.start(encoderArgs(s, w, h, vs.fpsNum, vs.fpsDen, audio, outPath), o)) return fail(enc.error());
            } else if (img->w != w || img->h != h) {
                img = resizeLanczos(*img, w, h);  // a size change mid-clip: keep the stream's size
            }
            auto bytes = codeValues(img, ctx.colorManagement, s);
            if (writing.valid() && !writing.get()) {
                enc.closeStdin();
                enc.wait();
                return fail("ffmpeg stopped: " + enc.error());
            }
            writing = std::async(std::launch::async, [&enc, bytes] { return enc.write(bytes->data(), bytes->size() * 2); });
            if (progress) progress(f - s.frameStart + 1, total);
        }
    } catch (const std::exception& e) {
        return fail(std::string("evaluation failed: ") + e.what());
    }
    const bool lastOk = !writing.valid() || writing.get();
    enc.closeStdin();
    const int code = enc.wait();
    if (!lastOk || code != 0) {
        const std::string why = enc.error();
        std::error_code ec;
        std::filesystem::remove(u8ToPath(outPath), ec);
        err = "ffmpeg failed" + (why.empty() ? std::string() : ": " + why);
        return false;
    }
    return true;
}

namespace {

double nowSeconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

}  // namespace

ExportJob::~ExportJob() {
    cancel_ = true;
    if (thread_.joinable()) thread_.join();
}

void ExportJob::wait() {
    if (thread_.joinable()) thread_.join();
}

void ExportJob::start(const nlohmann::json& graph, int outputId, const std::string& outPath, const ExportSettings& s, bool gpu) {
    if (thread_.joinable()) thread_.join();  // a finished job's thread
    cancel_ = false;
    {
        std::lock_guard lock(mutex_);
        progress_ = {};
        progress_.total = std::max(1, s.frameEnd - s.frameStart + 1);
        result_ = {};
        result_.path = outPath;
        startTime_ = nowSeconds();
    }
    busy_ = true;
    thread_ = std::thread([this, graph, outputId, outPath, s, gpu] {
        std::string err;
        bool ok = false;
        try {
            Graph g;
            g.fromJson(graph);
            ImageCache cache;
            EvalContext ctx;
            ctx.cache = &cache;
            ctx.gpu = gpu && gpu::available();
            ctx.gpuHalf = false;
            ok = exportVideo(g, outputId, outPath, s, ctx, err, &cancel_, [this](int done, int total) {
                std::lock_guard lock(mutex_);
                const double t = nowSeconds() - startTime_;
                progress_.done = done;
                progress_.total = total;
                progress_.elapsed = t;
                progress_.remaining = done > 0 ? t / done * (total - done) : -1;
            });
        } catch (const std::exception& e) {
            err = e.what();
        }
        {
            std::lock_guard lock(mutex_);
            progress_.elapsed = nowSeconds() - startTime_;
            progress_.remaining = 0;
            result_.finished = true;
            result_.ok = ok;
            result_.cancelled = !ok && err == "cancelled";
            result_.error = result_.cancelled ? std::string() : err;
            result_.seconds = progress_.elapsed;
        }
        busy_ = false;
    });
}

ExportJob::Progress ExportJob::progress() const {
    std::lock_guard lock(mutex_);
    Progress p = progress_;
    if (busy_) p.elapsed = nowSeconds() - startTime_;  // keeps counting between frames
    return p;
}

ExportJob::Result ExportJob::result() const {
    std::lock_guard lock(mutex_);
    return result_;
}

}  // namespace video
