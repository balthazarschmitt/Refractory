// Video decoding through the installed FFmpeg. The clips are generated here with known pictures
// (frame n is grey level 16 + 8n in limited range), so frame accuracy can be checked exactly.
// Every case skips when ffmpeg isn't on PATH.
#include <doctest/doctest.h>

#include <atomic>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

#include "core/VideoColor.h"
#include "graph/Evaluator.h"
#include "graph/Graph.h"
#include "io/Library.h"
#include "io/Paths.h"
#include "io/ProjectFile.h"
#include "io/Process.h"
#include "io/Video.h"
#include "io/VideoProxy.h"
#include "nodes/io/VideoNodes.h"

namespace {

std::filesystem::path testDir() {
    const auto dir = std::filesystem::temp_directory_path() / "refractory_tests_video";
    std::filesystem::create_directories(dir);
    return dir;
}

// A 64x36 clip at 25 fps where frame n is uniform grey Y = 16 + 8n (n < 26).
std::string greyRamp(const char* name, const std::vector<std::string>& codec, double seconds = 1.0) {
    const std::string path = pathToU8(testDir() / name);
    std::vector<std::string> args = {"ffmpeg", "-y", "-v", "error", "-f", "lavfi", "-i",
                                     "nullsrc=s=64x36:r=25:d=" + std::to_string(seconds) +
                                         ",format=yuv444p,geq=lum='16+8*N':cb=128:cr=128"};
    args.insert(args.end(), codec.begin(), codec.end());
    args.insert(args.end(), {"-color_range", "tv", "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", path});
    std::string out, err;
    REQUIRE_MESSAGE(proc::run(args, out, &err) == 0, err);
    return path;
}

const std::vector<std::string> kLossless = {"-c:v", "libx264", "-qp", "0", "-pix_fmt", "yuv444p", "-g", "10"};

// The code value a frame of greyRamp decodes to (limited range to 0..1).
float rampCode(int n) { return 8.0f * n / 219.0f; }

}  // namespace

TEST_CASE("video probe reads size, rate, length and colour tags") {
    if (!video::ffmpegAvailable()) return;
    const std::string path = greyRamp("probe.mp4", kLossless);
    video::Info info;
    std::string err;
    REQUIRE_MESSAGE(video::probe(path, info, err), err);
    CHECK(info.w == 64);
    CHECK(info.h == 36);
    CHECK(info.fpsNum == 25);
    CHECK(info.fpsDen == 1);
    CHECK(info.frames == 25);
    CHECK(info.transfer == vcolor::Rec709);
    CHECK(info.primaries == vcolor::P709);
    CHECK(info.matrix == "bt709");
    CHECK(!info.fullRange);
    CHECK(!info.alpha);
    CHECK(!info.hasAudio);
    CHECK(!video::probe(pathToU8(testDir() / "missing.mp4"), info, err));
}

TEST_CASE("video frames decode exactly, in any order") {
    if (!video::ffmpegAvailable()) return;
    const std::string path = greyRamp("frames.mp4", kLossless);
    video::Info info;
    std::string err;
    REQUIRE(video::probe(path, info, err));
    auto src = video::openProcessSource(path, info);
    // Forward reads, a short skip, backwards seeks, the same frame twice, and past the end.
    for (int n : {0, 1, 2, 7, 3, 3, 20, 24, 12, 0, 30}) {
        CAPTURE(n);
        video::FramePtr f = src->frame(n, 64, 36, err);
        REQUIRE_MESSAGE(f, err);
        REQUIRE(f->w == 64);
        REQUIRE(f->channels == 3);
        const int expect = std::min(n, info.frames - 1);
        for (size_t i : {size_t(0), f->px.size() / 2, f->px.size() - 1})
            CHECK(f->px[i] / 65535.0f == doctest::Approx(rampCode(expect)).epsilon(0.004));
    }
    // A smaller size runs its own stream.
    video::FramePtr small = src->frame(5, 32, 18, err);
    REQUIRE(small);
    CHECK(small->w == 32);
    CHECK(small->px[0] / 65535.0f == doctest::Approx(rampCode(5)).epsilon(0.004));
}

