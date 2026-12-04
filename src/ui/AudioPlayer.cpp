#include "ui/AudioPlayer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include "io/Process.h"

#define MA_NO_ENCODING
#define MA_NO_DECODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

namespace audio {

namespace {
constexpr int kRate = 48000;
constexpr int kChannels = 2;
constexpr size_t kRingFrames = size_t(kRate) * 2;  // about 2 s of read-ahead
}  // namespace

struct Player::Impl {
    ma_device device;
    bool deviceReady = false;
    bool deviceTried = false;

    proc::Process ffmpeg;
    std::thread reader;
    std::atomic<bool> stopping{false};
    std::atomic<bool> running{false};

    // Single producer (reader thread), single consumer (audio callback): monotonic frame counters.
    std::vector<float> ring = std::vector<float>(kRingFrames * kChannels);
    std::atomic<uint64_t> written{0}, consumed{0};
    std::atomic<bool> gotData{false}, eof{false};

    std::atomic<uint64_t> played{0};
    std::atomic<bool> muted{false};
    uint64_t delayLeft = 0;  // frames of silence still to output (callback only; set while stopped)

    static void callback(ma_device* dev, void* out, const void*, ma_uint32 frames) {
        static_cast<Impl*>(dev->pUserData)->fill(static_cast<float*>(out), frames);
    }

    void fill(float* out, ma_uint32 frames) {
        std::memset(out, 0, size_t(frames) * kChannels * sizeof(float));
        // Nothing advances until the decoder has delivered (or ended), so a slow start doesn't
        // make the picture run ahead of the sound.
        if (!gotData.load(std::memory_order_acquire) && !eof.load(std::memory_order_acquire)) return;
        ma_uint32 done = 0;
        if (delayLeft) {
            const ma_uint32 n = ma_uint32(std::min<uint64_t>(delayLeft, frames));
            delayLeft -= n;
            done = n;
        }
        const bool mute = muted.load(std::memory_order_relaxed);
        while (done < frames) {
            const uint64_t w = written.load(std::memory_order_acquire), r = consumed.load(std::memory_order_relaxed);
            const size_t avail = size_t(w - r);
            if (avail == 0) {
                // Ended: silence, and time carries on. Otherwise an underrun: wait for more.
                if (eof.load(std::memory_order_acquire) && written.load(std::memory_order_acquire) == w) done = frames;
                else frames = done;  // stop here without advancing past what was played
                break;
            }
            const size_t pos = size_t(r % kRingFrames);
            const size_t n = std::min({size_t(frames - done), avail, kRingFrames - pos});
            if (!mute) std::memcpy(out + size_t(done) * kChannels, &ring[pos * kChannels], n * kChannels * sizeof(float));
            consumed.store(r + n, std::memory_order_release);
            done += ma_uint32(n);
        }
        played.fetch_add(done, std::memory_order_relaxed);
    }

    void readLoop() {
        std::vector<uint8_t> buf(16384 + 8);
        size_t carry = 0;  // bytes of a partial frame kept from the last read
        std::vector<float> samples;
        while (!stopping.load()) {
            const size_t got = ffmpeg.read(buf.data() + carry, 16384);
            if (got == 0) break;
            const size_t bytes = carry + got;
            const size_t frames = bytes / (kChannels * sizeof(float));
            const size_t used = frames * kChannels * sizeof(float);
            samples.resize(frames * kChannels);
            std::memcpy(samples.data(), buf.data(), used);
            carry = bytes - used;
            std::memmove(buf.data(), buf.data() + used, carry);
            size_t pushed = 0;
            while (pushed < frames && !stopping.load()) {
                const uint64_t w = written.load(std::memory_order_relaxed), r = consumed.load(std::memory_order_acquire);
                const size_t space = kRingFrames - size_t(w - r);
                if (space == 0) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    continue;
                }
                const size_t pos = size_t(w % kRingFrames);
                const size_t n = std::min({frames - pushed, space, kRingFrames - pos});
                std::memcpy(&ring[pos * kChannels], &samples[pushed * kChannels], n * kChannels * sizeof(float));
                written.store(w + n, std::memory_order_release);
                pushed += n;
                gotData.store(true, std::memory_order_release);
            }
        }
        eof.store(true, std::memory_order_release);
    }

    bool ensureDevice() {
        if (deviceReady) return true;
        if (deviceTried) return false;
        deviceTried = true;
        ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
        cfg.playback.format = ma_format_f32;
        cfg.playback.channels = kChannels;
        cfg.sampleRate = kRate;
        cfg.dataCallback = &Impl::callback;
        cfg.pUserData = this;
        deviceReady = ma_device_init(nullptr, &cfg, &device) == MA_SUCCESS;
        return deviceReady;
    }

    void stop() {
        if (deviceReady) ma_device_stop(&device);
        stopping = true;
        ffmpeg.kill();  // unblocks the reader's read()
        if (reader.joinable()) reader.join();
        ffmpeg.wait();
        running = false;
    }
};

Player::Player() : d_(new Impl) {}
Player::~Player() {
    d_->stop();
    if (d_->deviceReady) ma_device_uninit(&d_->device);
}

bool Player::start(const std::string& pathU8, double startSec, double delaySec) {
    stop();
    Impl& d = *d_;
    if (!d.ensureDevice()) return false;
    if (!proc::onPath("ffmpeg")) return false;
    d.written = 0;
    d.consumed = 0;
    d.played = 0;
    d.gotData = false;
    d.eof = false;
    d.stopping = false;
    d.delayLeft = uint64_t(std::max(0.0, delaySec) * kRate + 0.5);
    std::vector<std::string> args = {"ffmpeg", "-nostdin", "-v", "error"};
    if (startSec > 0) {
        args.push_back("-ss");
        args.push_back(std::to_string(startSec));
    }
    for (const char* a : {"-i"}) args.push_back(a);
    args.push_back(pathU8);
    for (const char* a : {"-vn", "-f", "f32le", "-ac", "2", "-ar", "48000", "pipe:1"}) args.push_back(a);
    if (!d.ffmpeg.start(args)) return false;
    d.reader = std::thread([&d] { d.readLoop(); });
    if (ma_device_start(&d.device) != MA_SUCCESS) {
        d.stop();
        return false;
    }
    d.running = true;
    return true;
}

void Player::stop() {
    if (d_->running || d_->reader.joinable()) d_->stop();
}

bool Player::active() const { return d_->running; }

double Player::clock() const { return double(d_->played.load(std::memory_order_relaxed)) / kRate; }

void Player::setMuted(bool muted) { d_->muted.store(muted, std::memory_order_relaxed); }

}  // namespace audio
