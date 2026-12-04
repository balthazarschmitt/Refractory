#pragma once
#include <array>
#include <vector>

#include "nodes/NodeUtil.h"

// Photoshop's Liquify: brush strokes painted on the Result viewer push, twirl, pinch or bloat the
// picture. Strokes are saved with the node (not as params), like Brush Mask's; the warp is a
// displacement field built by applying every dab in order, so later strokes move earlier ones.
class LiquifyNode : public Node {
public:
    enum Tool { Push = 0, TwirlCW, TwirlCCW, Pinch, Bloat };
    enum { ToolParam, Size, Strength, Amount };
    struct Stroke {
        int tool = Push;
        float radius = 0.08f;   // fraction of the image's long edge
        float strength = 0.5f;
        std::vector<std::array<float, 2>> pts;  // image-relative
    };

    REFRACTORY_NODE({"distort.liquify", "Liquify", "Distort",
                  {{"Image", PinType::Image}, {"Mask", PinType::Channel, -1, true}},
                  {{"Image", PinType::Image}},
                  {ParamDesc::Enum("Tool", Push, {"Push", "Twirl Clockwise", "Twirl Counterclockwise", "Pinch", "Bloat"}),
                   ParamDesc::Float("Size", 0.08f, 0.005f, 0.5f), ParamDesc::Float("Strength", 0.5f, 0.01f, 1.0f),
                   ParamDesc::Float("Amount", 1.0f, 0.0f, 2.0f)}})
    void evaluate(EvalContext& ctx, const std::vector<Value>& in, std::vector<Value>& out) override;

    void saveExtra(nlohmann::json& j) const override;
    void loadExtra(const nlohmann::json& j) override;
    std::string signatureExtra() const override;

    std::vector<Stroke> strokes;

    // Painting (the viewer calls these). A new stroke takes the current Tool, Size and Strength.
    void beginStroke(float u, float v);
    // Adds a point once the brush has moved far enough, or always with `hold` (twirl, pinch and
    // bloat keep working while the brush stays still). Returns true if the warp changed.
    bool extendStroke(float u, float v, int imageW, int imageH, bool hold);
};
