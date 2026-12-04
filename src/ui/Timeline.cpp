#include "ui/Timeline.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>

#include <imgui.h>
#include <imgui_internal.h>

#include "core/VideoSettings.h"
#include "ui/Icons.h"
#include "ui/Style.h"
#include "ui/Theme.h"
#include "ui/Widgets.h"

std::string Timeline::timecode(const VideoSettings& v, int frame) {
    // Timecode counts whole seconds at the nominal rate (29.97 counts as 30, non-drop).
    const int rate = std::max(1, int(std::lround(v.fps())));
    const long f = std::max(0L, long(frame) - 1);
    const long s = f / rate, ff = f % rate;
    char buf[48];
    if (s >= 3600) std::snprintf(buf, sizeof buf, "%02ld:%02ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60, ff);
    else std::snprintf(buf, sizeof buf, "%02ld:%02ld:%02ld", s / 60, s % 60, ff);
    return buf;
}

int Timeline::tickStep(float pxPerFrame, float minPx) {
    if (!(pxPerFrame > 0)) return 1;
    for (int step = 1;; step *= 10)
        for (const int m : {1, 2, 5})
            if (step * m * pxPerFrame >= minPx || step * m >= 100000000) return step * m;
}

Timeline::Actions Timeline::draw(VideoSettings& v, const std::vector<float>& keys, bool playing, bool& loop, bool& mute,
                                 bool& autoKey) {
    Actions a;
    auto go = [&](int f) {
        a.setFrame = true;
        a.frame = std::clamp(f, v.frameStart, v.frameEnd);
    };

    // ---- transport row
    if (ui::IconButton(ICON_SKIP_BACK, "Jump to Start", false, "Shift+Left")) go(v.frameStart);
    ImGui::SameLine();
    if (ui::IconButton(ICON_STEP_BACK, "Previous Frame", false, "Left")) go(v.frame - 1);
    ImGui::SameLine();
    if (ui::IconButton(playing ? ICON_PAUSE : ICON_PLAY, playing ? "Pause" : "Play", playing, "Space")) a.togglePlay = true;
    ImGui::SameLine();
    if (ui::IconButton(ICON_STEP_FORWARD, "Next Frame", false, "Right")) go(v.frame + 1);
    ImGui::SameLine();
    if (ui::IconButton(ICON_SKIP_FORWARD, "Jump to End", false, "Shift+Right")) go(v.frameEnd);
    ImGui::SameLine();
    if (ui::IconButton(ICON_REPEAT, "Loop", loop, nullptr, "Play from the start again after the last frame")) loop = !loop;
    ImGui::SameLine();
    if (ui::IconButton(mute ? ICON_VOLUME_OFF : ICON_VOLUME, mute ? "Unmute" : "Mute", mute, nullptr,
                       "Silence the sound while playing (exports keep it)"))
        mute = !mute;
    ImGui::SameLine();
    // Blender's record button: while it is on, every change is keyed on the current frame.
    if (autoKey) ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(230, 80, 70, 255));
    const bool autoClicked = ui::IconButton(ICON_CIRCLE, "Auto Keying", autoKey, nullptr,
                                            "Key every setting you change on the current frame");
    if (autoKey) ImGui::PopStyleColor();
    if (autoClicked) autoKey = !autoKey;

    const float s = style::scale();
    ImGui::SameLine(0, 16 * s);
    int frame = v.frame;
    ImGui::SetNextItemWidth(72 * s);
    if (ImGui::InputInt("##frame", &frame, 0, 0)) go(frame);
    if (ImGui::IsItemHovered()) ui::Tooltip("Current Frame", nullptr, "The frame under the playhead");
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", timecode(v, v.frame).c_str());
    if (proxyProgress >= 0) {
        // Until the proxy is ready, playback decodes the original (slower for big clips).
        ImGui::SameLine(0, 16 * style::scale());
        ImGui::SetNextItemWidth(120 * style::scale());
        char label[48];
        std::snprintf(label, sizeof label, "Proxy %d%%", int(proxyProgress * 100));
        ImGui::ProgressBar(proxyProgress, ImVec2(120 * style::scale(), ImGui::GetFrameHeight() * 0.7f), label);
        if (ImGui::IsItemHovered())
            ui::Tooltip("Building Proxy", nullptr,
                        "A smaller copy of the clip for smooth playback and scrubbing. Until it is ready, frames "
                        "come from the original. Exports always use the original.");
    }

    // Start and End on the right, as Blender's.
    const float fieldW = 64 * s;
    const float labels = ImGui::CalcTextSize("Start").x + ImGui::CalcTextSize("End").x;
    const float right = labels + fieldW * 2 + ImGui::GetStyle().ItemInnerSpacing.x * 2 + ImGui::GetStyle().ItemSpacing.x * 3;
    ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 16 * s, ImGui::GetContentRegionMax().x - right));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Start");
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::SetNextItemWidth(fieldW);
    int start = v.frameStart, end = v.frameEnd;
    if (ImGui::DragInt("##start", &start, 0.2f, -100000, end, "%d", ImGuiSliderFlags_AlwaysClamp) && start != v.frameStart) {
        v.frameStart = std::min(start, v.frameEnd);
        a.rangeChanged = true;
    }
    if (ImGui::IsItemHovered()) ui::Tooltip("Start", nullptr, "The first frame played and exported");
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("End");
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::SetNextItemWidth(fieldW);
    if (ImGui::DragInt("##end", &end, 0.2f, start, 10000000, "%d", ImGuiSliderFlags_AlwaysClamp) && end != v.frameEnd) {
        v.frameEnd = std::max(end, v.frameStart);
        a.rangeChanged = true;
    }
    if (ImGui::IsItemHovered()) ui::Tooltip("End", nullptr, "The last frame played and exported");
    if (a.rangeChanged && (v.frame < v.frameStart || v.frame > v.frameEnd)) go(v.frame);

    // ---- the track: a ruler of frames over the range, keyframe diamonds, and the playhead
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = std::max(32.0f, ImGui::GetContentRegionAvail().x);
    const float h = std::max(ImGui::GetFrameHeight() * 2.0f, ImGui::GetContentRegionAvail().y);
    ImGui::InvisibleButton("##track", ImVec2(w, h));
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    // Frames sit on cells: frame f fills [x(f) - half, x(f) + half], so the first and last are
    // inside the track.
    const float pad = 10 * s;
    const int count = std::max(1, v.frameEnd - v.frameStart + 1);
    const float pxPerFrame = (w - 2 * pad) / float(std::max(1, count - 1));
    auto xOf = [&](float f) { return p0.x + pad + (f - v.frameStart) * pxPerFrame; };
    auto frameAt = [&](float x) { return v.frameStart + int(std::lround((x - p0.x - pad) / std::max(1e-6f, pxPerFrame))); };
    const float rulerH = ImGui::GetTextLineHeight() + 4 * s;
    const float ky = p0.y + rulerH + (h - rulerH) * 0.5f, kr = 6.5f * s;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    // Keys are whole frames here (the curves allow fractions, but the UI sets whole ones).
    std::vector<int> keyFrames;
    for (const float k : keys) {
        const int f = int(std::lround(k));
        if (keyFrames.empty() || keyFrames.back() != f) keyFrames.push_back(f);
    }
    std::erase_if(selected_, [&](int f) { return !std::binary_search(keyFrames.begin(), keyFrames.end(), f); });
    // The diamond under the mouse: the nearest within its size (and a little), on its row.
    auto keyUnder = [&]() -> int {
        if (std::fabs(mouse.y - ky) > kr + 8 * s) return INT_MIN;
        int best = INT_MIN;
        // Up to half a frame either side where frames are wide, so a key is easy to catch.
        float bestD = std::max(kr + 3 * s, std::min(pxPerFrame * 0.5f, 12 * s));
        for (const int f : keyFrames) {
            const float d = std::fabs(xOf(float(f)) - mouse.x);
            if (d <= bestD) bestD = d, best = f;
        }
        return best;
    };
    const bool shift = ImGui::GetIO().KeyShift;
    if (ImGui::IsItemActivated()) {
        // A diamond is selected (Shift adds or removes it) and can be dragged; anywhere else
        // scrubs and drops the selection, as in Blender's Dope Sheet.
        const int k = keyUnder();
        draggingKeys_ = k != INT_MIN;
        dragStartX_ = mouse.x;
        dragBy_ = 0;
        if (draggingKeys_) {
            if (shift) {
                if (!selected_.erase(k)) selected_.insert(k);
                if (!selected_.count(k)) draggingKeys_ = false;
            } else if (!selected_.count(k)) {
                selected_ = {k};
            }
        } else if (!shift) {
            selected_.clear();
        }
    }
    if (active && draggingKeys_) {
        dragBy_ = int(std::lround((mouse.x - dragStartX_) / std::max(1e-6f, pxPerFrame)));
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    } else if (active) {
        a.scrubbing = true;
        const int f = std::clamp(frameAt(mouse.x), v.frameStart, v.frameEnd);
        if (f != v.frame) go(f);
    }
    if (ImGui::IsItemDeactivated() && draggingKeys_) {
        if (dragBy_ != 0 && !selected_.empty()) {
            a.keyFrames.assign(selected_.begin(), selected_.end());
            a.moveKeys = dragBy_;
            std::set<int> moved;
            for (const int f : selected_) moved.insert(f + dragBy_);
            selected_ = std::move(moved);
        }
        draggingKeys_ = false;
        dragBy_ = 0;
    }
    if (hovered && !active) ImGui::SetMouseCursor(keyUnder() != INT_MIN ? ImGuiMouseCursor_Hand : ImGuiMouseCursor_ResizeEW);

    // Right-click on a diamond: its interpolation, or delete it (with the rest of the selection).
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        const int k = keyUnder();
        if (k != INT_MIN) {
            if (!selected_.count(k)) selected_ = {k};
            ImGui::OpenPopup("##keyMenu");
        }
    }
    if (ImGui::BeginPopup("##keyMenu")) {
        ImGui::TextDisabled(selected_.size() == 1 ? "Keyframe" : "%d Keyframes", int(selected_.size()));
        ImGui::Separator();
        static const char* const kInterp[] = {"Constant", "Linear", "Bezier"};
        for (int m = 0; m < 3; ++m)
            if (ImGui::MenuItem(kInterp[m])) a.setInterp = m;
        ImGui::Separator();
        if (ImGui::MenuItem("Delete Keyframes", "X")) a.deleteKeys = true;
        ImGui::EndPopup();
    }
    // X or Delete removes the selected keys while the Timeline has the mouse or the focus.
    if (!selected_.empty() && !ImGui::GetIO().WantTextInput &&
        (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) || ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) &&
        !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyAlt &&
        (ImGui::IsKeyPressed(ImGuiKey_X, false) || ImGui::IsKeyPressed(ImGuiKey_Delete, false)))
        a.deleteKeys = true;
    if ((a.deleteKeys || a.setInterp >= 0) && a.keyFrames.empty()) a.keyFrames.assign(selected_.begin(), selected_.end());
    if (a.deleteKeys) selected_.clear();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + w, p0.y + h);
    dl->AddRectFilled(p0, p1, theme::col(theme::Canvas), ImGui::GetStyle().FrameRounding);
    const ImU32 tick = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    const ImU32 minor = ImGui::GetColorU32(ImGuiCol_TextDisabled, 0.35f);
    const int step = tickStep(pxPerFrame, ImGui::CalcTextSize("00000").x + 8 * s);
    const int minorStep = std::max(1, step / (step % 5 == 0 ? 5 : 2));
    // Ticks at multiples of the step (frame 1 aside, as Blender numbers from 0's grid).
    const int first = v.frameStart - ((v.frameStart % minorStep) + minorStep) % minorStep;
    for (int f = first; f <= v.frameEnd; f += minorStep) {
        if (f < v.frameStart) continue;
        const float x = IM_TRUNC(xOf(float(f))) + 0.5f;
        const bool major = f % step == 0;
        dl->AddLine(ImVec2(x, p0.y + rulerH), ImVec2(x, p1.y), major ? minor : ImGui::GetColorU32(ImGuiCol_TextDisabled, 0.15f));
        if (major) {
            char num[16];
            std::snprintf(num, sizeof num, "%d", f);
            const float tw = ImGui::CalcTextSize(num).x;
            dl->AddText(ImVec2(std::clamp(x - tw * 0.5f, p0.x + 2, p1.x - tw - 2), p0.y + 2 * s), tick, num);
        }
    }

    // Keyframes of the selected nodes: diamonds along the middle of the track, Blender's white,
    // and its orange when selected (drawn where a drag would put them).
    const ImU32 keySel = IM_COL32(255, 160, 40, 255);
    for (const int f : keyFrames) {
        const bool sel = selected_.count(f) > 0;
        const float k = float(f + (sel && draggingKeys_ ? dragBy_ : 0));
        if (k < v.frameStart - 0.5f || k > v.frameEnd + 0.5f) continue;
        const float x = xOf(k);
        const float r = sel ? kr * 1.2f : kr;
        const ImVec2 d[4] = {{x, ky - r}, {x + r, ky}, {x, ky + r}, {x - r, ky}};
        dl->AddConvexPolyFilled(d, 4, sel ? keySel : IM_COL32(220, 220, 220, 255));
        dl->AddPolyline(d, 4, IM_COL32(0, 0, 0, 200), ImDrawFlags_Closed, 1.0f);
    }

    // The playhead: a line with the frame number in a box on the ruler, in the accent colour.
    const float px = IM_TRUNC(xOf(float(v.frame))) + 0.5f;
    const ImU32 acc = ui::accent();
    dl->AddLine(ImVec2(px, p0.y + rulerH), ImVec2(px, p1.y), acc, 2 * s);
    char num[16];
    std::snprintf(num, sizeof num, "%d", v.frame);
    const ImVec2 ts = ImGui::CalcTextSize(num);
    const float bw = ts.x + 8 * s;
    const float bx = std::clamp(px - bw * 0.5f, p0.x, p1.x - bw);
    dl->AddRectFilled(ImVec2(bx, p0.y + 1 * s), ImVec2(bx + bw, p0.y + rulerH), acc, 3 * s);
    dl->AddText(ImVec2(bx + 4 * s, p0.y + 2 * s), IM_COL32(255, 255, 255, 255), num);
    return a;
}
