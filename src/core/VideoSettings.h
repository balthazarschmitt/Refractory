#pragma once
// A video project's time settings (Blender's Output Properties > Frame Range and Frame Rate, plus
// the scene's current frame). The root graph holds them; their presence is what makes a project a
// video project. Photo projects have none and save exactly as before.
#include <algorithm>
#include <cmath>

#include <nlohmann/json.hpp>

struct VideoSettings {
    // Frames per second as a fraction, so NTSC rates (30000/1001) stay exact.
    int fpsNum = 30, fpsDen = 1;
    // Frames count from 1, as in Blender. The range is inclusive.
    int frameStart = 1, frameEnd = 250;
    int frame = 1;  // the current frame (the playhead)

    double fps() const { return fpsDen > 0 ? double(fpsNum) / fpsDen : 30.0; }
    // Seconds at the start of frame f, counted from frame 1.
    double seconds(int f) const { return (f - 1) / fps(); }
    int frameCount() const { return std::max(0, frameEnd - frameStart + 1); }
    bool operator==(const VideoSettings&) const = default;

    nlohmann::json toJson() const {
        return {{"fps", {fpsNum, fpsDen}}, {"frameStart", frameStart}, {"frameEnd", frameEnd}, {"frame", frame}};
    }
    // Missing or malformed fields keep their defaults; values are brought into a usable range so a
    // damaged file can't make the timeline loop forever or divide by zero.
    static VideoSettings fromJson(const nlohmann::json& j) {
        VideoSettings v;
        if (!j.is_object()) return v;
        auto num = [&](const char* k, int def) {
            auto it = j.find(k);
            if (it == j.end() || !it->is_number()) return def;
            const double d = it->get<double>();
            return std::isfinite(d) ? int(std::clamp(d, -1e7, 1e7)) : def;
        };
        if (auto f = j.find("fps"); f != j.end() && f->is_array() && f->size() == 2 && (*f)[0].is_number() &&
                                    (*f)[1].is_number()) {
            const double n = (*f)[0].get<double>(), d = (*f)[1].get<double>();
            if (std::isfinite(n) && std::isfinite(d) && n >= 1 && d >= 1 && n / d <= 1000) {
                v.fpsNum = int(n);
                v.fpsDen = int(d);
            }
        }
        v.frameStart = num("frameStart", v.frameStart);
        v.frameEnd = std::max(v.frameStart, num("frameEnd", v.frameEnd));
        v.frame = num("frame", v.frameStart);
        return v;
    }
};
