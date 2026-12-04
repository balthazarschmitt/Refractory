// Keyframes (core/Animation, graph/Animate) and time in the model (VideoSettings, EvalContext).
#include <doctest/doctest.h>

#include <cmath>

#include "core/Animation.h"
#include "graph/Animate.h"
#include "graph/Evaluator.h"
#include "graph/NodeMenu.h"
#include "graph/NodeRegistry.h"
#include "nodes/group/GroupNodes.h"

using anim::FCurve;

namespace {

float at(const FCurve& c, float f) { return c.evaluate(f)[0]; }

int paramIndex(const Node& n, const std::string& name) {
    const auto& ps = n.info().params;
    for (size_t i = 0; i < ps.size(); ++i)
        if (ps[i].name == name) return int(i);
    return -1;
}

}  // namespace

TEST_CASE("f-curves hold before the first key and after the last") {
    FCurve c;
    c.insert(10, {2.0f}, anim::Linear);
    c.insert(20, {4.0f}, anim::Linear);
    CHECK(at(c, 1) == 2.0f);
    CHECK(at(c, 10) == 2.0f);
    CHECK(at(c, 15) == doctest::Approx(3.0f));
    CHECK(at(c, 20) == 4.0f);
    CHECK(at(c, 500) == 4.0f);
    CHECK(at(c, NAN) == 2.0f);
}

TEST_CASE("constant keys step, and bools and enums always step") {
    FCurve c;
    c.insert(1, {0.0f}, anim::Constant);
    c.insert(11, {1.0f});
    CHECK(at(c, 10.9f) == 0.0f);
    CHECK(at(c, 11) == 1.0f);
    FCurve b;
    b.insert(1, {0.0f}, anim::Linear);
    b.insert(11, {1.0f}, anim::Linear);
    CHECK(b.evaluate(6, true)[0] == 0.0f);
    CHECK(at(b, 6) == doctest::Approx(0.5f));
}

TEST_CASE("bezier keys ease in and out and never pass a peak") {
    FCurve c;
    c.insert(1, {0.0f});
    c.insert(11, {1.0f});
    c.insert(21, {0.0f});
    // Ease: slow near the keys, symmetric in the middle.
    CHECK(at(c, 6) == doctest::Approx(0.5f));
    CHECK(at(c, 2) < 0.1f);
    // The middle key is a peak, so its handle is flat: nothing goes above it.
    for (float f = 1; f <= 21; f += 0.25f) CHECK(at(c, f) <= 1.0f + 1e-6f);
    // A key between rising neighbours keeps the curve rising through it.
    FCurve r;
    r.insert(1, {0.0f});
    r.insert(11, {1.0f});
    r.insert(21, {3.0f});
    float prev = -1;
    for (float f = 1; f <= 21; f += 0.5f) {
        CHECK(at(r, f) >= prev);
        prev = at(r, f);
    }
    CHECK(at(r, 11) == doctest::Approx(1.0f));
}

TEST_CASE("inserting on a keyed frame replaces its value and keeps its interpolation") {
    FCurve c;
    c.insert(5, {1.0f}, anim::Linear);
    c.insert(5.2f, {3.0f}, anim::Bezier);
    REQUIRE(c.size() == 1);
    CHECK(c.keys()[0].value[0] == 3.0f);
    CHECK(c.keys()[0].interp == anim::Linear);
    c.insert(2, {0.0f});
    CHECK(c.keys()[0].frame == 2);  // sorted
    c.move(0, 5);                   // onto the other key: replaces it
    REQUIRE(c.size() == 1);
    CHECK(c.keys()[0].value[0] == 0.0f);
    CHECK(c.remove(5));
    CHECK(c.empty());
}

TEST_CASE("f-curves round trip through JSON and skip damaged keys") {
    FCurve c;
    c.insert(1, {0.1f, 0.2f, 0.3f}, anim::Linear);
    c.insert(30, {1, 2, 3}, anim::Constant);
    CHECK(FCurve::fromJson(c.toJson(), 3) == c);
    const auto bad = nlohmann::json::parse(R"([[1, 2], "x", [null, 1], [3, "a"], [4, [1, null, 2]], [1e30, 1],
                                              [5, true, "Linear"], [6, [1, 2, 3, 4, 5]], 7])");
    FCurve f = FCurve::fromJson(bad, 1);
    REQUIRE(f.size() == 4);
    CHECK(f.keys()[0].value == std::vector<float>{2});
    CHECK(f.keys()[1].value == std::vector<float>{1});  // the first of [1, null, 2]
    CHECK(f.keys()[2].interp == anim::Linear);
    CHECK(FCurve::fromJson(nlohmann::json("nope"), 1).empty());
}