TEST_CASE("video frames are exact with long GOPs and inter frames") {
    if (!video::ffmpegAvailable()) return;
    // A keyframe every 50 frames (none inside the clip but the first), B-frames: seeks must
    // decode from the keyframe and drop the frames before the one asked for.
    const std::string path =
        greyRamp("gop.mp4", {"-c:v", "libx264", "-qp", "0", "-pix_fmt", "yuv444p", "-g", "50", "-bf", "2"}, 2.0);
    video::Info info;
    std::string err;
    REQUIRE(video::probe(path, info, err));
    CHECK(info.frames == 50);
    auto src = video::openProcessSource(path, info);
    for (int n : {17, 3, 25, 24}) {
        CAPTURE(n);
        video::FramePtr f = src->frame(n, 64, 36, err);
        REQUIRE(f);
        // Frames past 25 wrap the 8-bit ramp (16 + 8n > 255 clips at 255).
        const float expect = std::min(16.0f + 8.0f * n, 255.0f);
        CHECK(f->px[0] / 65535.0f == doctest::Approx((expect - 16.0f) / 219.0f).epsilon(0.004));
    }
}

TEST_CASE("the frame cache shares frames and stays in its budget") {
    if (!video::ffmpegAvailable()) return;
    const std::string path = greyRamp("cache.mp4", kLossless);
    auto& cache = video::Cache::instance();
    cache.clear();
    std::string err;
    CHECK(!cache.cached(path, 4, 64, 36));
    video::FramePtr a = cache.frame(path, 4, 64, 36, err);
    REQUIRE(a);
    CHECK(cache.cached(path, 4, 64, 36) == a);
    CHECK(cache.frame(path, 4, 64, 36, err) == a);
    // Room for two frames: the oldest goes first.
    cache.setBudget(a->bytes() * 2);
    cache.frame(path, 5, 64, 36, err);
    cache.frame(path, 6, 64, 36, err);
    CHECK(!cache.cached(path, 4, 64, 36));
    CHECK(cache.cached(path, 6, 64, 36));
    cache.setBudget(size_t(1) << 30);
    cache.clear();
}

