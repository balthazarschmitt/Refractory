#pragma once
// Video nodes the rest of the app needs to see (the evaluator sizes video projects by the Movie
// Clip, the UI reads its clip details).
#include "io/Video.h"
#include "nodes/NodeUtil.h"

// Blender's Movie Clip: the clip's picture at the current frame. The picture starts at scene
// frame Start Frame, Offset frames into the clip (trimming its head); before that and after the
// clip's end the output is transparent.
class MovieClipNode : public Node {
public:
    enum ColorSpace { CsAuto = 0, CsRec709, CsSRGB, CsHLG, CsPQ, CsLinear };
    static const NodeInfo& staticInfo();
    const NodeInfo& info() const override { return staticInfo(); }
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override;
    bool roiSourceSize(const EvalContext& ctx, int& w, int& h) const override;

    // The clip's details; false when there is no clip or FFmpeg can't read it.
    bool clipInfo(video::Info& info, std::string* err = nullptr) const;
    // The clip's frame (0-based) at a scene frame; -1 before Start Frame, and past the clip's
    // end at or above its frame count (both mean no picture).
    int clipFrame(int sceneFrame) const { return sceneFrame < paramI(2) ? -1 : sceneFrame - paramI(2) + paramI(3); }
    // The transfer curve and primaries the Color Space reads the clip with.
    void colorOf(const video::Info& info, vcolor::Transfer& t, vcolor::Primaries& p) const;
    // The working size for the clip: proxy-sized for previews, full size for exports.
    static void workingSize(const video::Info& info, const EvalContext& ctx, int& w, int& h);
};

// Blender's Composite for video: what the timeline plays and File > Export Video writes, with
// the export settings as its params (they travel with the project, like Blender's Output
// Properties). Quality is x264/x265's CRF (lower is better, 18 is visually lossless); Long
// Edge 0 keeps the clip's size.
class VideoOutputNode : public Node {
public:
    enum Preset { PresetWeb = 0, PresetWebHdr, PresetProRes, PresetProRes4444 };
    enum Range { RangeSDR = 0, RangeHLG, RangePQ };
    static const NodeInfo& staticInfo();
    const NodeInfo& info() const override { return staticInfo(); }
    void evaluate(EvalContext&, const std::vector<Value>&, std::vector<Value>&) override {}
    int roiPadding(const EvalContext&) const override { return 0; }
    bool paramHidden(int i) const override;
};
