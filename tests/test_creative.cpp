// Behaviour of the creative nodes (Distort and Stylize menus) and the texture upgrades.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>

#include "graph/Evaluator.h"
#include "graph/NodeRegistry.h"
#include "nodes/creative/Liquify.h"

namespace {

struct Rig {
    Graph g;
    Node* src = nullptr;
    explicit Rig(const char* r = "u", const char* gr = "v", const char* b = "0.5 + 0.4 * sin(u * 12)") {
        g.colorManagement.linear = false;
        src = g.addNode("conv.image_expression");
        src->params[0] = r;
        src->params[1] = gr;
        src->params[2] = b;
    }
    Node* add(const char* type) {
        Node* n = g.addNode(type);
        REQUIRE(n);
        g.connect(src->id, 0, n->id, 0);
        return n;
    }
    ImagePtr eval(const Node* n, int pin = 0) {
        EvalContext ctx;
        ctx.defaultW = 32;
        ctx.defaultH = 24;
        ctx.colorManagement = g.colorManagement;
        Evaluator ev;
        return toImage(toCpu(ev.evaluateOutput(g, n->id, pin, ctx)), 32, 24);
    }
};

float lum(const float* p) { return 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2]; }

double maxDiff(const Image& a, const Image& b) {
    REQUIRE(a.w == b.w);
    REQUIRE(a.h == b.h);
    double m = 0;
    for (size_t i = 0; i < a.pixelCount(); ++i)
        for (int k = 0; k < 4; ++k) m = std::max(m, double(std::fabs(a.pixel(i)[k] - b.pixel(i)[k])));
    return m;
}

int param(const Node* n, const char* name) {
    const auto& ps = n->info().params;
    for (size_t i = 0; i < ps.size(); ++i)
        if (ps[i].name == name) return int(i);
    FAIL("no param " << name);
    return -1;
}

}  // namespace

TEST_CASE("creative: Mirror reflects the left half onto the right") {
    Rig r;
    Node* m = r.add("distort.mirror");
    ImagePtr out = r.eval(m);
    for (int y = 0; y < out->h; ++y)
        for (int x = 0; x < out->w / 2; ++x)
            for (int k = 0; k < 3; ++k)
                CHECK(out->pixel(size_t(y) * out->w + x)[k] ==
                      doctest::Approx(out->pixel(size_t(y) * out->w + (out->w - 1 - x))[k]).epsilon(1e-4));
}

TEST_CASE("creative: Tile of the whole image is the image") {
    Rig r;
    Node* t = r.add("distort.tile");
    t->params[param(t, "Region Width")] = 1.0f;
    t->params[param(t, "Region Height")] = 1.0f;
    CHECK(maxDiff(*r.eval(t), *r.eval(r.src)) < 1e-4);
}

TEST_CASE("creative: Pixel Sort sorts each row by brightness") {
    Rig r("u * 0.3 + 0.6 * fract(u * 7.3 + v * 3)", "0.5", "0.5");
    Node* s = r.add("stylize.pixel_sort");
    s->params[param(s, "Low")] = 0.0f;
    s->params[param(s, "High")] = 1.0f;
    ImagePtr out = r.eval(s), in = r.eval(r.src);
    for (int y = 0; y < out->h; ++y) {
        std::vector<float> a, b;
        for (int x = 0; x < out->w; ++x) {
            a.push_back(lum(out->pixel(size_t(y) * out->w + x)));
            b.push_back(lum(in->pixel(size_t(y) * in->w + x)));
        }
        CHECK(std::is_sorted(a.begin(), a.end()));
        std::sort(b.begin(), b.end());
        for (size_t i = 0; i < a.size(); ++i) CHECK(a[i] == doctest::Approx(b[i]));  // the same pixels
    }
    // A black mask sorts nothing.
    Node* zero = r.g.addNode("conv.expression");
    zero->params[0] = "0";
    r.g.connect(zero->id, 0, s->id, 1);
    CHECK(maxDiff(*r.eval(s), *in) == 0.0);
}

