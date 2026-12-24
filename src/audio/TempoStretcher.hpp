#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <vector>

namespace our::audio {

// Real-time stereo time-stretcher (WSOLA pitch-preserving) + anti-aliased cubic varispeed.
// Operates strictly without dynamic allocations inside render().
class TempoStretcher {
public:
    static constexpr size_t kChannels = 2;
    static constexpr size_t kSampleRate = 44100;
    static constexpr size_t kHop = 512;
    static constexpr size_t kWindowSize = kHop * 2;  // 1024 (~23.2ms)
    static constexpr size_t kSeekRadius = 256;       // ±5.8ms correlation search
    static constexpr size_t kMaxSrcFrames = 16384;

    using PullFramesFn = size_t (*)(void* ctx, float* outStereo, size_t maxFrames);

    TempoStretcher();

    void reset() noexcept;

    [[nodiscard]] double queuedSourceFrames() const noexcept {
        return queuedSourceFrames_.load(std::memory_order_relaxed);
    }

    size_t render(
        float* outStereo,
        size_t outFrames,
        float speed,
        bool preservePitch,
        bool sourceEnded,
        PullFramesFn pullFn,
        void* pullCtx);

private:
    void pullIntoBuffer(size_t targetFrames, PullFramesFn pullFn, void* pullCtx);
    void compactSourceBuffer();
    void updateQueuedSourceFrames(double speed) noexcept;
    void updateVarispeedLp(double speed) noexcept;
    void applyVarispeedLp(float* stereoFrames, size_t count) noexcept;
    size_t findBestOverlapOffset(size_t searchMin, size_t searchMax) const noexcept;
    bool synthesizeWsolaHop(float speed, bool sourceEnded);
    size_t renderVarispeed(float* outStereo, size_t outFrames, double speed, bool sourceEnded, PullFramesFn pullFn, void* pullCtx);

    std::vector<float> srcBuf_;
    size_t srcFramesAvail_ = 0;
    double readCursor_ = 0.0;

    // WSOLA state
    std::array<float, kWindowSize> hann_{};
    std::array<float, kHop * kChannels> olaOut_{};
    size_t olaOutRead_ = 0;
    size_t olaOutAvail_ = 0;
    std::array<float, kHop * kChannels> prevTail_{};
    std::array<float, kHop * kChannels> matchRef_{};
    bool wsolaPrimed_ = false;

    // Varispeed anti-aliasing 2-pole Butterworth biquad (L + R)
    double lpSpeed_ = 1.0;
    double lpB0_ = 1.0, lpB1_ = 0.0, lpB2_ = 0.0, lpA1_ = 0.0, lpA2_ = 0.0;
    double lpZ1L_ = 0.0, lpZ2L_ = 0.0, lpZ1R_ = 0.0, lpZ2R_ = 0.0;
    size_t lpFilteredUpTo_ = 0;
    std::atomic<double> queuedSourceFrames_{0.0};
};

}  // namespace our::audio
