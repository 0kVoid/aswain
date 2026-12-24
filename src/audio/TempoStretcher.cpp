#include "audio/TempoStretcher.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace our::audio {

namespace {
constexpr double kPi = 3.14159265358979323846;

inline float catmullRom(float ym1, float y0, float y1, float y2, float t) noexcept {
    const float t2 = t * t;
    const float t3 = t2 * t;
    return 0.5f * ((2.0f * y0) +
                   (-ym1 + y1) * t +
                   (2.0f * ym1 - 5.0f * y0 + 4.0f * y1 - y2) * t2 +
                   (-ym1 + 3.0f * y0 - 3.0f * y1 + y2) * t3);
}
}  // namespace

TempoStretcher::TempoStretcher()
    : srcBuf_(kMaxSrcFrames * kChannels, 0.0f) {
    // Periodic Hann window: hann[i] + hann[i + kHop] == 1.0 identically for 50% OLA
    for (size_t i = 0; i < kWindowSize; ++i) {
        hann_[i] = static_cast<float>(0.5 * (1.0 - std::cos((2.0 * kPi * static_cast<double>(i)) /
                                                            static_cast<double>(kWindowSize))));
    }
}

void TempoStretcher::reset() noexcept {
    srcFramesAvail_ = 0;
    readCursor_ = 0.0;
    olaOutRead_ = 0;
    olaOutAvail_ = 0;
    olaOut_.fill(0.0f);
    prevTail_.fill(0.0f);
    matchRef_.fill(0.0f);
    wsolaPrimed_ = false;
    lpSpeed_ = 1.0;
    lpZ1L_ = lpZ2L_ = lpZ1R_ = lpZ2R_ = 0.0;
    lpFilteredUpTo_ = 0;
    queuedSourceFrames_.store(0.0, std::memory_order_relaxed);
}

void TempoStretcher::updateQueuedSourceFrames(double speed) noexcept {
    const double avail = static_cast<double>(srcFramesAvail_);
    const double srcRemaining = (avail > readCursor_) ? (avail - readCursor_) : 0.0;
    const double olaRemaining = (olaOutAvail_ > olaOutRead_)
        ? static_cast<double>(olaOutAvail_ - olaOutRead_) * speed
        : 0.0;
    queuedSourceFrames_.store(std::max(0.0, srcRemaining + olaRemaining), std::memory_order_relaxed);
}

void TempoStretcher::updateVarispeedLp(double speed) noexcept {
    if (std::abs(speed - lpSpeed_) < 0.01) {
        return;
    }
    lpSpeed_ = speed;
    if (speed <= 1.02) {
        lpB0_ = 1.0;
        lpB1_ = lpB2_ = lpA1_ = lpA2_ = 0.0;
        return;
    }
    // 2-pole Butterworth low-pass below folded Nyquist / speed
    const double cutoff = std::clamp((0.42 * static_cast<double>(kSampleRate)) / speed, 2400.0, 19500.0);
    const double w0 = 2.0 * kPi * cutoff / static_cast<double>(kSampleRate);
    const double cosW0 = std::cos(w0);
    const double sinW0 = std::sin(w0);
    const double alpha = sinW0 / std::sqrt(2.0);
    const double a0 = 1.0 + alpha;
    lpB0_ = ((1.0 - cosW0) * 0.5) / a0;
    lpB1_ = (1.0 - cosW0) / a0;
    lpB2_ = lpB0_;
    lpA1_ = (-2.0 * cosW0) / a0;
    lpA2_ = (1.0 - alpha) / a0;
}

void TempoStretcher::applyVarispeedLp(float* stereoFrames, size_t count) noexcept {
    if (lpSpeed_ <= 1.02 || count == 0) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        const double xl = static_cast<double>(stereoFrames[i * 2]);
        const double yl = lpB0_ * xl + lpZ1L_;
        lpZ1L_ = lpB1_ * xl - lpA1_ * yl + lpZ2L_;
        lpZ2L_ = lpB2_ * xl - lpA2_ * yl;
        stereoFrames[i * 2] = static_cast<float>(yl);

        const double xr = static_cast<double>(stereoFrames[i * 2 + 1]);
        const double yr = lpB0_ * xr + lpZ1R_;
        lpZ1R_ = lpB1_ * xr - lpA1_ * yr + lpZ2R_;
        lpZ2R_ = lpB2_ * xr - lpA2_ * yr;
        stereoFrames[i * 2 + 1] = static_cast<float>(yr);
    }
}

