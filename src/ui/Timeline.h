#pragma once
// Blender's Timeline for video projects: the transport (jump to start or end, step, play), the
// current frame and its timecode, the frame range, loop and mute, and a track below with the
// playhead and keyframe diamonds. Click or drag on the track to scrub. The panel only reports
// what was asked for; the App moves the playhead, plays and records undo steps.
#include <set>
#include <string>
#include <vector>

struct VideoSettings;

class Timeline {
public:
    struct Actions {
        bool setFrame = false;  // the playhead moved to `frame`
        int frame = 0;
        bool togglePlay = false;
        bool rangeChanged = false;  // Start or End was edited (an edit of the project)
        bool scrubbing = false;     // the playhead is being dragged on the track
        // Edits of the keys on the selected frames (`keyFrames`), of every node shown.
        std::vector<float> keyFrames;
        int moveKeys = 0;      // frames to move them by (a drag that ended)
        bool deleteKeys = false;
        int setInterp = -1;    // an anim::Interp for them
    };
    // `keys`: frames with keyframes to mark on the track (sorted). Loop, mute and Auto Keying
    // are the App's settings, toggled in place.
    Actions draw(VideoSettings& v, const std::vector<float>& keys, bool playing, bool& loop, bool& mute, bool& autoKey);

    // Hours:minutes:seconds:frames at the nominal (rounded) rate, as editors show it; the hours
    // only past one. Frame 1 is 00:00:00.
    static std::string timecode(const VideoSettings& v, int frame);
    // The labelled ticks' spacing in frames (1, 2, 5, 10, 20, 50...) for `pxPerFrame`, at least
    // `minPx` apart.
    static int tickStep(float pxPerFrame, float minPx);

    // The clip's playback proxy being built (0..1), or negative: shown next to the timecode.
    float proxyProgress = -1;

private:
    // Keyframe diamonds: the selected frames, and a drag moving them.
    std::set<int> selected_;
    bool draggingKeys_ = false;
    float dragStartX_ = 0;
    int dragBy_ = 0;
};
