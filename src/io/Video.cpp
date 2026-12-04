#include "io/Video.h"
#include "io/VideoProxy.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <list>
#include <map>
#include <thread>
#include <condition_variable>
#include <tuple>

#include <nlohmann/json.hpp>

#include "io/Paths.h"
#include "io/Process.h"

namespace video {

namespace {

std::string lowerExt(const std::string& pathU8) {
    std::string e = u8ToPath(pathU8).extension().string();
    for (auto& c : e) c = char(std::tolower((unsigned char)c));
    return e;
}

// "30000/1001" -> 30000, 1001. False for "0/0" and junk.
bool parseRate(const std::string& s, int& num, int& den) {
    const size_t slash = s.find('/');
    try {
        const double n = std::stod(s.substr(0, slash));
        const double d = slash == std::string::npos ? 1.0 : std::stod(s.substr(slash + 1));
        if (!(n > 0) || !(d > 0) || n / d > 1000) return false;
        num = int(n);
        den = int(d);
        return true;
    } catch (...) {
        return false;
    }
}

std::string str(const nlohmann::json& o, const char* k) {
    auto it = o.find(k);
    return it != o.end() && it->is_string() ? it->get<std::string>() : std::string();
}

double num(const nlohmann::json& o, const char* k, double def = 0) {
    auto it = o.find(k);
    if (it == o.end()) return def;
    if (it->is_number()) return it->get<double>();
    if (it->is_string()) try {
            return std::stod(it->get<std::string>());
        } catch (...) {
        }
    return def;
}

// FFmpeg's color_space names to the scale filter's in_color_matrix values.
std::string matrixFor(const std::string& space, int h) {
    if (space == "bt2020nc" || space == "bt2020c") return "bt2020";
    if (space == "bt709") return "bt709";
    if (space == "smpte170m" || space == "bt470bg") return "bt601";
    if (space == "smpte240m") return "smpte240m";
    if (space == "fcc") return "fcc";
    // Untagged: what players assume, HD and up as Rec.709, SD as Rec.601.
    return h >= 720 ? "bt709" : "bt601";
}

std::string fileKey(const std::string& pathU8) {
    std::error_code ec;
    const auto p = u8ToPath(pathU8);
    const auto t = std::filesystem::last_write_time(p, ec).time_since_epoch().count();
    const auto sz = std::filesystem::file_size(p, ec);
    return pathU8 + "|" + std::to_string(t) + "|" + std::to_string(sz);
}

}  // namespace

const char* const kVideoFileFilter = "Videos|*.mov;*.mp4;*.m4v|All files|*.*";

bool isVideoPath(const std::string& pathU8) {
    const std::string e = lowerExt(pathU8);
    return e == ".mov" || e == ".mp4" || e == ".m4v";
}

bool ffmpegAvailable() { return proc::onPath("ffmpeg") && proc::onPath("ffprobe"); }

const char* ffmpegMissingMessage() {
#ifdef _WIN32
    return "Video needs FFmpeg: install it (for example from gyan.dev or with winget install ffmpeg) and make sure "
           "ffmpeg.exe and ffprobe.exe are on PATH, then restart Refractory.";
#else
    return "Video needs FFmpeg: install it (sudo apt install ffmpeg) so ffmpeg and ffprobe are on PATH.";
#endif
}

void fitEdge(int w, int h, int edge, int& ow, int& oh) {
    ow = w;
    oh = h;
    if (edge <= 0 || std::max(w, h) <= edge) return;
    const double s = double(edge) / std::max(w, h);
    ow = std::max(1, int(std::lround(w * s)));
    oh = std::max(1, int(std::lround(h * s)));
}

bool probe(const std::string& pathU8, Info& out, std::string& err) {
    static std::mutex m;
    static std::map<std::string, Info> known;
    const std::string key = fileKey(pathU8);
    {
        std::lock_guard lock(m);
        if (auto it = known.find(key); it != known.end()) {
            out = it->second;
            return true;
        }
    }
    if (!ffmpegAvailable()) {
        err = ffmpegMissingMessage();
        return false;
    }
    std::string text, perr;
    const int code = proc::run({"ffprobe", "-v", "error", "-of", "json", "-show_streams", "-show_format", "--", pathU8}, text, &perr);
    if (code != 0) {
        err = perr.empty() ? "ffprobe couldn't read the clip" : perr;
        return false;
    }
    nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (!j.is_object() || !j.contains("streams") || !j["streams"].is_array()) {
        err = "ffprobe gave no stream list";
        return false;
    }
    Info info;
    bool haveVideo = false;
    for (const auto& s : j["streams"]) {
        const std::string type = str(s, "codec_type");
        if (type == "video" && !haveVideo) {
            // Cover art in .mp4/.mov is a one-picture "video" stream: skip it.
            if (s.contains("disposition") && s["disposition"].value("attached_pic", 0)) continue;
            haveVideo = true;
            info.w = int(num(s, "width"));
            info.h = int(num(s, "height"));
            info.codec = str(s, "codec_name");
            info.pixFmt = str(s, "pix_fmt");
            if (!parseRate(str(s, "avg_frame_rate"), info.fpsNum, info.fpsDen))
                parseRate(str(s, "r_frame_rate"), info.fpsNum, info.fpsDen);
            const std::string trc = str(s, "color_transfer"), prim = str(s, "color_primaries"), space = str(s, "color_space");
            info.trcTag = trc == "unknown" ? "" : trc;
            info.primariesTag = prim == "unknown" ? "" : prim;
            info.transfer = vcolor::transferFromName(trc.c_str());
            info.primaries = vcolor::primariesFromName(prim.c_str());
            // HDR clips often carry only the matrix: an untagged-primaries Rec.2020 matrix means
            // Rec.2020 video.
            if (prim.empty() && (space == "bt2020nc" || space == "bt2020c")) info.primaries = vcolor::P2020;
            info.matrix = matrixFor(space, info.h);
            info.fullRange = str(s, "color_range") == "pc";
            info.alpha = info.pixFmt.find("yuva") != std::string::npos || info.pixFmt.find("rgba") != std::string::npos ||
                         info.pixFmt.find("argb") != std::string::npos || info.pixFmt.find("bgra") != std::string::npos ||
                         info.pixFmt.find("gbrap") != std::string::npos;
            info.duration = num(s, "duration");
            // FFmpeg turns the picture upright when decoding; report the size it comes out at.
            int rot = 0;
            if (s.contains("side_data_list") && s["side_data_list"].is_array())
                for (const auto& sd : s["side_data_list"])
                    if (sd.contains("rotation")) rot = int(num(sd, "rotation"));
            if (std::abs(rot) % 180 == 90) std::swap(info.w, info.h);
        } else if (type == "audio" && !info.hasAudio) {
            info.hasAudio = true;
            info.audioCodec = str(s, "codec_name");
            info.sampleRate = int(num(s, "sample_rate"));
            info.channels = int(num(s, "channels"));
        }
    }
    if (!haveVideo || info.w <= 0 || info.h <= 0) {
        err = "The file has no video stream";
        return false;
    }
    if (info.duration <= 0 && j.contains("format")) info.duration = num(j["format"], "duration");
    info.frames = std::max(1, int(std::floor(info.duration * info.fps() + 0.5)));
    std::lock_guard lock(m);
    known[key] = info;
    out = info;
    return true;
}

namespace {

class ProcessSource : public Source {
public:
    ProcessSource(std::string path, Info info) : path_(std::move(path)), info_(std::move(info)) {}
    const Info& info() const override { return info_; }