void TempoStretcher::pullIntoBuffer(size_t targetFrames, PullFramesFn pullFn, void* pullCtx) {
    const size_t goal = std::min(kMaxSrcFrames, targetFrames);
    while (srcFramesAvail_ < goal) {
        const size_t got = pullFn(
            pullCtx,
            srcBuf_.data() + srcFramesAvail_ * kChannels,
            goal - srcFramesAvail_);
        if (got == 0) {
            break;
        }
        srcFramesAvail_ += got;
    }
}

void TempoStretcher::compactSourceBuffer() {
    // Keep at least kSeekRadius frames behind cursor for WSOLA left search & Catmull-Rom ym1.
    const double minKeepCursor = std::max(0.0, readCursor_ - static_cast<double>(kSeekRadius + 8));
    const size_t drop = std::min(srcFramesAvail_, static_cast<size_t>(std::floor(minKeepCursor)));
    if (drop == 0) {
        return;
    }
    const size_t rem = srcFramesAvail_ - drop;
    if (rem > 0) {
        std::memmove(srcBuf_.data(), srcBuf_.data() + drop * kChannels, rem * kChannels * sizeof(float));
    }
    srcFramesAvail_ = rem;
    readCursor_ = std::max(0.0, readCursor_ - static_cast<double>(drop));
    lpFilteredUpTo_ = (lpFilteredUpTo_ > drop) ? (lpFilteredUpTo_ - drop) : 0;
}

size_t TempoStretcher::findBestOverlapOffset(size_t searchMin, size_t searchMax) const noexcept {
    if (searchMin >= searchMax) {
        return searchMin;
    }

    auto scoreAt = [&](size_t idx, size_t stride) -> double {
        double dot = 0.0;
        double engCand = 0.0;
        const float* cand = srcBuf_.data() + idx * kChannels;
        for (size_t k = 0; k < kHop; k += stride) {
            const double rl = static_cast<double>(matchRef_[k * 2]);
            const double rr = static_cast<double>(matchRef_[k * 2 + 1]);
            const double cl = static_cast<double>(cand[k * 2]);
            const double cr = static_cast<double>(cand[k * 2 + 1]);
            dot += rl * cl + rr * cr;
            engCand += cl * cl + cr * cr;
        }
        if (engCand < 1e-10) {
            return 0.0;
        }
        return dot / std::sqrt(engCand + 1e-9);
    };

    // Coarse search stride 4, then local refine ±4 frames
    size_t bestIdx = searchMin;
    double bestScore = -std::numeric_limits<double>::infinity();
    for (size_t idx = searchMin; idx <= searchMax; idx += 4) {
        const double s = scoreAt(idx, 4);
        if (s > bestScore) {
            bestScore = s;
            bestIdx = idx;
        }
    }
    const size_t fineMin = (bestIdx > searchMin + 3) ? (bestIdx - 3) : searchMin;
    const size_t fineMax = std::min(searchMax, bestIdx + 3);
    for (size_t idx = fineMin; idx <= fineMax; ++idx) {
        const double s = scoreAt(idx, 1);
        if (s > bestScore) {
            bestScore = s;
            bestIdx = idx;
        }
    }
    return bestIdx;
}

