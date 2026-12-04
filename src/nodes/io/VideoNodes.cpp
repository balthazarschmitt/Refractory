// Video-only nodes: the clip (Movie Clip) and time (Scene Time, Time Curve). They read the
// frame being evaluated (EvalContext::frame), so they are timeDependent: the evaluator keys them
// on the frame, and everything that doesn't depend on them stays cached from frame to frame.
#include "nodes/io/VideoNodes.h"

#include <algorithm>
#include <stdexcept>

#include "core/Curve.h"
#include "core/Parallel.h"
#include "core/VideoColor.h"
#include "graph/NodeRegistry.h"
#include "io/ImageCache.h"

namespace {

NodeInfo videoNode(NodeInfo i) {
    i.videoOnly = true;
    i.timeDependent = true;
    return i;
}

// Blender's Scene Time: the current time in seconds and frames.
class SceneTimeNode : public Node {
public:
    REFRACTORY_NODE(videoNode({"io.scene_time", "Scene Time", "Input / Output",
                               {},
                               {{"Seconds", PinType::Number}, {"Frame", PinType::Number}},
                               {}}))
    void evaluate(EvalContext& ctx, const std::vector<Value>&, std::vector<Value>& out) override {
        out[0] = Value(float((ctx.frame - 1) / (ctx.fps > 0 ? ctx.fps : 30.0)));
        out[1] = Value(float(ctx.frame));
    }
};

// Blender's Time Curve: Fac from 0 at Start Frame to 1 at End Frame, shaped by a curve (held
// before and after).
class TimeCurveNode : public Node {
public:
    REFRACTORY_NODE(videoNode({"util.time_curve", "Time Curve", "Utility",
                               {},
                               {{"Fac", PinType::Number}},
                               {ParamDesc::Int("Start Frame", 1, -100000, 100000), ParamDesc::Int("End Frame", 250, -100000, 100000),
                                ParamDesc::CurveKeys("Curve", {"c:Curve"}, nlohmann::json{{"c", {{0.0, 0.0}, {1.0, 1.0}}}})}}))
    void evaluate(EvalContext& ctx, const std::vector<Value>&, std::vector<Value>& out) override {
        const int a = paramI(0), b = paramI(1);
        float t = b == a ? (ctx.frame >= b ? 1.0f : 0.0f) : float(ctx.frame - a) / float(b - a);
        t = std::clamp(t, 0.0f, 1.0f);
        const nlohmann::json& cj = params[2];
        out[0] = Value(evalCurve(curveFromJson(cj.is_object() && cj.contains("c") ? cj["c"] : nlohmann::json()), t));
    }
};

}  // namespace

// ---- Video Output

const NodeInfo& VideoOutputNode::staticInfo() {
    static const NodeInfo inf = [] {
        NodeInfo i{"io.video_output", "Video Output", "Input / Output",
                   {{"Image", PinType::Image}},
                   {},
                   {ParamDesc::Enum("Preset", PresetWeb,
                                    {"Web / Phone (H.264)", "Web HDR (HEVC)", "Editing (ProRes 422 HQ)", "Editing with Alpha (ProRes 4444)"}),
                    ParamDesc::Enum("Dynamic Range", RangeSDR, {"SDR (Rec.709)", "HDR (Rec.2100 HLG)", "HDR (Rec.2100 PQ)"}),
                    ParamDesc::Int("Quality", 18, 0, 51), ParamDesc::Int("Long Edge", 0, 0, 16384),
                    ParamDesc::Bool("Audio", true)}};
        i.videoOnly = true;  // shows what the timeline plays; the frame comes through its input
        return i;
    }();
    return inf;
}

bool VideoOutputNode::paramHidden(int i) const {
    const int preset = paramI(0);
    if (i == 1) return preset == PresetWeb;  // H.264 is SDR only
    if (i == 2) return preset >= PresetProRes;  // ProRes has fixed quality
    return false;
}

// ---- Movie Clip

const NodeInfo& MovieClipNode::staticInfo() {
    static const NodeInfo inf = videoNode(
        {"io.movie_input", "Movie Clip", "Input / Output",
         {},
         {{"Image", PinType::Image}, {"Alpha", PinType::Channel}},
         {ParamDesc::Path("File"),
          ParamDesc::Enum("Color Space", CsAuto, {"Auto", "Rec.709 (BT.1886)", "sRGB", "Rec.2100 HLG", "Rec.2100 PQ", "Linear Rec.709"}),
          ParamDesc::Int("Start Frame", 1, -100000, 100000), ParamDesc::Int("Offset", 0, 0, 1000000)}});
    return inf;
}

