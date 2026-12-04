#include "io/VideoProxy.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "io/Paths.h"
#include "io/Process.h"

namespace fs = std::filesystem;

namespace video::proxy {

namespace {

struct Entry {
    Status status;
    std::string file;  // the finished proxy
    Info info;         // how to decode it
};

struct State_ {
    std::mutex m;
    std::condition_variable cv;
    bool on = false;
    fs::path folder;
    unsigned long long budget = 20ull << 30;
    std::map<std::string, Entry> clips;
    std::deque<std::string> queue;
    std::thread worker;
    bool stop = false;
    proc::Process* running = nullptr;  // the build in progress (killed by shutdown)

    // At exit (without a shutdown() call, as in the tests) the worker must not outlive this.
    ~State_() {
        {
            std::lock_guard lock(m);
            stop = true;
            queue.clear();
            if (running) running->kill();
        }
        cv.notify_all();
        if (worker.joinable()) worker.join();
    }
};

State_& st() {
    static State_ s;
    return s;
}

// The proxy's name: the clip's path, size and modification time hashed (FNV-1a), so a clip that
// is replaced or edited gets a new proxy and an old one is never shown for it.
std::string proxyName(const std::string& pathU8) {
    std::error_code ec;
    const fs::path p = u8ToPath(pathU8);
    const auto size = fs::file_size(p, ec);
    const auto mtime = fs::last_write_time(p, ec).time_since_epoch().count();
    std::string key = pathU8 + "|" + std::to_string(ec ? 0 : size) + "|" + std::to_string(mtime);
    uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : key) h = (h ^ c) * 1099511628211ull;
    char s[24];
    std::snprintf(s, sizeof s, "%016llx", static_cast<unsigned long long>(h));
    return s;
}

// How a proxy decodes: the original's rate, length and colour at the proxy's size, in video range.
Info proxyInfo(const Info& orig) {
    Info p = orig;
    fitEdge(orig.w, orig.h, kEdge, p.w, p.h);
    p.fullRange = false;
    p.pixFmt = orig.alpha ? "yuva444p10le" : "yuv422p10le";
    p.codec = "prores";
    p.hasAudio = false;
    return p;
}

// Removes the oldest proxies until the folder fits the budget (keeping `keep`).
void trim(const fs::path& folder, unsigned long long budget, const fs::path& keep) {
    std::error_code ec;
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    unsigned long long total = 0;
    for (const auto& e : fs::directory_iterator(folder, ec)) {
        if (!e.is_regular_file(ec)) continue;
        total += e.file_size(ec);
        files.emplace_back(e.last_write_time(ec), e.path());
    }
    std::sort(files.begin(), files.end());
    for (const auto& [t, f] : files) {
        if (total <= budget) break;
        if (f == keep) continue;
        const auto sz = fs::file_size(f, ec);
        if (fs::remove(f, ec)) total -= sz;
    }
}

bool build(const std::string& pathU8, const Info& info, const fs::path& out, bool hwaccel, std::string& err) {
    State_& s = st();
    const Info p = proxyInfo(info);
    const fs::path part = fs::path(out).replace_extension(".part.mov");
    const std::string vf = "fps=" + std::to_string(info.fpsNum) + "/" + std::to_string(info.fpsDen) + ":round=near," +
                           "scale=" + std::to_string(p.w) + ":" + std::to_string(p.h) +
                           ":flags=bicubic+accurate_rnd+full_chroma_int:in_color_matrix=" + info.matrix +
                           ":out_color_matrix=" + info.matrix + ":in_range=" + (info.fullRange ? "pc" : "tv") +
                           ":out_range=tv";
    std::vector<std::string> args = {"ffmpeg", "-nostdin", "-hide_banner", "-v", "error", "-y"};
    if (hwaccel) args.insert(args.end(), {"-hwaccel", "auto"});
    args.insert(args.end(), {"-i", pathU8, "-map", "0:v:0", "-an", "-sn", "-dn", "-vf", vf, "-c:v", "prores_ks", "-profile:v",
                             info.alpha ? "4" : "0", "-pix_fmt", p.pixFmt, "-vendor", "apl0", "-color_range", "tv",
                             "-progress", "pipe:1", "-nostats", pathToU8(part)});
    proc::Process pr;
    if (!pr.start(args)) {
        err = pr.error();
        return false;
    }
    {
        std::lock_guard lock(s.m);
        if (s.stop) return false;
        s.running = &pr;
    }
    // -progress writes key=value lines; out_time_us is how far it has got.
    std::string line;
    char buf[512];
    for (size_t n; (n = pr.read(buf, sizeof buf)) > 0;) {
        for (size_t i = 0; i < n; ++i) {
            if (buf[i] != '\n') {
                line += buf[i];
                continue;
            }
            if (line.rfind("out_time_us=", 0) == 0 && info.duration > 0) {
                const double t = std::atof(line.c_str() + 12) / 1e6;
                std::lock_guard lock(s.m);
                s.clips[pathU8].status.progress = float(std::clamp(t / info.duration, 0.0, 1.0));
            }
            line.clear();
        }
    }
    const int code = pr.wait();
    {
        std::lock_guard lock(s.m);
        s.running = nullptr;
    }
    std::error_code ec;
    if (code != 0) {
        err = pr.error();
        if (err.empty()) err = "ffmpeg stopped (" + std::to_string(code) + ")";
        fs::remove(part, ec);
        return false;
    }
    fs::rename(part, out, ec);
    if (ec) {
        err = ec.message();
        fs::remove(part, ec);
        return false;
    }
    return true;
}

void workerLoop() {
    State_& s = st();
    for (;;) {
        std::string path;
        fs::path folder;
        unsigned long long budget = 0;
        {
            std::unique_lock lock(s.m);
            s.cv.wait(lock, [&] { return s.stop || !s.queue.empty(); });
            if (s.stop) return;
            path = s.queue.front();
            s.queue.pop_front();
            s.clips[path].status.state = Building;
            folder = s.folder;
            budget = s.budget;
        }
        Info info;
        std::string err;
        bool ok = probe(path, info, err);
        const fs::path out = folder / (proxyName(path) + ".mov");
        if (ok) {
            std::error_code ec;
            fs::create_directories(folder, ec);
            trim(folder, budget, out);
            ok = build(path, info, out, true, err);
            // A hardware decoder that fails is retried in software once.
            bool stopped;
            {
                std::lock_guard lock(s.m);
                stopped = s.stop;
            }
            if (!ok && !stopped) ok = build(path, info, out, false, err);
        }
        std::lock_guard lock(s.m);
        if (s.stop) return;
        Entry& e = s.clips[path];
        if (ok) {
            e.status = {Ready, 1.0f, {}};
            e.file = pathToU8(out);
            e.info = proxyInfo(info);
        } else {
            e.status = {Failed, 0.0f, err};
        }
    }
}

}  // namespace