TEST_CASE("a playback proxy keeps every frame where it was") {
    if (!video::ffmpegAvailable()) return;
    const std::string path = greyRamp("proxied.mp4", kLossless);
    const auto folder = testDir() / "proxies";
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    video::proxy::enable(true, folder);
    video::proxy::request(path);
    for (int i = 0; i < 1200 && video::proxy::status(path).state != video::proxy::Ready &&
                    video::proxy::status(path).state != video::proxy::Failed;
         ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const video::proxy::Status st = video::proxy::status(path);
    REQUIRE_MESSAGE(st.state == video::proxy::Ready, st.error);
    std::string file;
    video::Info info;
    REQUIRE(video::proxy::ready(path, file, info));
    CHECK(std::filesystem::is_regular_file(u8ToPath(file)));
    CHECK(info.w == 64);  // never enlarged
    CHECK(info.h == 36);
    CHECK_FALSE(info.fullRange);

    // Frames now come from the proxy: the same pictures, within 10-bit ProRes' rounding.
    auto& cache = video::Cache::instance();
    cache.clear();
    std::string err;
    for (const int n : {0, 7, 20, 3}) {
        video::FramePtr f = cache.frame(path, n, 64, 36, err);
        REQUIRE_MESSAGE(f, err);
        CHECK(std::fabs(f->px[size_t(18 * 64 + 32) * 3] / 65535.0f - rampCode(n)) < 0.004f);
    }
    video::proxy::enable(false);
    cache.clear();
    CHECK_FALSE(video::proxy::ready(path, file, info));
}

// Auto reads SDR clips with the sRGB curve (as Blender does).
float srgbLinear(float v) {
    float c[3] = {v, v, v};
    vcolor::decodePixel(vcolor::SRGB, vcolor::P709, c);
    return c[0];
}

TEST_CASE("movie clip places the clip on the timeline and decodes SDR") {
    if (!video::ffmpegAvailable()) return;
    const std::string path = greyRamp("node.mp4", kLossless);
    Graph g;
    g.colorManagement = ColorManagement::sceneLinear();
    g.video = VideoSettings{25, 1, 1, 100, 1};
    Node* clip = g.addNode("io.movie_input");
    REQUIRE(clip);
    CHECK(clip->timeDependent());
    clip->params[0] = path;
    clip->params[2] = 11;  // the clip starts at scene frame 11...
    clip->params[3] = 2;   // ...two frames in
    EvalContext ctx;
    initContextSize(g, ctx);
    CHECK(ctx.defaultW == 64);
    CHECK(ctx.defaultH == 36);
    Evaluator ev;
    auto at = [&](int frame) {
        ctx.frame = frame;
        return toImage(ev.evaluateOutput(g, clip->id, 0, ctx), 64, 36);
    };
    ImagePtr img = at(11);
    REQUIRE(img);
    REQUIRE(img->w == 64);
    CHECK(img->pixel(0)[0] == doctest::Approx(srgbLinear(rampCode(2))).epsilon(0.01));
    CHECK(img->pixel(0)[3] == 1.0f);
    img = at(15);
    CHECK(img->pixel(0)[1] == doctest::Approx(srgbLinear(rampCode(6))).epsilon(0.01));
    // Before the start and after the end: transparent, at the clip's size.
    img = at(10);
    CHECK(img->w == 64);
    CHECK(img->pixel(0)[3] == 0.0f);
    img = at(11 + 23);
    CHECK(img->pixel(0)[3] == 0.0f);
    // Rec.709 (BT.1886) by hand: gamma 2.4.
    clip->params[1] = int(MovieClipNode::CsRec709);
    img = at(12);
    CHECK(img->pixel(0)[0] == doctest::Approx(std::pow(rampCode(3), 2.4f)).epsilon(0.01));
    // Linear reads the code values as they are.
    clip->params[1] = int(MovieClipNode::CsLinear);
    img = at(12);
    CHECK(img->pixel(0)[0] == doctest::Approx(rampCode(3)).epsilon(0.004));
}

TEST_CASE("video transfer curves round-trip") {
    for (auto t : {vcolor::Rec709, vcolor::SRGB, vcolor::HLG, vcolor::PQ, vcolor::Linear})
        for (auto p : {vcolor::P709, vcolor::P2020})
            for (float v : {0.02f, 0.2f, 0.5f, 0.75f}) {
                CAPTURE(int(t));
                CAPTURE(int(p));
                CAPTURE(v);
                // A grey stays grey through the primaries; code values come back.
                float c[3] = {v, v, v};
                vcolor::decodePixel(t, p, c);
                vcolor::encodePixel(t, p, c);
                for (float k : c) CHECK(k == doctest::Approx(v).epsilon(0.002));
            }
    // HLG and PQ put reference white (75% HLG, 58% PQ) at 1.0.
    float hlg[3] = {0.75f, 0.75f, 0.75f};
    vcolor::decodePixel(vcolor::HLG, vcolor::P2020, hlg);
    CHECK(hlg[1] == doctest::Approx(1.0f).epsilon(0.03));
    float pq[3] = {0.5806f, 0.5806f, 0.5806f};
    vcolor::decodePixel(vcolor::PQ, vcolor::P2020, pq);
    CHECK(pq[1] == doctest::Approx(1.0f).epsilon(0.01));
}

#include "io/VideoExport.h"

namespace {

// Movie Clip -> Video Output in a scene-linear video project at the clip's rate.
struct ClipProject {
    Graph g;
    Node* clip = nullptr;
    Node* out = nullptr;
    explicit ClipProject(const std::string& path, int frames = 25) {
        g.colorManagement = ColorManagement::sceneLinear();
        g.video = VideoSettings{25, 1, 1, frames, 1};
        clip = g.addNode("io.movie_input");
        out = g.addNode("io.video_output");
        clip->params[0] = path;
        g.connect(clip->id, 0, out->id, 0);
    }
};

}  // namespace

TEST_CASE("video export round-trips an untouched clip") {
    if (!video::ffmpegAvailable()) return;
    const std::string src = greyRamp("rt_src.mp4", kLossless);
    ClipProject p(src);
    p.out->params[2] = 0;  // CRF 0: lossless H.264
    const std::string dst = pathToU8(testDir() / "rt_out.mp4");
    const auto s = video::ExportSettings::fromNode(*p.out, 1, 25);
    std::string err;
    EvalContext base;
    REQUIRE_MESSAGE(video::exportVideo(p.g, p.out->id, dst, s, base, err), err);
    video::Info info;
    REQUIRE(video::probe(dst, info, err));
    CHECK(info.frames == 25);
    CHECK(info.w == 64);
    CHECK(info.trcTag == "bt709");
    CHECK(info.primariesTag == "bt709");
    CHECK(info.matrix == "bt709");
    auto in = video::openProcessSource(src, info), out = video::openProcessSource(dst, info);
    for (int n : {0, 9, 24}) {
        CAPTURE(n);
        auto a = in->frame(n, 64, 36, err), b = out->frame(n, 64, 36, err);
        REQUIRE(a);
        REQUIRE(b);
        for (size_t i : {size_t(0), a->px.size() / 2})
            CHECK(std::abs(int(a->px[i]) - int(b->px[i])) <= 65535 / 200);
    }
}

TEST_CASE("video export reports progress in order, up to the last frame") {
    if (!video::ffmpegAvailable()) return;
    ClipProject p(greyRamp("prog_src.mp4", kLossless));
    const std::string dst = pathToU8(testDir() / "prog_out.mp4");
    const auto s = video::ExportSettings::fromNode(*p.out, 3, 12);
    std::vector<int> seen;
    int lastTotal = 0;
    std::string err;
    EvalContext base;
    REQUIRE_MESSAGE(video::exportVideo(p.g, p.out->id, dst, s, base, err, nullptr,
                                       [&](int done, int total) { seen.push_back(done), lastTotal = total; }), err);
    REQUIRE(seen.size() == 10);
    for (size_t i = 0; i < seen.size(); ++i) CHECK(seen[i] == int(i) + 1);
    CHECK(lastTotal == 10);
}

TEST_CASE("cancelling a video export removes the partial file") {
    if (!video::ffmpegAvailable()) return;
    ClipProject p(greyRamp("cancel_src.mp4", kLossless));
    const std::string dst = pathToU8(testDir() / "cancel_out.mp4");
    const auto s = video::ExportSettings::fromNode(*p.out, 1, 25);
    std::atomic<bool> cancel{false};
    std::string err;
    EvalContext base;
    int frames = 0;
    CHECK_FALSE(video::exportVideo(p.g, p.out->id, dst, s, base, err, &cancel, [&](int done, int) {
        frames = done;
        if (done == 5) cancel = true;
    }));
    CHECK(err == "cancelled");
    CHECK(frames < 25);
    CHECK_FALSE(std::filesystem::exists(u8ToPath(dst)));
}

TEST_CASE("the export job runs on its own thread, reports and can be cancelled") {
    if (!video::ffmpegAvailable()) return;
    ClipProject p(greyRamp("job_src.mp4", kLossless));
    const std::string dst = pathToU8(testDir() / "job_out.mp4");
    const auto s = video::ExportSettings::fromNode(*p.out, 1, 25);
    video::ExportJob job;
    job.start(p.g.toJson(), p.out->id, dst, s, false);
    job.wait();
    auto r = job.result();
    CHECK_MESSAGE(r.ok, r.error);
    CHECK(job.progress().done == 25);
    CHECK(std::filesystem::exists(u8ToPath(dst)));
    // Cancelled before it starts rendering: no file, no error text.
    const std::string dst2 = pathToU8(testDir() / "job_cancel.mp4");
    job.start(p.g.toJson(), p.out->id, dst2, s, false);
    job.cancel();
    job.wait();
    r = job.result();
    CHECK(r.finished);
    CHECK_FALSE(std::filesystem::exists(u8ToPath(dst2)));
    if (!r.ok) {
        CHECK(r.cancelled);
        CHECK(r.error.empty());
    }
}

TEST_CASE("video export writes tagged HLG that decodes back") {
    if (!video::ffmpegAvailable()) return;
    const std::string src = greyRamp("hlg_src.mp4", kLossless);
    ClipProject p(src);
    p.out->params[0] = int(VideoOutputNode::PresetWebHdr);
    p.out->params[1] = int(VideoOutputNode::RangeHLG);
    p.out->params[2] = 4;
    const auto s = video::ExportSettings::fromNode(*p.out, 1, 10);
    if (!video::encoderAvailable(s)) return;
    const std::string dst = pathToU8(testDir() / "hlg_out.mp4");
    std::string err;
    EvalContext base;
    REQUIRE_MESSAGE(video::exportVideo(p.g, p.out->id, dst, s, base, err), err);
    video::Info info;
    REQUIRE(video::probe(dst, info, err));
    CHECK(info.frames == 10);
    CHECK(info.trcTag == "arib-std-b67");
    CHECK(info.primariesTag == "bt2020");
    CHECK(info.matrix == "bt2020");
    // Frame 7 of the source and of the HLG export decode to the same scene light.
    ClipProject back(dst, 10);
    EvalContext ctx;
    initContextSize(back.g, ctx);
    ctx.frame = 8;
    Evaluator ev;
    ImagePtr img = toImage(ev.evaluateOutput(back.g, back.clip->id, 0, ctx), 64, 36);
    float want[3] = {rampCode(7), rampCode(7), rampCode(7)};
    vcolor::decodePixel(vcolor::SRGB, vcolor::P709, want);
    CHECK(img->pixel(0)[1] == doctest::Approx(want[1]).epsilon(0.03));
}

TEST_CASE("video export carries the clip's sound, placed like the picture") {
    if (!video::ffmpegAvailable()) return;
    const std::string src = pathToU8(testDir() / "sound.mp4");
    std::string out, err;
    REQUIRE(proc::run({"ffmpeg", "-y", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=64x36:r=25:d=2", "-f", "lavfi", "-i",
                       "sine=f=440:d=2", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-shortest", src},
                      out, &err) == 0);
    ClipProject p(src, 50);
    auto s = video::ExportSettings::fromNode(*p.out, 1, 50);
    auto a = video::planAudio(p.g, p.out->id, s, 25, 1);
    CHECK(a.path == src);
    CHECK(a.copy);  // starts at the clip's start: copied
    // Half a second in: cut exactly and re-encoded.
    s = video::ExportSettings::fromNode(*p.out, 13, 37);
    a = video::planAudio(p.g, p.out->id, s, 25, 1);
    CHECK(!a.copy);
    CHECK(a.start == doctest::Approx(0.48));
    CHECK(a.duration == doctest::Approx(1.0));
    // A clip starting at frame 26: half a second of silence first.
    p.clip->params[2] = 26;
    s = video::ExportSettings::fromNode(*p.out, 1, 50);
    a = video::planAudio(p.g, p.out->id, s, 25, 1);
    CHECK(a.delay == doctest::Approx(1.0));
    p.clip->params[2] = 1;
    s = video::ExportSettings::fromNode(*p.out, 13, 37);
    const std::string dst = pathToU8(testDir() / "sound_out.mp4");
    EvalContext base;
    REQUIRE_MESSAGE(video::exportVideo(p.g, p.out->id, dst, s, base, err), err);
    video::Info info;
    REQUIRE(video::probe(dst, info, err));
    CHECK(info.hasAudio);
    CHECK(info.frames == 25);
    // Sound off: none.
    p.out->params[4] = false;
    CHECK(video::planAudio(p.g, p.out->id, video::ExportSettings::fromNode(*p.out, 1, 50), 25, 1).path.empty());
}

TEST_CASE("Library lists clips with sidecars that are video projects") {
    if (!video::ffmpegAvailable()) return;
    namespace fs = std::filesystem;
    const fs::path dir = testDir() / "library";
    fs::remove_all(dir);
    fs::create_directories(dir);
    library::setUseRecycleBin(false);
    const std::string clip = pathToU8(dir / "a_clip.mp4");
    fs::copy_file(u8ToPath(greyRamp("library_src.mp4", kLossless, 2.0)), u8ToPath(clip));
    {
        // Other files stay out of the list.
        std::ofstream(dir / "b_note.txt") << "not a photo";
    }
    const std::vector<std::string> files = library::listFolder(pathToU8(dir));
    REQUIRE(files.size() == 1);
    CHECK(files[0] == clip);
    CHECK(library::listEntries(pathToU8(dir)).size() == 1);

    // Duration and a thumbnail from a decoded frame (10% in: frame 5 of 50, grey 16 + 8 * 5).
    CHECK(library::clipDuration(clip) == doctest::Approx(2.0).epsilon(0.05));
    std::string err;
    ImagePtr thumb = library::loadThumbnail(clip, library::kThumbEdge, err);
    REQUIRE_MESSAGE(thumb, err);
    CHECK(thumb->w == 64);
    CHECK(thumb->h == 36);

    // Rating a clip makes its sidecar: a video project at the clip's rate and length.
    CHECK(!library::hasSidecar(clip));
    library::Meta m;
    m.rating = 4;
    m.flag = library::Picked;
    REQUIRE_MESSAGE(library::writeMeta(clip, m, err), err);
    CHECK(pathToU8(u8ToPath(library::sidecarPath(clip)).filename()) == "a_clip.mp4.refract");
    library::Meta back;
    REQUIRE(library::readMeta(clip, back));
    CHECK(back.rating == 4);
    CHECK(back.flag == library::Picked);

    Graph g;
    nlohmann::json ui;
    REQUIRE_MESSAGE(loadProject(library::sidecarPath(clip), g, ui, err), err);
    REQUIRE(g.video.has_value());
    CHECK(g.video->fpsNum == 25);
    CHECK(g.video->frameEnd == 50);
    const Node* mc = g.find(g.firstOfType(MovieClipNode::staticInfo().type));
    REQUIRE(mc);
    CHECK(mc->paramS(0) == clip);
    CHECK(g.firstOfType(VideoOutputNode::staticInfo().type) != 0);
    CHECK(ui["library"]["rating"] == 4);

    // Rating again keeps the graph (an edit made in the sidecar isn't lost).
    m.rating = 2;
    REQUIRE(library::writeMeta(clip, m, err));
    Graph g2;
    REQUIRE(loadProject(library::sidecarPath(clip), g2, ui, err));
    CHECK(g2.video.has_value());
    CHECK(ui["library"]["rating"] == 2);
}

TEST_CASE("Library clips without FFmpeg still list and rate") {
    // Whether or not FFmpeg is installed, a clip file lists, and a sidecar made without its
    // details is a video project with the default scene.
    namespace fs = std::filesystem;
    const fs::path dir = testDir() / "library_plain";
    fs::remove_all(dir);
    fs::create_directories(dir);
    library::setUseRecycleBin(false);
    const std::string clip = pathToU8(dir / "x.mov");
    std::ofstream(u8ToPath(clip)) << "not a movie";  // unreadable: probing fails like a missing FFmpeg
    CHECK(library::listFolder(pathToU8(dir)).size() == 1);
    std::string err;
    CHECK(library::clipDuration(clip) == 0.0);
    CHECK(!library::loadThumbnail(clip, 64, err));
    library::Meta m;
    m.rating = 3;
    REQUIRE_MESSAGE(library::writeMeta(clip, m, err), err);
    Graph g;
    nlohmann::json ui;
    REQUIRE_MESSAGE(loadProject(library::sidecarPath(clip), g, ui, err), err);
    CHECK(g.video.has_value());
}

namespace {

// A 64x36 clip whose grey ramps along x (16 + 3x), tagged as a phone would: stored landscape, to be
// shown turned by `rotation` degrees (ffmpeg's -display_rotation, counter-clockwise).
std::string rotatedClip(const char* name, int rotation) {
    const std::string base = pathToU8(testDir() / "ramp_x.mp4"), path = pathToU8(testDir() / name);
    std::string out, err;
    REQUIRE_MESSAGE(proc::run({"ffmpeg", "-y", "-v", "error", "-f", "lavfi", "-i",
                               "nullsrc=s=64x36:r=25:d=1,format=yuv444p,geq=lum='16+3*X':cb=128:cr=128", "-c:v", "libx264",
                               "-qp", "0", "-pix_fmt", "yuv444p", "-color_range", "tv", "-colorspace", "bt709",
                               "-color_primaries", "bt709", "-color_trc", "bt709", base},
                              out, &err) == 0,
                     err);
    // -display_rotation is an input option: it tags the copied stream.
    REQUIRE_MESSAGE(proc::run({"ffmpeg", "-y", "-v", "error", "-display_rotation", std::to_string(rotation), "-i", base, "-c",
                               "copy", path},
                              out, &err) == 0,
                     err);
    return path;
}

}  // namespace

TEST_CASE("a clip with a rotation tag is read upright, at the turned size") {
    if (!video::ffmpegAvailable()) return;
    const std::string path = rotatedClip("phone.mp4", 90);
    video::Info info;
    std::string err;
    REQUIRE_MESSAGE(video::probe(path, info, err), err);
    CHECK(info.w == 36);  // probe agrees with the decoded frames
    CHECK(info.h == 64);
    auto src = video::openProcessSource(path, info);
    video::FramePtr f = src->frame(0, 36, 64, err);
    REQUIRE_MESSAGE(f, err);
    REQUIRE(f->w == 36);
    REQUIRE(f->h == 64);
    // 90 counter-clockwise: the stored left edge (dark) ends up at the bottom, the right edge on top.
    auto at = [&](int x, int y) { return f->px[(size_t(y) * 36 + x) * 3] / 65535.0f; };
    CHECK(at(10, 0) > at(10, 63) + 0.5f);
    CHECK(at(0, 20) == doctest::Approx(at(35, 20)).epsilon(0.02));

    // A proxy is made from the upright picture and keeps the size and direction.
    const auto folder = testDir() / "rot_proxies";
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    video::proxy::enable(true, folder);
    video::proxy::request(path);
    for (int i = 0; i < 1200 && video::proxy::status(path).state != video::proxy::Ready &&
                    video::proxy::status(path).state != video::proxy::Failed;
         ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    REQUIRE_MESSAGE(video::proxy::status(path).state == video::proxy::Ready, video::proxy::status(path).error);
    std::string file;
    video::Info pinfo;
    REQUIRE(video::proxy::ready(path, file, pinfo));
    CHECK(pinfo.w == 36);
    CHECK(pinfo.h == 64);
    auto& cache = video::Cache::instance();
    cache.clear();
    video::FramePtr pf = cache.frame(path, 0, 36, 64, err);
    REQUIRE_MESSAGE(pf, err);
    CHECK(pf->px[(size_t(0) * 36 + 10) * 3] > pf->px[(size_t(63) * 36 + 10) * 3] + 30000);
    video::proxy::enable(false);
    cache.clear();

    // The clip as a node: the project is portrait.
    ClipProject p(path);
    EvalContext ctx;
    initContextSize(p.g, ctx);
    CHECK(ctx.defaultW == 36);
    CHECK(ctx.defaultH == 64);
}

TEST_CASE("Rotate 90 between a clip and Video Output turns the exported video") {
    if (!video::ffmpegAvailable()) return;
    const std::string src = greyRamp("rot90_src.mp4", kLossless);  // 64x36
    for (const int angle : {0, 2}) {
        CAPTURE(angle);
        ClipProject p(src);
        Node* rot = p.g.addNode("xform.rotate90");
        REQUIRE(rot);
        rot->params[0] = angle;
        p.g.connect(p.clip->id, 0, rot->id, 0);
        p.g.connect(rot->id, 0, p.out->id, 0);
        p.out->params[2] = 0;
        const std::string dst = pathToU8(testDir() / "rot90_out.mp4");
        const auto s = video::ExportSettings::fromNode(*p.out, 1, 25);
        std::string err;
        EvalContext base;
        REQUIRE_MESSAGE(video::exportVideo(p.g, p.out->id, dst, s, base, err), err);
        video::Info info;
        REQUIRE(video::probe(dst, info, err));
        CHECK(info.w == 36);
        CHECK(info.h == 64);
        CHECK(info.frames == 25);
        // The ffprobe size, as the user would see it.
        std::string text;
        REQUIRE(proc::run({"ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries", "stream=width,height", "-of",
                           "csv=p=0", dst}, text) == 0);
        CHECK(text.substr(0, 5) == "36,64");
    }
}