bool TempoStretcher::synthesizeWsolaHop(float speed, bool sourceEnded) {
    const size_t targetPos = static_cast<size_t>(std::llround(readCursor_));
    if (srcFramesAvail_ < kWindowSize) {
        if (!sourceEnded || srcFramesAvail_ == 0 || targetPos >= srcFramesAvail_) {
            return false;
        }
        const size_t rem = std::min(kHop, srcFramesAvail_ - targetPos);
        if (wsolaPrimed_) {
            for (size_t k = 0; k < rem; ++k) {
                const size_t sIdx = (targetPos + k) * kChannels;
                olaOut_[k * 2] = prevTail_[k * 2] + srcBuf_[sIdx] * hann_[k];
                olaOut_[k * 2 + 1] = prevTail_[k * 2 + 1] + srcBuf_[sIdx + 1] * hann_[k];
            }
        } else {
            std::memcpy(olaOut_.data(), srcBuf_.data() + targetPos * kChannels, rem * kChannels * sizeof(float));
        }
        olaOutRead_ = 0;
        olaOutAvail_ = rem;
        readCursor_ = static_cast<double>(srcFramesAvail_);
        return rem > 0;
    }

    const size_t maxValidStart = srcFramesAvail_ - kWindowSize;
    const size_t clampedTarget = std::min(targetPos, maxValidStart);
    size_t bestIdx = clampedTarget;

    if (!wsolaPrimed_) {
        std::memcpy(olaOut_.data(), srcBuf_.data() + bestIdx * kChannels, kHop * kChannels * sizeof(float));
        wsolaPrimed_ = true;
    } else {
        const size_t searchMin = (clampedTarget > kSeekRadius) ? (clampedTarget - kSeekRadius) : 0;
        const size_t searchMax = std::min(maxValidStart, clampedTarget + kSeekRadius);
        bestIdx = findBestOverlapOffset(searchMin, searchMax);

        const float* chosen = srcBuf_.data() + bestIdx * kChannels;
        for (size_t k = 0; k < kHop; ++k) {
            const float wIn = hann_[k];
            olaOut_[k * 2] = prevTail_[k * 2] + chosen[k * 2] * wIn;
            olaOut_[k * 2 + 1] = prevTail_[k * 2 + 1] + chosen[k * 2 + 1] * wIn;
        }
    }

    const float* nextHalf = srcBuf_.data() + (bestIdx + kHop) * kChannels;
    std::memcpy(matchRef_.data(), nextHalf, kHop * kChannels * sizeof(float));
    for (size_t k = 0; k < kHop; ++k) {
        const float wOut = hann_[k + kHop];
        prevTail_[k * 2] = nextHalf[k * 2] * wOut;
        prevTail_[k * 2 + 1] = nextHalf[k * 2 + 1] * wOut;
    }

    olaOutRead_ = 0;
    olaOutAvail_ = kHop;
    readCursor_ += static_cast<double>(kHop) * static_cast<double>(speed);
    return true;
}

size_t TempoStretcher::renderVarispeed(
    float* outStereo,
    size_t outFrames,
    double speed,
    bool sourceEnded,
    PullFramesFn pullFn,
    void* pullCtx) {
    wsolaPrimed_ = false;
    compactSourceBuffer();

    const size_t needed = static_cast<size_t>(std::ceil(readCursor_ + static_cast<double>(outFrames) * speed)) + 4;
    pullIntoBuffer(needed, pullFn, pullCtx);
    if (srcFramesAvail_ == 0) {
        return 0;
    }

    updateVarispeedLp(speed);
    if (lpFilteredUpTo_ < srcFramesAvail_) {
        applyVarispeedLp(srcBuf_.data() + lpFilteredUpTo_ * kChannels, srcFramesAvail_ - lpFilteredUpTo_);
        lpFilteredUpTo_ = srcFramesAvail_;
    }

    size_t written = 0;
    while (written < outFrames) {
        const size_t idx0 = static_cast<size_t>(std::floor(readCursor_));
        if (idx0 >= srcFramesAvail_) {
            break;
        }
        if (idx0 + 2 >= srcFramesAvail_ && !sourceEnded && srcFramesAvail_ > 2) {
            break;
        }
        const float frac = static_cast<float>(readCursor_ - static_cast<double>(idx0));
        const size_t im1 = idx0 > 0 ? idx0 - 1 : 0;
        const size_t i1 = std::min(idx0 + 1, srcFramesAvail_ - 1);
        const size_t i2 = std::min(idx0 + 2, srcFramesAvail_ - 1);

        outStereo[written * 2] = catmullRom(
            srcBuf_[im1 * 2], srcBuf_[idx0 * 2], srcBuf_[i1 * 2], srcBuf_[i2 * 2], frac);
        outStereo[written * 2 + 1] = catmullRom(
            srcBuf_[im1 * 2 + 1], srcBuf_[idx0 * 2 + 1], srcBuf_[i1 * 2 + 1], srcBuf_[i2 * 2 + 1], frac);
        readCursor_ += speed;
        ++written;
    }
    return written;
}