void enable(bool on, const fs::path& folder) {
    State_& s = st();
    std::lock_guard lock(s.m);
    s.on = on;
    if (!folder.empty()) s.folder = folder;
    else if (s.folder.empty()) s.folder = appDataDir() / "proxies";
}

bool enabled() {
    State_& s = st();
    std::lock_guard lock(s.m);
    return s.on;
}

void setBudget(unsigned long long bytes) {
    State_& s = st();
    std::lock_guard lock(s.m);
    s.budget = bytes;
}

void request(const std::string& pathU8) {
    State_& s = st();
    {
        std::lock_guard lock(s.m);
        if (!s.on || pathU8.empty() || s.stop || s.clips.count(pathU8)) return;
    }
    // Outside the lock: hashing reads the file's size and time, probing may run ffprobe.
    Info info;
    std::string err;
    Entry e;
    if (!probe(pathU8, info, err)) {
        e.status = {Failed, 0.0f, err};
    } else {
        // Small intra-frame clips seek at once already: they play from the original.
        const bool intra = info.codec == "prores" || info.codec == "mjpeg" || info.codec == "dnxhd";
        if (intra && std::max(info.w, info.h) <= kEdge) {
            e.status = {None, 0.0f, {}};
        } else {
            std::lock_guard lock(s.m);
            const fs::path out = s.folder / (proxyName(pathU8) + ".mov");
            std::error_code ec;
            if (fs::is_regular_file(out, ec)) {
                // Seen again: touch it, so the budget removes proxies of clips not opened lately.
                fs::last_write_time(out, fs::file_time_type::clock::now(), ec);
                e.status = {Ready, 1.0f, {}};
                e.file = pathToU8(out);
                e.info = proxyInfo(info);
            } else {
                e.status = {Queued, 0.0f, {}};
            }
        }
    }
    std::lock_guard lock(s.m);
    if (s.clips.count(pathU8)) return;
    const bool queue = e.status.state == Queued;
    s.clips[pathU8] = std::move(e);
    if (!queue) return;
    s.queue.push_back(pathU8);
    if (!s.worker.joinable()) s.worker = std::thread(workerLoop);
    s.cv.notify_one();
}

Status status(const std::string& pathU8) {
    State_& s = st();
    std::lock_guard lock(s.m);
    const auto it = s.clips.find(pathU8);
    return it == s.clips.end() ? Status() : it->second.status;
}

bool ready(const std::string& pathU8, std::string& proxyFile, Info& info) {
    State_& s = st();
    std::lock_guard lock(s.m);
    if (!s.on) return false;
    const auto it = s.clips.find(pathU8);
    if (it == s.clips.end() || it->second.status.state != Ready) return false;
    proxyFile = it->second.file;
    info = it->second.info;
    return true;
}

void shutdown() {
    State_& s = st();
    {
        std::lock_guard lock(s.m);
        s.stop = true;
        s.queue.clear();
        if (s.running) s.running->kill();
    }
    s.cv.notify_all();
    if (s.worker.joinable()) s.worker.join();
}

}  // namespace video::proxy