TEST_CASE("resolving sets animated params, clamped, inside groups too") {
    Graph g;
    Node* sat = g.addNode("color.saturation");
    const int amt = 0;
    sat->animation[amt].insert(1, {0.0f}, anim::Linear);
    sat->animation[amt].insert(11, {1e6f}, anim::Linear);
    CHECK(anim::resolve(g, 1));
    CHECK(sat->paramF(amt) == 0.0f);
    anim::resolve(g, 11);
    CHECK(sat->paramF(amt) == sat->info().params[amt].hardMax);
    CHECK_FALSE(anim::resolve(g, 11));  // nothing changed

    Node* grp = g.addNode("group.group");
    REQUIRE(grp);
    auto& inner = static_cast<GroupNode*>(grp)->inner();
    Node* inv = inner.addNode("color.invert");
    const int fac = paramIndex(*inv, "Factor");
    REQUIRE(fac >= 0);
    inv->animation[fac].insert(1, {0.0f}, anim::Linear);
    inv->animation[fac].insert(3, {1.0f}, anim::Linear);
    CHECK(anim::hasAnimation(g));
    anim::resolve(g, 2);
    CHECK(inv->paramF(fac) == doctest::Approx(0.5f));
}

TEST_CASE("an edited animated param shows as changed from its curve") {
    Graph g;
    Node* inv = g.addNode("color.invert");
    const int fac = paramIndex(*inv, "Factor");
    inv->animation[fac].insert(1, {0.25f});
    anim::resolve(g, 1);
    CHECK_FALSE(anim::changedFromCurve(*inv, fac, 1));
    inv->params[size_t(fac)] = 0.75f;
    CHECK(anim::changedFromCurve(*inv, fac, 1));
}

TEST_CASE("auto keying keys only the params an edit changed, inside groups too") {
    Graph g;
    Node* inv = g.addNode("color.invert");
    const int fac = paramIndex(*inv, "Factor");
    Node* grp = g.addNode("group.group");
    auto& inner = static_cast<GroupNode*>(grp)->inner();
    Node* sat = inner.addNode("color.saturation");
    const nlohmann::json before = g.toJson();
    CHECK(anim::autoKey(g, before, 5) == 0);  // nothing changed

    inv->params[size_t(fac)] = 0.5f;
    sat->params[0] = 0.3f;
    Node* added = g.addNode("color.invert");  // new since: not keyed
    added->params[size_t(fac)] = 0.2f;
    CHECK(anim::autoKey(g, before, 5) == 2);
    REQUIRE(inv->animation.count(fac));
    CHECK(inv->animation[fac].size() == 1);
    CHECK(inv->animation[fac].keys()[0].frame == 5.0f);
    CHECK(inv->animation[fac].keys()[0].value[0] == doctest::Approx(0.5f));
    CHECK(sat->animation.count(0));
    CHECK(added->animation.empty());
    CHECK(inv->animation.size() == 1);  // the unchanged params got no keys

    // Keying the same values again changes nothing.
    CHECK(anim::autoKey(g, before, 5) == 0);
    // Garbage for `before` keys nothing and doesn't throw.
    CHECK(anim::autoKey(g, nlohmann::json(), 5) == 0);
    CHECK(anim::autoKey(g, nlohmann::json{{"nodes", 3}}, 5) == 0);
    CHECK(anim::autoKey(g, nlohmann::json{{"nodes", {1, "x", {{"id", "a"}}}}}, 5) == 0);
}

TEST_CASE("animation and the video block survive saving, cloning and loading") {
    Graph g;
    g.video = VideoSettings{30000, 1001, 1, 120, 7};
    Node* inv = g.addNode("color.invert");
    const int fac = paramIndex(*inv, "Factor");
    inv->animation[fac].insert(1, {0.0f}, anim::Linear);
    inv->animation[fac].insert(9, {1.0f});
    const auto j = g.toJson();
    Graph h;
    h.fromJson(j);
    REQUIRE(h.video);
    CHECK(*h.video == *g.video);
    const Node* back = h.find(inv->id);
    REQUIRE(back);
    CHECK(back->animation == inv->animation);
    Node* copy = h.cloneNode(*back, 0, 0);
    CHECK(copy->animation == inv->animation);

    // Photo projects write neither block, so their files are as before.
    Graph photo;
    photo.addNode("color.invert");
    const auto pj = photo.toJson();
    CHECK_FALSE(pj.contains("video"));
    CHECK_FALSE(pj["nodes"][0].contains("anim"));
}