bool MovieClipNode::clipInfo(video::Info& info, std::string* err) const {
    const std::string& path = paramS(0);
    if (path.empty()) return false;
    std::string e;
    const bool ok = video::probe(path, info, e);
    if (!ok && err) *err = e;
    return ok;
}

void MovieClipNode::colorOf(const video::Info& info, vcolor::Transfer& t, vcolor::Primaries& p) const {
    switch (paramI(1)) {
    case CsRec709: t = vcolor::Rec709, p = vcolor::P709; break;
    case CsSRGB: t = vcolor::SRGB, p = vcolor::P709; break;
    case CsHLG: t = vcolor::HLG, p = vcolor::P2020; break;
    case CsPQ: t = vcolor::PQ, p = vcolor::P2020; break;
    case CsLinear: t = vcolor::Linear, p = vcolor::P709; break;
    default:  // Auto: as the file is tagged
        t = info.transfer, p = info.primaries;
        // SDR video is read with the sRGB curve, as Blender reads movie files. Players put the
        // code values straight on the screen, and the Standard view's sRGB encoding gives them
        // back, so the viewer shows a clip as a player does and an untouched clip exports as it
        // came in. (BT.1886's 2.4 gamma would darken the viewer's shadows against the player.)
        if (t == vcolor::Rec709) t = vcolor::SRGB;
        break;
    }
}

void MovieClipNode::workingSize(const video::Info& info, const EvalContext& ctx, int& w, int& h) {
    if (ctx.roi || !ctx.proxy)
        ImageCache::levelSize(info.w, info.h, ctx.roi ? ctx.scale : 1.0f, w, h);
    else
        video::fitEdge(info.w, info.h, ctx.proxyEdge, w, h);
}

bool MovieClipNode::roiSourceSize(const EvalContext& ctx, int& w, int& h) const {
    video::Info info;
    if (!clipInfo(info)) return false;
    ImageCache::levelSize(info.w, info.h, ctx.scale, w, h);
    return true;
}

void MovieClipNode::evaluate(EvalContext& ctx, const std::vector<Value>&, std::vector<Value>& out) {
    if (paramS(0).empty()) return;  // empty output: nothing loaded yet
    video::Info info;
    std::string err;
    if (!clipInfo(info, &err)) throw std::runtime_error("Movie Clip: " + err + " (" + paramS(0) + ")");
    int w = 0, h = 0;
    workingSize(info, ctx, w, h);
    const int n = clipFrame(ctx.frame);
    auto img = std::make_shared<Image>(w, h);  // transparent outside the clip
    if (n >= 0 && n < info.frames) {
        video::FramePtr f = video::Cache::instance().frame(paramS(0), n, w, h, err);
        if (ctx.readAhead > 0 && n + 1 < info.frames)
            video::Cache::instance().prefetch(paramS(0), n + 1, std::min(ctx.readAhead, info.frames - n - 1), w, h);
        if (!f) throw std::runtime_error("Movie Clip: " + err + " (" + paramS(0) + ")");
        vcolor::Transfer t;
        vcolor::Primaries p;
        colorOf(info, t, p);
        // Legacy (sRGB-encoded) projects take the code values as they are, as Image Input does.
        const bool decode = ctx.linear();
        const int ch = f->channels;
        parallelFor(h, [&](int y) {
            const uint16_t* src = f->px.data() + size_t(y) * w * ch;
            float* dst = img->pixel(size_t(y) * w);
            for (int x = 0; x < w; ++x, src += ch, dst += 4) {
                float c[3] = {src[0] / 65535.0f, src[1] / 65535.0f, src[2] / 65535.0f};
                if (decode) vcolor::decodePixel(t, p, c);
                dst[0] = c[0], dst[1] = c[1], dst[2] = c[2];
                dst[3] = ch == 4 ? src[3] / 65535.0f : 1.0f;
            }
        });
    }
    ImagePtr result = img;
    if (ctx.roi) {
        const PixelRect& r = ctx.roi->rect;
        if (img->w != ctx.roi->canvasW || img->h != ctx.roi->canvasH)
            throw std::runtime_error("Movie Clip: region does not match the clip");
        result = cropImage(*img, r.x, r.y, r.w, r.h);
    }
    auto alpha = std::make_shared<Channel>(Channel::makeSized(result->w, result->h));
    for (size_t i = 0; i < result->pixelCount(); ++i) alpha->data[i] = result->pixel(i)[3];
    out[0] = Value(result);
    out[1] = Value(ChannelPtr(alpha));
}

void registerVideoNodes(NodeRegistry& r) {
    r.add<MovieClipNode>();
    r.add<VideoOutputNode>();
    r.add<SceneTimeNode>();
    r.add<TimeCurveNode>();
}