TEST_CASE("creative: Smear's Lighten only brightens and Darken only darkens") {
    for (int mode : {0, 1}) {
        Rig r;
        Node* s = r.add("stylize.smear");
        s->params[param(s, "Mode")] = mode;
        s->params[param(s, "Threshold")] = mode == 0 ? 0.3f : 0.7f;
        s->params[param(s, "Angle")] = 30.0f;  // a slanted direction exercises the interpolated sweep
        ImagePtr out = r.eval(s), in = r.eval(r.src);
        bool changed = false;
        for (size_t i = 0; i < out->pixelCount(); ++i) {
            const float a = lum(out->pixel(i)), b = lum(in->pixel(i));
            if (mode == 0) CHECK(a >= b - 1e-5f);
            else CHECK(a <= b + 1e-5f);
            changed |= std::fabs(a - b) > 1e-3f;
        }
        CHECK(changed);
    }
}

TEST_CASE("creative: Scramble moves whole tiles") {
    Rig r;
    Node* s = r.add("distort.scramble");
    s->params[param(s, "Amount")] = 0.0f;
    ImagePtr in = r.eval(r.src);
    CHECK(maxDiff(*r.eval(s), *in) < 1e-5);
    s->params[param(s, "Amount")] = 1.0f;
    s->params[param(s, "Columns")] = 4;  // 8 x 8 pixel tiles on 32 x 24
    s->params[param(s, "Rows")] = 3;
    ImagePtr out = r.eval(s);
    CHECK(maxDiff(*out, *in) > 0.01);
    double sa = 0, sb = 0;
    for (size_t i = 0; i < out->pixelCount(); ++i) sa += out->pixel(i)[0], sb += in->pixel(i)[0];
    CHECK(sa == doctest::Approx(sb).epsilon(1e-4));  // a permutation keeps the total
}

TEST_CASE("creative: Step and Repeat with an empty mask leaves the image alone") {
    Rig r;
    Node* s = r.add("distort.step_repeat");
    Node* zero = r.g.addNode("conv.expression");
    zero->params[0] = "0";
    r.g.connect(zero->id, 0, s->id, 1);
    CHECK(maxDiff(*r.eval(s), *r.eval(r.src)) < 1e-5);
}

TEST_CASE("creative: Liquify strokes warp, save and load") {
    Rig r;
    Node* n = r.add("distort.liquify");
    auto* lq = dynamic_cast<LiquifyNode*>(n);
    REQUIRE(lq);
    ImagePtr in = r.eval(r.src);
    CHECK(maxDiff(*r.eval(n), *in) == 0.0);
    lq->beginStroke(0.3f, 0.5f);
    for (int i = 1; i <= 10; ++i) lq->extendStroke(0.3f + 0.03f * i, 0.5f, 32, 24, false);
    REQUIRE(lq->strokes.back().pts.size() > 2);
    CHECK(maxDiff(*r.eval(n), *in) > 0.01);
    nlohmann::json j;
    lq->saveExtra(j);
    LiquifyNode copy;
    copy.initParams();
    copy.loadExtra(j);
    CHECK(copy.signatureExtra() == lq->signatureExtra());
    n->params[LiquifyNode::Amount] = 0.0f;
    CHECK(maxDiff(*r.eval(n), *in) == 0.0);
}

TEST_CASE("creative: Gradient Map at Factor 0 and Dither's palette") {
    Rig r;
    Node* gm = r.add("stylize.gradient_map");
    gm->params[param(gm, "Factor")] = 0.0f;
    CHECK(maxDiff(*r.eval(gm), *r.eval(r.src)) < 1e-6);

    Node* d = r.add("stylize.dither");
    for (int method = 0; method < 6; ++method) {
        d->params[param(d, "Method")] = method;
        ImagePtr out = r.eval(d);
        for (size_t i = 0; i < out->pixelCount(); ++i) {
            const float v = out->pixel(i)[0];
            CHECK((v == 0.0f || v == 1.0f));
        }
    }
}

TEST_CASE("creative: JPEG Glitch at full quality stays close to the picture") {
    Rig r;
    Node* j = r.add("stylize.jpeg_glitch");
    j->params[param(j, "Quality")] = 100.0f;
    j->params[param(j, "Chroma Subsampling")] = false;
    CHECK(maxDiff(*r.eval(j), *r.eval(r.src)) < 0.03);
    j->params[param(j, "Quality")] = 1.0f;
    CHECK(maxDiff(*r.eval(j), *r.eval(r.src)) > 0.05);
}