    FramePtr frame(int n, int w, int h, std::string& err) override {
        std::lock_guard lock(mutex_);
        n = std::clamp(n, 0, std::max(0, info_.frames - 1));
        Stream* s = nullptr;
        for (auto& st : streams_)
            if (st->w == w && st->h == h) s = st.get();
        // A short jump forward reads through; anything else starts the decoder at the frame.
        constexpr int kReadThrough = 30;
        if (!s || !s->proc || !s->proc->running() || n < s->next || n > s->next + kReadThrough) {
            if (!s) {
                // Keep a stream per size (preview, draft, full), the oldest dropped first.
                if (streams_.size() >= 3) streams_.erase(streams_.begin());
                streams_.push_back(std::make_unique<Stream>());
                s = streams_.back().get();
                s->w = w;
                s->h = h;
            }
            if (!startStream(*s, n, err)) return nullptr;
        }
        const int ch = info_.alpha ? 4 : 3;
        while (s->next <= n) {
            auto f = std::make_shared<Frame>();
            f->w = w;
            f->h = h;
            f->channels = ch;
            f->px.resize(size_t(w) * h * ch);
            if (!s->proc->readFull(f->px.data(), f->bytes())) {
                // The stream ended early: the clip is shorter than its duration said, or the
                // hardware decoder gave up (retry in software once).
                const std::string why = s->proc->error();
                s->proc.reset();
                if (hwaccel_ && s->next == s->start) {
                    hwaccel_ = false;
                    if (startStream(*s, n, err)) continue;
                }
                if (s->last) return s->last;  // past the real end: hold the last frame
                err = why.empty() ? "ffmpeg returned no frames" : why;
                return nullptr;
            }
            s->last = std::move(f);
            ++s->next;
        }
        return s->last;
    }

private:
    struct Stream {
        int w = 0, h = 0;
        int start = 0, next = 0;  // first frame of this run, and the next frame it will produce
        std::unique_ptr<proc::Process> proc;  // kills a running decoder when replaced
        FramePtr last;
    };