TEST_CASE("damaged video blocks load with usable values") {
    const auto v = VideoSettings::fromJson(nlohmann::json::parse(R"({"fps": [0, 0], "frameStart": 50, "frameEnd": 3, "frame": "x"})"));
    CHECK(v.fps() > 0);
    CHECK(v.frameEnd >= v.frameStart);
    CHECK(v.frame == v.frameStart);
    CHECK(VideoSettings::fromJson(nlohmann::json(3)) == VideoSettings{});
}

TEST_CASE("a frame change recomputes only what depends on time") {
    Graph g;
    g.video = VideoSettings{};
    Node* time = g.addNode("io.scene_time");
    REQUIRE(time);
    Node* src = g.addNode("color.combine_rgb");
    Node* inv = g.addNode("color.invert");
    Node* mix = g.addNode("math.mix");
    Node* out = g.addNode("io.output");
    g.connect(src->id, 0, inv->id, 0);
    g.connect(inv->id, 0, mix->id, 0);
    g.connect(inv->id, 0, mix->id, 1);
    g.connect(time->id, 1, mix->id, 2);  // Frame drives the mix factor
    g.connect(mix->id, 0, out->id, 0);
    EvalContext ctx;
    ctx.defaultW = ctx.defaultH = 4;
    Evaluator ev;
    ev.evaluateDisplay(g, out->id, ctx);
    ev.recomputeCount = 0;
    ctx.frame = 2;
    ev.evaluateDisplay(g, out->id, ctx);
    // Scene Time and the Mix it feeds; the image branch stays cached.
    CHECK(ev.recomputeCount == 2);
    ev.recomputeCount = 0;
    ev.evaluateDisplay(g, out->id, ctx);
    CHECK(ev.recomputeCount == 0);
}

TEST_CASE("scene time gives seconds and the frame") {
    Graph g;
    g.video = VideoSettings{25, 1, 1, 100, 1};
    Node* time = g.addNode("io.scene_time");
    EvalContext ctx;
    initContextSize(g, ctx);
    ctx.frame = 26;
    Evaluator ev;
    CHECK(toNumber(ev.evaluateOutput(g, time->id, 0, ctx), -1.0f) == doctest::Approx(1.0f));
    CHECK(toNumber(ev.evaluateOutput(g, time->id, 1, ctx), -1.0f) == doctest::Approx(26.0f));
}

TEST_CASE("expressions can read the frame and time") {
    Graph g;
    g.video = VideoSettings{10, 1, 1, 100, 1};
    Node* e = g.addNode("conv.expression");
    e->params[0] = std::string("frame + time");
    Node* out = g.addNode("io.output");
    g.connect(e->id, 0, out->id, 0);
    EvalContext ctx;
    ctx.defaultW = ctx.defaultH = 2;
    initContextSize(g, ctx);
    ctx.frame = 11;
    Evaluator ev;
    ImagePtr img = ev.evaluateDisplay(g, out->id, ctx);
    REQUIRE(img);
    CHECK(img->pixel(0)[0] == doctest::Approx(12.0f));
    CHECK(e->timeDependent());
    e->params[0] = std::string("r + timer");  // a different name that only contains one
    CHECK_FALSE(e->timeDependent());
}

TEST_CASE("time curve maps the frame range through its curve") {
    Graph g;
    g.video = VideoSettings{};
    Node* tc = g.addNode("util.time_curve");
    REQUIRE(tc);
    tc->params[0] = 1;   // Start
    tc->params[1] = 11;  // End
    EvalContext ctx;
    Evaluator ev;
    ctx.frame = 6;
    CHECK(toNumber(ev.evaluateOutput(g, tc->id, 0, ctx), -1.0f) == doctest::Approx(0.5f));
    ctx.frame = 40;
    CHECK(toNumber(ev.evaluateOutput(g, tc->id, 0, ctx), -1.0f) == doctest::Approx(1.0f));
}

TEST_CASE("video-only nodes stay out of photo menus, photo-only ones out of video menus") {
    const auto has = [](bool video, const std::string& t) {
        for (const auto& m : nodemenu::menus(video))
            for (const auto& i : m.items)
                if (i == t) return true;
        return false;
    };
    CHECK(has(true, "io.scene_time"));
    CHECK_FALSE(has(false, "io.scene_time"));
    CHECK_FALSE(has(true, "matte.select_subject"));
    CHECK(has(false, "matte.select_subject"));
    CHECK(has(false, "color.basic"));
    CHECK(has(true, "color.basic"));
}