size_t TempoStretcher::render(
    float* outStereo,
    size_t outFrames,
    float speed,
    bool preservePitch,
    bool sourceEnded,
    PullFramesFn pullFn,
    void* pullCtx) {
    if (outFrames == 0 || !outStereo || !pullFn) {
        return 0;
    }
    const float clampedSpeed = std::clamp(speed, 0.50f, 1.50f);
    const bool unity = std::abs(clampedSpeed - 1.0f) < 0.002f;

    size_t written = 0;
    // Drain any buffered OLA frames first so mode transitions stay sample-continuous
    while (written < outFrames && olaOutRead_ < olaOutAvail_) {
        outStereo[written * 2] = olaOut_[olaOutRead_ * 2];
        outStereo[written * 2 + 1] = olaOut_[olaOutRead_ * 2 + 1];
        ++olaOutRead_;
        ++written;
    }
    if (olaOutRead_ >= olaOutAvail_) {
        olaOutRead_ = olaOutAvail_ = 0;
    }
    if (written >= outFrames) {
        updateQueuedSourceFrames(static_cast<double>(clampedSpeed));
        return written;
    }

    if (unity) {
        wsolaPrimed_ = false;
        while (written < outFrames) {
            const size_t pos = static_cast<size_t>(std::max(0.0, std::floor(readCursor_)));
            if (pos >= srcFramesAvail_) {
                break;
            }
            outStereo[written * 2] = srcBuf_[pos * 2];
            outStereo[written * 2 + 1] = srcBuf_[pos * 2 + 1];
            readCursor_ += 1.0;
            ++written;
        }
        if (static_cast<size_t>(std::max(0.0, std::floor(readCursor_))) >= srcFramesAvail_) {
            srcFramesAvail_ = 0;
            readCursor_ = 0.0;
            lpFilteredUpTo_ = 0;
        }
        if (written < outFrames) {
            written += pullFn(pullCtx, outStereo + written * kChannels, outFrames - written);
        }
        updateQueuedSourceFrames(1.0);
        return written;
    }

    if (!preservePitch) {
        const size_t total = written + renderVarispeed(
            outStereo + written * kChannels,
            outFrames - written,
            static_cast<double>(clampedSpeed),
            sourceEnded,
            pullFn,
            pullCtx);
        updateQueuedSourceFrames(static_cast<double>(clampedSpeed));
        return total;
    }

    // Pitch-preserving WSOLA path
    while (written < outFrames) {
        compactSourceBuffer();
        const size_t needAhead = static_cast<size_t>(std::ceil(readCursor_)) + kWindowSize + kSeekRadius + 8;
        pullIntoBuffer(needAhead, pullFn, pullCtx);

        if (!synthesizeWsolaHop(clampedSpeed, sourceEnded)) {
            break;
        }
        while (written < outFrames && olaOutRead_ < olaOutAvail_) {
            outStereo[written * 2] = olaOut_[olaOutRead_ * 2];
            outStereo[written * 2 + 1] = olaOut_[olaOutRead_ * 2 + 1];
            ++olaOutRead_;
            ++written;
        }
        if (olaOutRead_ >= olaOutAvail_) {
            olaOutRead_ = olaOutAvail_ = 0;
        }
    }
    updateQueuedSourceFrames(static_cast<double>(clampedSpeed));
    return written;
}

}  // namespace our::audio