    bool startStream(Stream& s, int n, std::string& err) {
        s.proc = std::make_unique<proc::Process>();
        s.last.reset();
        // Seek a quarter frame early: -ss drops frames before the time, and rounding must never
        // drop frame n itself. The fps filter then rounds the first frame to tick 0.
        const double fps = info_.fps();
        const double t = std::max(0.0, (n - 0.25) / fps);
        char ts[32];
        std::snprintf(ts, sizeof ts, "%.6f", t);
        std::string vf = "fps=" + std::to_string(info_.fpsNum) + "/" + std::to_string(info_.fpsDen) + ":round=near,";
        vf += "scale=" + std::to_string(s.w) + ":" + std::to_string(s.h) +
              ":flags=bicubic+accurate_rnd+full_chroma_int:in_color_matrix=" + info_.matrix +
              ":in_range=" + (info_.fullRange ? "pc" : "tv") + ":out_range=pc";
        std::vector<std::string> args = {"ffmpeg", "-nostdin", "-hide_banner", "-v", "error"};
        if (hwaccel_) args.insert(args.end(), {"-hwaccel", "auto"});
        args.insert(args.end(), {"-ss", ts, "-i", path_, "-map", "0:v:0", "-an", "-sn", "-vf", vf, "-f", "rawvideo", "-pix_fmt",
                                 info_.alpha ? "rgba64le" : "rgb48le", "-"});
        if (!s.proc->start(args)) {
            err = s.proc->error();
            return false;
        }
        s.start = s.next = n;
        return true;
    }

    std::mutex mutex_;
    std::string path_;
    Info info_;
    bool hwaccel_ = true;
    std::vector<std::unique_ptr<Stream>> streams_;
};

}  // namespace

std::unique_ptr<Source> openProcessSource(const std::string& pathU8, const Info& info) {
    return std::make_unique<ProcessSource>(pathU8, info);
}

// ---- Cache

struct Cache::Impl {
    using Key = std::tuple<std::string, int, int, int>;  // path, frame, w, h
    std::mutex mutex;
    std::map<std::string, std::shared_ptr<Source>> sources;
    std::list<std::pair<Key, FramePtr>> lru;  // most recent first
    std::map<Key, std::list<std::pair<Key, FramePtr>>::iterator> index;
    size_t bytes = 0, budget = size_t(1) << 30;

    // Reading ahead: one background thread decoding the latest request.
    struct Job {
        std::string path;
        int n = 0, count = 0, w = 0, h = 0;
    };
    std::mutex jobMutex;
    std::condition_variable jobCv;
    Job job;
    uint64_t jobGen = 0;
    bool jobStop = false;
    std::thread reader;

