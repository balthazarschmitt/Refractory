#pragma once
// Sound during playback: FFmpeg decodes the clip's audio to raw float samples, a miniaudio device
// plays them, and the number of samples played is the playback clock. Blender's playback also
// follows the sound ("Sync: Sync to Audio"), so the picture never drifts from it.
#include <memory>
#include <string>

namespace audio {

class Player {
public:
    Player();
    ~Player();  // stops
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;

    // Plays the clip's sound from startSec, after delaySec of silence (the clip starts later in
    // the scene). False when there is no audio device or FFmpeg can't start; the caller then
    // keeps time with the wall clock. Restarts if already playing.
    bool start(const std::string& pathU8, double startSec, double delaySec);
    void stop();
    bool active() const;

    // Seconds of sound played since start() (silence for the delay included). It holds still
    // while the decoder has produced nothing yet, so the picture waits for the sound, and keeps
    // advancing with silence once the sound has ended.
    double clock() const;

    // Silence instead of sound; the clock continues.
    void setMuted(bool muted);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace audio