TEST_CASE("creative: anisotropic Kuwahara keeps a flat picture flat") {
    Rig r("0.3", "0.6", "0.2");
    Node* k = r.add("filter.kuwahara");
    k->params[1] = 1;  // Anisotropic
    ImagePtr out = r.eval(k);
    for (size_t i = 0; i < out->pixelCount(); ++i) {
        CHECK(out->pixel(i)[0] == doctest::Approx(0.3f).epsilon(1e-4));
        CHECK(out->pixel(i)[1] == doctest::Approx(0.6f).epsilon(1e-4));
    }
}

TEST_CASE("textures: Noise W evolves smoothly and loops; Vector moves the pattern") {
    Graph g;
    Node* n = g.addNode("tex.noise");
    auto eval = [&] {
        EvalContext ctx;
        ctx.defaultW = 32;
        ctx.defaultH = 24;
        Evaluator ev;
        return toImage(toCpu(ev.evaluateOutput(g, n->id, 1, ctx)), 32, 24);
    };
    ImagePtr w0 = eval();
    n->params[6] = 1.0f;
    CHECK(maxDiff(*eval(), *w0) < 1e-4);  // a whole turn is back where it started
    n->params[6] = 0.01f;
    const double small = maxDiff(*eval(), *w0);
    n->params[6] = 0.5f;
    const double half = maxDiff(*eval(), *w0);
    CHECK(small < 0.05);
    CHECK(half > small);
    n->params[6] = 0.0f;
    for (int type : {1, 2}) {
        n->params[7] = type;
        CHECK(maxDiff(*eval(), *w0) > 0.01);
    }
    n->params[7] = 0;
    // A Vector of the plain coordinates gives the plain noise back.
    Node* uv = g.addNode("conv.image_expression");
    uv->params[0] = "u";
    uv->params[1] = "v";
    uv->params[2] = "0";
    g.connect(uv->id, 0, n->id, 0);
    CHECK(maxDiff(*eval(), *w0) < 1e-3);
    uv->params[0] = "u * 0.5";
    CHECK(maxDiff(*eval(), *w0) > 0.01);
}

TEST_CASE("creative: Slit-Scan's Length stops the streaks short of the edge") {
    Rig r;
    Node* s = r.add("distort.slit_scan");
    s->params[param(s, "Position")] = 0.25f;  // slit at x = 8 of 32, streaks to the right
    ImagePtr in = r.eval(r.src), full = r.eval(s);
    s->params[param(s, "Length")] = 0.25f;  // 8 pixels: x 8..16
    ImagePtr part = r.eval(s);
    for (int y = 0; y < part->h; ++y)
        for (int x = 0; x < part->w; ++x) {
            const size_t i = size_t(y) * part->w + x;
            const float* want = x <= 15 ? full->pixel(i) : in->pixel(i);
            for (int k = 0; k < 3; ++k) CHECK(part->pixel(i)[k] == doctest::Approx(want[k]).epsilon(1e-5));
        }
}

TEST_CASE("creative: an effect mask limits a node to where it is white") {
    Rig r;
    Node* k = r.add("distort.kaleidoscope");
    int mpin = -1;
    for (int i = 0; i < int(k->info().inputs.size()); ++i)
        if (k->info().inputs[i].effectMask) mpin = i;
    REQUIRE(mpin >= 0);
    ImagePtr in = r.eval(r.src), full = r.eval(k);
    // Left half white, right half black.
    Node* m = r.g.addNode("conv.image_expression");
    m->params[0] = m->params[1] = m->params[2] = "1 - floor(u * 2)";
    r.g.connect(m->id, 0, k->id, mpin);
    ImagePtr out = r.eval(k);
    for (int y = 0; y < out->h; ++y)
        for (int x = 0; x < out->w; ++x) {
            const size_t i = size_t(y) * out->w + x;
            const float* want = x < out->w / 2 ? full->pixel(i) : in->pixel(i);
            for (int c = 0; c < 4; ++c) CHECK(out->pixel(i)[c] == doctest::Approx(want[c]).epsilon(1e-5));
        }
    // Every Distort and Stylize node has one (Gradient Map's Factor input does the same job).
    for (const auto& type : NodeRegistry::instance().types()) {
        const NodeInfo* inf = NodeRegistry::instance().find(type);
        if (inf->category != "Distort" && inf->category != "Stylize") continue;
        bool has = type == "stylize.gradient_map";
        for (const PinDesc& p : inf->inputs) has |= p.effectMask;
        CHECK_MESSAGE(has, type);
    }
}