    ~Impl() {
        {
            std::lock_guard lock(jobMutex);
            jobStop = true;
        }
        jobCv.notify_all();
        if (reader.joinable()) reader.join();
    }

    void trim() {
        while (bytes > budget && !lru.empty()) {
            bytes -= lru.back().second->bytes();
            index.erase(lru.back().first);
            lru.pop_back();
        }
    }
};

Cache& Cache::instance() {
    static Cache c;
    return c;
}

Cache::Impl& Cache::impl() {
    static Impl i;
    return i;
}

FramePtr Cache::cached(const std::string& pathU8, int n, int w, int h) {
    Impl& d = impl();
    std::lock_guard lock(d.mutex);
    auto it = d.index.find({pathU8, n, w, h});
    if (it == d.index.end()) return nullptr;
    d.lru.splice(d.lru.begin(), d.lru, it->second);
    return it->second->second;
}

FramePtr Cache::frame(const std::string& pathU8, int n, int w, int h, std::string& err) {
    if (FramePtr f = cached(pathU8, n, w, h)) return f;
    Impl& d = impl();
    std::shared_ptr<Source> src;
    // Preview-sized frames come from the clip's proxy once it is built (see VideoProxy.h).
    std::string proxyFile;
    Info proxyInfo;
    if (proxy::ready(pathU8, proxyFile, proxyInfo) && w <= proxyInfo.w && h <= proxyInfo.h) {
        std::lock_guard lock(d.mutex);
        auto& slot = d.sources["proxy:" + proxyFile];
        if (!slot) slot = openProcessSource(proxyFile, proxyInfo);
        src = slot;
    }
    if (!src) {
        std::lock_guard lock(d.mutex);
        auto it = d.sources.find(pathU8);
        if (it != d.sources.end()) src = it->second;
    }
    if (!src) {
        Info info;
        if (!probe(pathU8, info, err)) return nullptr;
        std::lock_guard lock(d.mutex);
        auto& slot = d.sources[pathU8];
        if (!slot) slot = openProcessSource(pathU8, info);
        src = slot;
    }
    // Decoding runs outside the cache lock (the source has its own), so other clips and cached
    // lookups don't wait for it.
    FramePtr f = src->frame(n, w, h, err);
    if (!f) return nullptr;
    std::lock_guard lock(d.mutex);
    const Impl::Key key{pathU8, n, w, h};
    if (d.index.count(key)) return f;
    d.lru.emplace_front(key, f);
    d.index[key] = d.lru.begin();
    d.bytes += f->bytes();
    d.trim();
    return f;
}

void Cache::prefetch(const std::string& pathU8, int n, int count, int w, int h) {
    Impl& d = impl();
    std::lock_guard lock(d.jobMutex);
    if (d.job.path == pathU8 && d.job.n == n && d.job.count == count && d.job.w == w && d.job.h == h) return;
    d.job = {pathU8, n, count, w, h};
    ++d.jobGen;
    if (!d.reader.joinable())
        d.reader = std::thread([this, &d] {
            uint64_t done = 0;
            for (;;) {
                Impl::Job j;
                uint64_t gen;
                {
                    std::unique_lock l(d.jobMutex);
                    d.jobCv.wait(l, [&] { return d.jobStop || d.jobGen != done; });
                    if (d.jobStop) return;
                    j = d.job;
                    gen = done = d.jobGen;
                }
                for (int i = 0; i < j.count; ++i) {
                    {
                        std::lock_guard l(d.jobMutex);
                        if (d.jobStop || d.jobGen != gen) break;  // replaced: start on the new one
                    }
                    if (cached(j.path, j.n + i, j.w, j.h)) continue;
                    std::string err;
                    if (!frame(j.path, j.n + i, j.w, j.h, err)) break;
                }
            }
        });
    d.jobCv.notify_one();
}

void Cache::setBudget(size_t bytes) {
    Impl& d = impl();
    std::lock_guard lock(d.mutex);
    d.budget = bytes;
    d.trim();
}

void Cache::clear() {
    Impl& d = impl();
    std::lock_guard lock(d.mutex);
    d.lru.clear();
    d.index.clear();
    d.bytes = 0;
    d.sources.clear();
}

}  // namespace video
