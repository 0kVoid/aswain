#include "audio/AudioEngine.hpp"

#include <miniaudio.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace our::audio {

namespace {

std::string bytesToHex(const ma_device_id& id) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(sizeof(ma_device_id) * 2);
    const auto* raw = reinterpret_cast<const uint8_t*>(&id);
    for (size_t i = 0; i < sizeof(ma_device_id); ++i) {
        out.push_back(kHex[(raw[i] >> 4) & 0xF]);
        out.push_back(kHex[raw[i] & 0xF]);
    }
    return out;
}

bool hexToDeviceId(const std::string& hex, ma_device_id& outId) {
    if (hex.size() != sizeof(ma_device_id) * 2) {
        return false;
    }
    auto* raw = reinterpret_cast<uint8_t*>(&outId);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    for (size_t i = 0; i < sizeof(ma_device_id); ++i) {
        const int hi = nibble(hex[i * 2]);
        const int lo = nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        raw[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

void maNotificationBridge(const ma_device_notification* pNotification) {
    if (!pNotification || !pNotification->pDevice) {
        return;
    }
    if (pNotification->type == ma_device_notification_type_stopped ||
        pNotification->type == ma_device_notification_type_rerouted) {
        auto* engine = static_cast<AudioEngine*>(pNotification->pDevice->pUserData);
        if (engine) {
            // Re-open default/target device safely outside audio thread
            // Flagged for next progress/control tick on main/controller thread
        }
    }
}

}  // namespace

AudioEngine::AudioEngine(soundcloud::HttpClient& http)
    : http_(http), decks_{Deck(http), Deck(http)} {
    context_ = std::make_unique<ma_context>();
    if (ma_context_init(nullptr, 0, nullptr, context_.get()) != MA_SUCCESS) {
        context_.reset();
    }
}

AudioEngine::~AudioEngine() {
    stop();
    std::scoped_lock lock(deviceMutex_);
    closeDeviceLocked();
    if (context_) {
        ma_context_uninit(context_.get());
        context_.reset();
    }
}

void AudioEngine::setOnTrackEnded(EndedCallback cb) {
    std::scoped_lock lock(cbMutex_);
    onEnded_ = std::move(cb);
}

void AudioEngine::setOnCrossfadeNeeded(CrossfadeNeededCallback cb) {
    std::scoped_lock lock(cbMutex_);
    onCrossfadeNeeded_ = std::move(cb);
}

std::vector<AudioDeviceInfo> AudioEngine::enumerateDevices() const {
    std::vector<AudioDeviceInfo> list;
    list.push_back(AudioDeviceInfo{"", "System default", true});

    if (!context_) {
        return list;
    }
    ma_device_info* playbackInfos = nullptr;
    ma_uint32 playbackCount = 0;
    if (ma_context_get_devices(context_.get(), &playbackInfos, &playbackCount, nullptr, nullptr) == MA_SUCCESS) {
        for (ma_uint32 i = 0; i < playbackCount; ++i) {
            AudioDeviceInfo info;
            info.id = bytesToHex(playbackInfos[i].id);
            info.name = playbackInfos[i].name;
            info.isDefault = playbackInfos[i].isDefault != 0;
            list.push_back(std::move(info));
        }
    }
    return list;
}

bool AudioEngine::setOutputDevice(const std::string& deviceId) {
    std::scoped_lock lock(deviceMutex_);
    selectedDeviceId_ = deviceId;
    if (device_) {
        PlaybackState st = PlaybackState::Idle;
        {
            std::scoped_lock mixLock(mixMutex_);
            if (activeDeck_ == 0 || activeDeck_ == 1) {
                st = decks_[activeDeck_].decoder.state();
            }
        }
        const bool wasPlaying = !userPaused_.load() &&
                                (st == PlaybackState::Playing ||
                                 st == PlaybackState::Buffering);
        closeDeviceLocked();
        if (wasPlaying) {
            return openDeviceLocked(selectedDeviceId_);
        }
    }
    return true;
}

std::string AudioEngine::currentDeviceId() const {
    std::scoped_lock lock(deviceMutex_);
    return selectedDeviceId_;
}

bool AudioEngine::openDeviceLocked(const std::string& deviceId) {
    closeDeviceLocked();

    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = StreamDecoder::kOutputChannels;
    cfg.sampleRate = StreamDecoder::kOutputSampleRate;
    cfg.dataCallback = [](ma_device* dev, void* out, const void* in, ma_uint32 count) {
        AudioEngine::dataCallback(dev, out, in, count);
    };
    cfg.notificationCallback = [](const ma_device_notification* notif) {
        if (notif && (notif->type == ma_device_notification_type_stopped ||
                      notif->type == ma_device_notification_type_rerouted)) {
            if (notif->pDevice && notif->pDevice->pUserData) {
                static_cast<AudioEngine*>(notif->pDevice->pUserData)->handleDeviceStopped();
            }
        }
    };
    cfg.pUserData = this;

    ma_device_id parsedId{};
    if (!deviceId.empty() && hexToDeviceId(deviceId, parsedId)) {
        cfg.playback.pDeviceID = &parsedId;
    }

    device_ = std::make_unique<ma_device>();
    if (ma_device_init(context_ ? context_.get() : nullptr, &cfg, device_.get()) != MA_SUCCESS) {
        // Fallback to system default device if chosen device disappeared
        cfg.playback.pDeviceID = nullptr;
        if (ma_device_init(context_ ? context_.get() : nullptr, &cfg, device_.get()) != MA_SUCCESS) {
            device_.reset();
            deviceReady_.store(false);
            return false;
        }
    }
    if (ma_device_start(device_.get()) != MA_SUCCESS) {
        ma_device_uninit(device_.get());
        device_.reset();
        deviceBufferFrames_.store(0, std::memory_order_relaxed);
        deviceReady_.store(false);
        return false;
    }
    const ma_uint32 pFrames = device_->playback.internalPeriodSizeInFrames;
    const ma_uint32 periods = std::max<ma_uint32>(1, device_->playback.internalPeriods);
    deviceBufferFrames_.store(static_cast<uint32_t>(pFrames) * static_cast<uint32_t>(periods), std::memory_order_relaxed);
    deviceReady_.store(true);
    deviceRestartNeeded_.store(false);
    return true;
}

void AudioEngine::closeDeviceLocked() {
    deviceReady_.store(false);
    deviceBufferFrames_.store(0, std::memory_order_relaxed);
    if (device_) {
        ma_device_uninit(device_.get());
        device_.reset();
    }
}

void AudioEngine::handleDeviceStopped() {
    if (!userPaused_.load()) {
        deviceRestartNeeded_.store(true);
    }
}

void AudioEngine::ensureDeviceRunningLocked() {
    if (!deviceReady_.load() || deviceRestartNeeded_.load()) {
        openDeviceLocked(selectedDeviceId_);
    } else if (device_ && !ma_device_is_started(device_.get())) {
        if (ma_device_start(device_.get()) != MA_SUCCESS) {
            openDeviceLocked(selectedDeviceId_);
        }
    }
}

void AudioEngine::play(
    const soundcloud::ResolvedStream& stream,
    double durationSec,
    StreamRefreshCallback refreshCb) {
    userPaused_.store(false);
    djMode_.store(false, std::memory_order_release);
    for (auto& ch : djChannels_) {
        ch.loaded.store(false, std::memory_order_relaxed);
        ch.playing.store(false, std::memory_order_relaxed);
    }
    {
        std::scoped_lock mixLock(mixMutex_);
        activeDeck_ = -1;
        fadingDeck_ = -1;
        fadeSamplesTotal_ = 0;
        fadeSamplesDone_ = 0;
        pendingStopDeck_.store(-1, std::memory_order_release);
    }

    decks_[0].decoder.stop();
    decks_[1].decoder.stop();
    decks_[0].resetResampler();
    decks_[1].resetResampler();
    decks_[0].endNotified.store(false);
    decks_[0].crossfadeNotified.store(false);
    decks_[1].endNotified.store(false);
    decks_[1].crossfadeNotified.store(false);

    dsp_.resetState();
    decks_[0].decoder.start(stream, durationSec, std::move(refreshCb));
    {
        std::scoped_lock mixLock(mixMutex_);
        activeDeck_ = 0;
    }

    std::scoped_lock lock(deviceMutex_);
    ensureDeviceRunningLocked();
}

void AudioEngine::crossfadeTo(
    const soundcloud::ResolvedStream& stream,
    double durationSec,
    StreamRefreshCallback refreshCb) {
    const int cfSec = std::clamp(crossfadeSeconds_.load(), 0, 8);
    int curActive = -1;
    int nextIdx = 0;
    {
        std::scoped_lock mixLock(mixMutex_);
        curActive = activeDeck_;
        if (curActive < 0 || cfSec <= 0) {
            curActive = -1;
        } else {
            nextIdx = 1 - curActive;
            if (fadingDeck_ == nextIdx) {
                fadingDeck_ = -1;
            }
            if (pendingStopDeck_.load() == nextIdx) {
                pendingStopDeck_.store(-1, std::memory_order_release);
            }
        }
    }

    if (curActive < 0) {
        play(stream, durationSec, std::move(refreshCb));
        return;
    }

    decks_[nextIdx].decoder.stop();
    decks_[nextIdx].resetResampler();
    decks_[nextIdx].endNotified.store(false);
    decks_[nextIdx].crossfadeNotified.store(false);
    decks_[nextIdx].decoder.start(stream, durationSec, std::move(refreshCb));

    {
        std::scoped_lock mixLock(mixMutex_);
        if (activeDeck_ == curActive) {
            fadingDeck_ = curActive;
            activeDeck_ = nextIdx;
            fadeSamplesTotal_ = static_cast<size_t>(cfSec) * StreamDecoder::kOutputSampleRate;
            fadeSamplesDone_ = 0;
        } else {
            activeDeck_ = nextIdx;
            fadingDeck_ = -1;
            fadeSamplesTotal_ = 0;
            fadeSamplesDone_ = 0;
        }
    }

    userPaused_.store(false);
    std::scoped_lock lock(deviceMutex_);
    ensureDeviceRunningLocked();
}

void AudioEngine::pause() {
    userPaused_.store(true);
    std::scoped_lock lock(deviceMutex_);
    if (device_ && ma_device_is_started(device_.get())) {
        ma_device_stop(device_.get());
    }
}

void AudioEngine::resume() {
    userPaused_.store(false);
    std::scoped_lock lock(deviceMutex_);
    if (!device_) {
        openDeviceLocked(selectedDeviceId_);
    } else if (!ma_device_is_started(device_.get())) {
        if (ma_device_start(device_.get()) != MA_SUCCESS) {
            openDeviceLocked(selectedDeviceId_);
        }
    }
}

void AudioEngine::stop() {
    userPaused_.store(false);
    djMode_.store(false, std::memory_order_release);
    for (auto& ch : djChannels_) {
        ch.loaded.store(false, std::memory_order_relaxed);
        ch.playing.store(false, std::memory_order_relaxed);
    }
    {
        std::scoped_lock mixLock(mixMutex_);
        activeDeck_ = -1;
        fadingDeck_ = -1;
        fadeSamplesTotal_ = 0;
        fadeSamplesDone_ = 0;
        pendingStopDeck_.store(-1, std::memory_order_release);
    }
    decks_[0].decoder.stop();
    decks_[1].decoder.stop();
    decks_[0].resetResampler();
    decks_[1].resetResampler();
    dsp_.resetSpectrum();
    std::scoped_lock lock(deviceMutex_);
    closeDeviceLocked();
}

void AudioEngine::seek(double seconds) {
    int aIdx = -1;
    {
        std::scoped_lock mixLock(mixMutex_);
        aIdx = activeDeck_;
        if (fadingDeck_ >= 0) {
            pendingStopDeck_.store(fadingDeck_, std::memory_order_release);
            fadingDeck_ = -1;
            fadeSamplesTotal_ = 0;
            fadeSamplesDone_ = 0;
        }
    }
    if (aIdx == 0 || aIdx == 1) {
        decks_[aIdx].endNotified.store(false);
        decks_[aIdx].crossfadeNotified.store(false);
        decks_[aIdx].flushResampler.store(true, std::memory_order_release);
        decks_[aIdx].decoder.seek(seconds);
    }
}

void AudioEngine::setVolume(float volume) {
    volume_.store(std::clamp(volume, 0.0f, 1.0f));
}

float AudioEngine::volume() const {
    return volume_.load();
}

void AudioEngine::setMuted(bool muted) {
    muted_.store(muted);
}

bool AudioEngine::muted() const {
    return muted_.load();
}

void AudioEngine::setBoostPercent(int percent) {
    dsp_.setBoostPercent(percent);
}

int AudioEngine::boostPercent() const {
    return dsp_.boostPercent();
}

void AudioEngine::setEqPreset(EqPreset preset) {
    dsp_.setPreset(preset);
}

EqPreset AudioEngine::eqPreset() const {
    return dsp_.preset();
}

void AudioEngine::setEqBandsDb(const std::array<float, AudioDsp::kNumBands>& bandsDb, bool markCustom) {
    dsp_.setBandsDb(bandsDb, markCustom);
}

std::array<float, AudioDsp::kNumBands> AudioEngine::eqBandsDb() const {
    return dsp_.bandsDb();
}

void AudioEngine::setPlaybackSpeed(float speed) {
    const float clamped = std::isfinite(speed) ? std::clamp(speed, 0.50f, 1.50f) : 1.0f;
    playbackSpeed_.store(clamped);
}

float AudioEngine::playbackSpeed() const {
    return playbackSpeed_.load();
}

void AudioEngine::setPreservePitch(bool preserve) {
    preservePitch_.store(preserve);
}

bool AudioEngine::preservePitch() const {
    return preservePitch_.load();
}

void AudioEngine::setReverbPercent(int percent) {
    dsp_.setReverbPercent(percent);
}

int AudioEngine::reverbPercent() const {
    return dsp_.reverbPercent();
}

void AudioEngine::setNormalizeVolume(bool enabled) {
    dsp_.setNormalizeEnabled(enabled);
}

bool AudioEngine::normalizeVolume() const {
    return dsp_.normalizeEnabled();
}

void AudioEngine::setCrossfadeSeconds(int seconds) {
    crossfadeSeconds_.store(std::clamp(seconds, 0, 8));
}

int AudioEngine::crossfadeSeconds() const {
    return crossfadeSeconds_.load();
}

std::array<float, AudioDsp::kSpectrumBins> AudioEngine::spectrumBands() {
    std::array<float, AudioDsp::kSpectrumBins> bars{};
    dsp_.computeSpectrum(bars);
    return bars;
}

size_t AudioEngine::readDeckResampled(Deck& deck, float* out, size_t frameCount, float speed, bool preservePitch) {
    if (frameCount == 0 || !out) {
        return 0;
    }
    if (deck.flushResampler.exchange(false, std::memory_order_acquire)) {
        deck.stretcher.reset();
    }
    const bool deckEnded = (deck.decoder.state() == PlaybackState::Ended);
    auto pull = [](void* ctx, float* dst, size_t maxFrames) -> size_t {
        return static_cast<StreamDecoder*>(ctx)->readFrames(dst, maxFrames);
    };
    return deck.stretcher.render(out, frameCount, speed, preservePitch, deckEnded, pull, &deck.decoder);
}

PlaybackProgress AudioEngine::progress() {
    if (djMode_.load(std::memory_order_acquire)) {
        return PlaybackProgress{};
    }
    const int stopIdx = pendingStopDeck_.exchange(-1, std::memory_order_acq_rel);
    if (stopIdx == 0 || stopIdx == 1) {
        bool safeToStop = false;
        {
            std::scoped_lock mixLock(mixMutex_);
            safeToStop = (stopIdx != activeDeck_ && stopIdx != fadingDeck_);
        }
        if (safeToStop) {
            decks_[stopIdx].decoder.stop();
            decks_[stopIdx].resetResampler();
        }
    }

    int aIdx = -1;
    int fIdx = -1;
    {
        std::scoped_lock mixLock(mixMutex_);
        aIdx = activeDeck_;
        fIdx = fadingDeck_;
    }

    if (aIdx != 0 && aIdx != 1) {
        return PlaybackProgress{};
    }

    if (deviceRestartNeeded_.exchange(false) && !userPaused_.load()) {
        const auto decState = decks_[aIdx].decoder.state();
        if (decState == PlaybackState::Playing || decState == PlaybackState::Buffering) {
            std::scoped_lock lock(deviceMutex_);
            openDeviceLocked(selectedDeviceId_);
        }
    }

    PlaybackProgress p;
    p.state = decks_[aIdx].decoder.state();
    if (userPaused_.load() && (p.state == PlaybackState::Playing || p.state == PlaybackState::Buffering)) {
        p.state = PlaybackState::Paused;
    }
    double posSec = decks_[aIdx].decoder.positionSec();
    const double durSec = decks_[aIdx].decoder.durationSec();
    if (posSec > 0.02) {
        const double sr = static_cast<double>(StreamDecoder::kOutputSampleRate);
        const double stretcherLead = decks_[aIdx].stretcher.queuedSourceFrames() / sr;
        double deviceLead = 0.0;
        if (p.state == PlaybackState::Playing && !userPaused_.load()) {
            const double sp = std::clamp(static_cast<double>(playbackSpeed_.load(std::memory_order_relaxed)), 0.50, 1.50);
            const uint32_t hwFrames = deviceBufferFrames_.load(std::memory_order_relaxed);
            // Windows WASAPI shared-mode engine mixer + hardware DMA add ~75ms downstream buffer beyond period frames
            constexpr double kSharedWasapiExtraFrames = 3308.0;
            deviceLead = ((static_cast<double>(hwFrames) + kSharedWasapiExtraFrames) * sp) / sr;
        }
        posSec = std::max(0.0, posSec - stretcherLead - deviceLead);
        if (durSec > 0.0) {
            posSec = std::min(posSec, durSec);
        }
    }
    p.positionSec = posSec;
    p.durationSec = durSec;
    p.bufferedSec = decks_[aIdx].decoder.bufferedSec();
    p.errorMessage = decks_[aIdx].decoder.errorMessage();

    const int cfSec = crossfadeSeconds_.load();
    if (cfSec > 0 && fIdx < 0 && p.state == PlaybackState::Playing && !userPaused_.load()) {
        const double sp = std::max(0.50, static_cast<double>(playbackSpeed_.load()));
        const double remainingWall = (p.durationSec - p.positionSec) / sp;
        if (p.durationSec > static_cast<double>(cfSec) * 2.2 * sp &&
            remainingWall > 0.20 &&
            remainingWall <= static_cast<double>(cfSec) + 0.35 &&
            !decks_[aIdx].crossfadeNotified.exchange(true)) {
            CrossfadeNeededCallback cfCb;
            {
                std::scoped_lock lock(cbMutex_);
                cfCb = onCrossfadeNeeded_;
            }
            if (cfCb) {
                cfCb();
            }
        }
    }

    if (p.state == PlaybackState::Ended && !decks_[aIdx].endNotified.exchange(true)) {
        EndedCallback cb;
        {
            std::scoped_lock lock(cbMutex_);
            cb = onEnded_;
        }
        if (cb) {
            cb();
        }
    }
    return p;
}

void AudioEngine::dataCallback(ma_device* pDevice, void* pOutput, const void* /*pInput*/, uint32_t frameCount) {
    auto* engine = static_cast<AudioEngine*>(pDevice->pUserData);
    auto* out = static_cast<float*>(pOutput);
    const size_t totalSamples = static_cast<size_t>(frameCount) * StreamDecoder::kOutputChannels;

    if (!engine || (!engine->djMode_.load(std::memory_order_acquire) && engine->userPaused_.load(std::memory_order_relaxed))) {
        std::memset(out, 0, totalSamples * sizeof(float));
        return;
    }

    if (engine->djMode_.load(std::memory_order_acquire)) {
        const float vol = engine->muted_.load(std::memory_order_relaxed)
                              ? 0.0f
                              : engine->volume_.load(std::memory_order_relaxed);
        const float effectiveGain = vol * vol;
        const float cf = std::clamp(engine->djCrossfader_.load(std::memory_order_relaxed), 0.0f, 1.0f);
        const bool sharpCut = engine->djSharpCut_.load(std::memory_order_relaxed);
        constexpr float kHalfPi = 1.57079632679f;
        const float cfGainA = sharpCut
            ? (cf <= 0.88f ? 1.0f : std::max(0.0f, (1.0f - cf) / 0.12f))
            : std::cos(cf * kHalfPi);
        const float cfGainB = sharpCut
            ? (cf >= 0.12f ? 1.0f : std::max(0.0f, cf / 0.12f))
            : std::sin(cf * kHalfPi);

        constexpr size_t kChunkFrames = 1024;
        float bufA[kChunkFrames * 2];
        float bufB[kChunkFrames * 2];

        size_t offsetFrames = 0;
        while (offsetFrames < frameCount) {
            const size_t chunk = std::min(kChunkFrames, static_cast<size_t>(frameCount) - offsetFrames);
            float* outChunk = out + offsetFrames * 2;
            std::memset(outChunk, 0, chunk * 2 * sizeof(float));

            auto renderDeck = [&](int idx, float* buf, float cfGain) {
                auto& ch = engine->djChannels_[idx];
                if (!ch.loaded.load(std::memory_order_relaxed) || !ch.playing.load(std::memory_order_relaxed)) {
                    const float prevP = ch.meterPeak.load(std::memory_order_relaxed);
                    ch.meterPeak.store(prevP * 0.85f, std::memory_order_relaxed);
                    return size_t{0};
                }
                const float spd = std::clamp(
                    ch.tempoRatio.load(std::memory_order_relaxed) * ch.nudgeRatio.load(std::memory_order_relaxed),
                    0.45f, 1.65f);
                const bool keepPitch = ch.preservePitch.load(std::memory_order_relaxed);
                const size_t got = readDeckResampled(engine->decks_[idx], buf, chunk, spd, keepPitch);
                if (got > 0) {
                    const float chGain = ch.trim.load(std::memory_order_relaxed) *
                                         ch.fader.load(std::memory_order_relaxed) * cfGain;
                    processDjChannelStereo(ch, buf, got, chGain);
                } else if (engine->decks_[idx].decoder.state() == PlaybackState::Ended) {
                    ch.playing.store(false, std::memory_order_relaxed);
                }
                return got;
            };

            const size_t gotA = renderDeck(0, bufA, cfGainA);
            const size_t gotB = renderDeck(1, bufB, cfGainB);
            const size_t mixFrames = std::max(gotA, gotB);
            for (size_t i = 0; i < mixFrames; ++i) {
                const float l = (i < gotA ? bufA[i * 2] : 0.0f) + (i < gotB ? bufB[i * 2] : 0.0f);
                const float r = (i < gotA ? bufA[i * 2 + 1] : 0.0f) + (i < gotB ? bufB[i * 2 + 1] : 0.0f);
                outChunk[i * 2] = l;
                outChunk[i * 2 + 1] = r;
            }
            engine->dsp_.processStereo(outChunk, chunk, effectiveGain);
            offsetFrames += chunk;
        }
        return;
    }

    std::unique_lock mixLock(engine->mixMutex_, std::try_to_lock);
    if (!mixLock.owns_lock() || (engine->activeDeck_ != 0 && engine->activeDeck_ != 1)) {
        std::memset(out, 0, totalSamples * sizeof(float));
        return;
    }

    const float vol = engine->muted_.load(std::memory_order_relaxed)
                          ? 0.0f
                          : engine->volume_.load(std::memory_order_relaxed);
    // Smooth perceptual volume curve (power law) + DSP EQ, Reverb, Normalization & Boost
    const float effectiveGain = vol * vol;
    const float speed = engine->playbackSpeed_.load(std::memory_order_relaxed);
    const bool keepPitch = engine->preservePitch_.load(std::memory_order_relaxed);

    constexpr size_t kChunkFrames = 1024;
    float bufA[kChunkFrames * 2];
    float bufB[kChunkFrames * 2];
    constexpr float kHalfPi = 1.57079632679f;

    size_t offsetFrames = 0;
    while (offsetFrames < frameCount) {
        const size_t chunk = std::min(kChunkFrames, static_cast<size_t>(frameCount) - offsetFrames);
        float* outChunk = out + offsetFrames * 2;
        const int aIdx = engine->activeDeck_;
        const int fIdx = engine->fadingDeck_;

        if (fIdx < 0 || fIdx == aIdx) {
            const size_t gotA = readDeckResampled(engine->decks_[aIdx], outChunk, chunk, speed, keepPitch);
            if (gotA > 0) {
                engine->dsp_.processStereo(outChunk, gotA, effectiveGain);
            }
            if (gotA < chunk) {
                std::memset(outChunk + gotA * 2, 0, (chunk - gotA) * 2 * sizeof(float));
            }
        } else {
            const size_t gotA = readDeckResampled(engine->decks_[aIdx], bufA, chunk, speed, keepPitch);
            const size_t gotB = readDeckResampled(engine->decks_[fIdx], bufB, chunk, speed, keepPitch);

            if (gotA == 0 && gotB > 0) {
                // Incoming deck still buffering: keep outgoing playing cleanly without advancing fade
                const float tHold = (engine->fadeSamplesTotal_ > 0)
                                        ? std::min(1.0f, static_cast<float>(engine->fadeSamplesDone_) /
                                                             static_cast<float>(engine->fadeSamplesTotal_))
                                        : 0.0f;
                const float gainOutHold = std::cos(tHold * kHalfPi);
                for (size_t i = 0; i < gotB; ++i) {
                    outChunk[i * 2] = bufB[i * 2] * gainOutHold;
                    outChunk[i * 2 + 1] = bufB[i * 2 + 1] * gainOutHold;
                }
                engine->dsp_.processStereo(outChunk, gotB, effectiveGain);
                if (gotB < chunk) {
                    std::memset(outChunk + gotB * 2, 0, (chunk - gotB) * 2 * sizeof(float));
                }
            } else {
                const size_t mixFrames = std::max(gotA, gotB);
                for (size_t i = 0; i < mixFrames; ++i) {
                    const float t = (engine->fadeSamplesTotal_ > 0)
                                        ? std::min(1.0f, static_cast<float>(engine->fadeSamplesDone_) /
                                                             static_cast<float>(engine->fadeSamplesTotal_))
                                        : 1.0f;
                    const float gainIn = std::sin(t * kHalfPi);
                    const float gainOut = std::cos(t * kHalfPi);
                    const float lA = (i < gotA) ? bufA[i * 2] : 0.0f;
                    const float rA = (i < gotA) ? bufA[i * 2 + 1] : 0.0f;
                    const float lB = (i < gotB) ? bufB[i * 2] : 0.0f;
                    const float rB = (i < gotB) ? bufB[i * 2 + 1] : 0.0f;
                    outChunk[i * 2] = lA * gainIn + lB * gainOut;
                    outChunk[i * 2 + 1] = rA * gainIn + rB * gainOut;
                    if (engine->fadeSamplesDone_ < engine->fadeSamplesTotal_) {
                        ++engine->fadeSamplesDone_;
                    }
                }
                if (mixFrames > 0) {
                    engine->dsp_.processStereo(outChunk, mixFrames, effectiveGain);
                }
                if (mixFrames < chunk) {
                    std::memset(outChunk + mixFrames * 2, 0, (chunk - mixFrames) * 2 * sizeof(float));
                }
                if (engine->fadeSamplesDone_ >= engine->fadeSamplesTotal_ ||
                    (gotB == 0 && engine->decks_[fIdx].decoder.state() == PlaybackState::Ended)) {
                    engine->pendingStopDeck_.store(fIdx, std::memory_order_release);
                    engine->fadingDeck_ = -1;
                }
            }
        }

        offsetFrames += chunk;
    }
}

namespace {
constexpr double kDjPi = 3.14159265358979323846;

void makeDjLowShelf(double fs, double freq, double gainDb, double q, double& b0, double& b1, double& b2, double& a1, double& a2) {
    const double A = std::pow(10.0, gainDb / 40.0);
    const double w0 = 2.0 * kDjPi * freq / fs;
    const double c = std::cos(w0);
    const double s = std::sin(w0);
    const double alpha = s / (2.0 * q);
    const double twoSqrtAAlpha = 2.0 * std::sqrt(A) * alpha;
    const double a0 = (A + 1.0) + (A - 1.0) * c + twoSqrtAAlpha;
    b0 = (A * ((A + 1.0) - (A - 1.0) * c + twoSqrtAAlpha)) / a0;
    b1 = (2.0 * A * ((A - 1.0) - (A + 1.0) * c)) / a0;
    b2 = (A * ((A + 1.0) - (A - 1.0) * c - twoSqrtAAlpha)) / a0;
    a1 = (-2.0 * ((A - 1.0) + (A + 1.0) * c)) / a0;
    a2 = ((A + 1.0) + (A - 1.0) * c - twoSqrtAAlpha) / a0;
}

void makeDjHighShelf(double fs, double freq, double gainDb, double q, double& b0, double& b1, double& b2, double& a1, double& a2) {
    const double A = std::pow(10.0, gainDb / 40.0);
    const double w0 = 2.0 * kDjPi * freq / fs;
    const double c = std::cos(w0);
    const double s = std::sin(w0);
    const double alpha = s / (2.0 * q);
    const double twoSqrtAAlpha = 2.0 * std::sqrt(A) * alpha;
    const double a0 = (A + 1.0) - (A - 1.0) * c + twoSqrtAAlpha;
    b0 = (A * ((A + 1.0) + (A - 1.0) * c + twoSqrtAAlpha)) / a0;
    b1 = (-2.0 * A * ((A - 1.0) + (A + 1.0) * c)) / a0;
    b2 = (A * ((A + 1.0) + (A - 1.0) * c - twoSqrtAAlpha)) / a0;
    a1 = (2.0 * ((A - 1.0) - (A + 1.0) * c)) / a0;
    a2 = ((A + 1.0) - (A - 1.0) * c - twoSqrtAAlpha) / a0;
}

void makeDjPeaking(double fs, double freq, double gainDb, double q, double& b0, double& b1, double& b2, double& a1, double& a2) {
    const double A = std::pow(10.0, gainDb / 40.0);
    const double w0 = 2.0 * kDjPi * freq / fs;
    const double c = std::cos(w0);
    const double s = std::sin(w0);
    const double alpha = s / (2.0 * q);
    const double a0 = 1.0 + alpha / A;
    b0 = (1.0 + alpha * A) / a0;
    b1 = (-2.0 * c) / a0;
    b2 = (1.0 - alpha * A) / a0;
    a1 = (-2.0 * c) / a0;
    a2 = (1.0 - alpha / A) / a0;
}

void makeDjLowPass(double fs, double freq, double q, double& b0, double& b1, double& b2, double& a1, double& a2) {
    const double w0 = 2.0 * kDjPi * std::clamp(freq, 80.0, 20000.0) / fs;
    const double c = std::cos(w0);
    const double s = std::sin(w0);
    const double alpha = s / (2.0 * q);
    const double a0 = 1.0 + alpha;
    b0 = ((1.0 - c) * 0.5) / a0;
    b1 = (1.0 - c) / a0;
    b2 = b0;
    a1 = (-2.0 * c) / a0;
    a2 = (1.0 - alpha) / a0;
}

void makeDjHighPass(double fs, double freq, double q, double& b0, double& b1, double& b2, double& a1, double& a2) {
    const double w0 = 2.0 * kDjPi * std::clamp(freq, 25.0, 12000.0) / fs;
    const double c = std::cos(w0);
    const double s = std::sin(w0);
    const double alpha = s / (2.0 * q);
    const double a0 = 1.0 + alpha;
    b0 = ((1.0 + c) * 0.5) / a0;
    b1 = (-(1.0 + c)) / a0;
    b2 = b0;
    a1 = (-2.0 * c) / a0;
    a2 = (1.0 - alpha) / a0;
}
}  // namespace

void AudioEngine::updateDjChannelCoeffsLocked(DjChannelDsp& ch) {
    constexpr double fs = static_cast<double>(StreamDecoder::kOutputSampleRate);
    const float lo = ch.lowDb.load(std::memory_order_relaxed);
    const float md = ch.midDb.load(std::memory_order_relaxed);
    const float hi = ch.highDb.load(std::memory_order_relaxed);
    const float flt = ch.filterNorm.load(std::memory_order_relaxed);

    ch.lastLow = lo;
    ch.lastMid = md;
    ch.lastHigh = hi;
    ch.lastFilt = flt;
    ch.bypassEq = (std::abs(lo) < 0.05f && std::abs(md) < 0.05f && std::abs(hi) < 0.05f);

    if (!ch.bypassEq) {
        const float clampedLo = std::clamp(lo, -28.0f, 6.0f);
        const float clampedMd = std::clamp(md, -28.0f, 6.0f);
        const float clampedHi = std::clamp(hi, -28.0f, 6.0f);
        makeDjLowShelf(fs, 240.0, clampedLo, 0.707, ch.eqLow.b0, ch.eqLow.b1, ch.eqLow.b2, ch.eqLow.a1, ch.eqLow.a2);
        makeDjPeaking(fs, 1050.0, clampedMd, 0.78, ch.eqMid.b0, ch.eqMid.b1, ch.eqMid.b2, ch.eqMid.a1, ch.eqMid.a2);
        makeDjHighShelf(fs, 4200.0, clampedHi, 0.707, ch.eqHigh.b0, ch.eqHigh.b1, ch.eqHigh.b2, ch.eqHigh.a1, ch.eqHigh.a2);
    }

    // Below -28 dB (down to -36 dB) fades cleanly into full kill; if all 3 killed -> silence!
    ch.killGainLow = (lo <= -28.0f) ? std::clamp((lo + 36.0f) / 8.0f, 0.0f, 1.0f) : 1.0f;
    ch.killGainMid = (md <= -28.0f) ? std::clamp((md + 36.0f) / 8.0f, 0.0f, 1.0f) : 1.0f;
    ch.killGainHigh = (hi <= -28.0f) ? std::clamp((hi + 36.0f) / 8.0f, 0.0f, 1.0f) : 1.0f;

    ch.bypassFilter = (std::abs(flt) < 0.02f);
    if (!ch.bypassFilter) {
        if (flt < 0.0f) {
            // Sweeping LPF from 18000 Hz down to 130 Hz exponentially
            const double norm = std::clamp(static_cast<double>(1.0f + flt), 0.0, 1.0);
            const double freq = 130.0 * std::pow(18000.0 / 130.0, norm);
            makeDjLowPass(fs, freq, 1.55, ch.sweepFilter.b0, ch.sweepFilter.b1, ch.sweepFilter.b2, ch.sweepFilter.a1, ch.sweepFilter.a2);
        } else {
            // Sweeping HPF from 35 Hz up to 6200 Hz exponentially
            const double norm = std::clamp(static_cast<double>(flt), 0.0, 1.0);
            const double freq = 35.0 * std::pow(6200.0 / 35.0, norm);
            makeDjHighPass(fs, freq, 1.55, ch.sweepFilter.b0, ch.sweepFilter.b1, ch.sweepFilter.b2, ch.sweepFilter.a1, ch.sweepFilter.a2);
        }
    }
}

void AudioEngine::processDjChannelStereo(DjChannelDsp& ch, float* interleaved, size_t frameCount, float channelMixGain) {
    if (!interleaved || frameCount == 0) return;

    std::unique_lock lk(ch.dspMutex, std::try_to_lock);
    const bool okLock = lk.owns_lock();
    const bool useEq = okLock && !ch.bypassEq;
    const bool useFlt = okLock && !ch.bypassFilter;
    const float isolatorMasterKill = okLock ? std::max({ch.killGainLow, ch.killGainMid, ch.killGainHigh}) : 1.0f;
    const float targetGain = channelMixGain * isolatorMasterKill;

    constexpr float kSmooth = 0.004f;
    float gain = ch.smoothedGain;
    float blockPeak = 0.0f;

    for (size_t i = 0; i < frameCount; ++i) {
        double l = static_cast<double>(interleaved[i * 2]);
        double r = static_cast<double>(interleaved[i * 2 + 1]);
        if (useEq) {
            ch.eqLow.processFrame(l, r);
            ch.eqMid.processFrame(l, r);
            ch.eqHigh.processFrame(l, r);
        }
        if (useFlt) {
            ch.sweepFilter.processFrame(l, r);
        }
        gain += (targetGain - gain) * kSmooth;
        const float fl = static_cast<float>(l) * gain;
        const float fr = static_cast<float>(r) * gain;
        interleaved[i * 2] = fl;
        interleaved[i * 2 + 1] = fr;
        blockPeak = std::max(blockPeak, std::max(std::abs(fl), std::abs(fr)));
    }
    ch.smoothedGain = gain;
    const float prev = ch.meterPeak.load(std::memory_order_relaxed);
    ch.meterPeak.store(std::max(blockPeak, prev * 0.78f), std::memory_order_relaxed);
}

void AudioEngine::setDjMode(bool enabled) {
    if (enabled == djMode_.load(std::memory_order_acquire)) {
        if (enabled) {
            std::scoped_lock lock(deviceMutex_);
            ensureDeviceRunningLocked();
        }
        return;
    }
    if (enabled) {
        userPaused_.store(false);
        {
            std::scoped_lock mixLock(mixMutex_);
            activeDeck_ = -1;
            fadingDeck_ = -1;
            fadeSamplesTotal_ = 0;
            fadeSamplesDone_ = 0;
            pendingStopDeck_.store(-1, std::memory_order_release);
        }
        for (int i = 0; i < 2; ++i) {
            decks_[i].decoder.stop();
            decks_[i].resetResampler();
            djChannels_[i].loaded.store(false, std::memory_order_relaxed);
            djChannels_[i].playing.store(false, std::memory_order_relaxed);
            djChannels_[i].reset();
        }
        djMode_.store(true, std::memory_order_release);
        std::scoped_lock lock(deviceMutex_);
        ensureDeviceRunningLocked();
    } else {
        djMode_.store(false, std::memory_order_release);
        for (int i = 0; i < 2; ++i) {
            djChannels_[i].loaded.store(false, std::memory_order_relaxed);
            djChannels_[i].playing.store(false, std::memory_order_relaxed);
            decks_[i].decoder.stop();
            decks_[i].resetResampler();
        }
    }
}

bool AudioEngine::isDjMode() const {
    return djMode_.load(std::memory_order_acquire);
}

void AudioEngine::djLoadDeck(
    int deckIdx,
    const soundcloud::ResolvedStream& stream,
    double durationSec,
    StreamRefreshCallback refreshCb,
    bool autoPlay) {
    if (deckIdx != 0 && deckIdx != 1) return;
    if (!djMode_.load(std::memory_order_acquire)) {
        setDjMode(true);
    }
    djChannels_[deckIdx].playing.store(false, std::memory_order_release);
    decks_[deckIdx].decoder.stop();
    decks_[deckIdx].resetResampler();
    djChannels_[deckIdx].reset();
    djChannels_[deckIdx].cueSec.store(0.0, std::memory_order_relaxed);
    djChannels_[deckIdx].nudgeRatio.store(1.0f, std::memory_order_relaxed);
    decks_[deckIdx].decoder.start(stream, durationSec, std::move(refreshCb));
    djChannels_[deckIdx].loaded.store(true, std::memory_order_release);
    djChannels_[deckIdx].playing.store(autoPlay, std::memory_order_release);
    std::scoped_lock lock(deviceMutex_);
    ensureDeviceRunningLocked();
}

void AudioEngine::djSetDeckPlaying(int deckIdx, bool playing) {
    if (deckIdx != 0 && deckIdx != 1) return;
    if (!djChannels_[deckIdx].loaded.load(std::memory_order_relaxed)) return;
    if (playing && decks_[deckIdx].decoder.state() == PlaybackState::Ended) {
        decks_[deckIdx].flushResampler.store(true, std::memory_order_release);
        decks_[deckIdx].decoder.seek(djChannels_[deckIdx].cueSec.load(std::memory_order_relaxed));
    }
    djChannels_[deckIdx].playing.store(playing, std::memory_order_release);
    if (playing) {
        std::scoped_lock lock(deviceMutex_);
        ensureDeviceRunningLocked();
    }
}

void AudioEngine::djSeekDeck(int deckIdx, double seconds) {
    if (deckIdx != 0 && deckIdx != 1) return;
    if (!djChannels_[deckIdx].loaded.load(std::memory_order_relaxed)) return;
    decks_[deckIdx].flushResampler.store(true, std::memory_order_release);
    decks_[deckIdx].decoder.seek(std::max(0.0, seconds));
}

void AudioEngine::djSetDeckCue(int deckIdx, double cueSec) {
    if (deckIdx != 0 && deckIdx != 1) return;
    djChannels_[deckIdx].cueSec.store(std::max(0.0, cueSec), std::memory_order_relaxed);
}

void AudioEngine::djJumpCue(int deckIdx, bool playImmediately) {
    if (deckIdx != 0 && deckIdx != 1) return;
    const double cue = djChannels_[deckIdx].cueSec.load(std::memory_order_relaxed);
    djSeekDeck(deckIdx, cue);
    djChannels_[deckIdx].playing.store(playImmediately, std::memory_order_release);
}

void AudioEngine::djSetDeckTempo(int deckIdx, float tempoRatio, bool preservePitch) {
    if (deckIdx != 0 && deckIdx != 1) return;
    djChannels_[deckIdx].tempoRatio.store(std::clamp(tempoRatio, 0.50f, 1.50f), std::memory_order_relaxed);
    djChannels_[deckIdx].preservePitch.store(preservePitch, std::memory_order_relaxed);
}

void AudioEngine::djSetDeckNudge(int deckIdx, float nudgeRatio) {
    if (deckIdx != 0 && deckIdx != 1) return;
    djChannels_[deckIdx].nudgeRatio.store(std::clamp(nudgeRatio, 0.85f, 1.15f), std::memory_order_relaxed);
}

void AudioEngine::djSetDeckMixer(
    int deckIdx,
    float fader,
    float trim,
    float lowDb,
    float midDb,
    float highDb,
    float filterNorm) {
    if (deckIdx != 0 && deckIdx != 1) return;
    auto& ch = djChannels_[deckIdx];
    ch.fader.store(std::clamp(fader, 0.0f, 1.0f), std::memory_order_relaxed);
    ch.trim.store(std::clamp(trim, 0.0f, 1.6f), std::memory_order_relaxed);
    ch.lowDb.store(std::clamp(lowDb, -36.0f, 6.0f), std::memory_order_relaxed);
    ch.midDb.store(std::clamp(midDb, -36.0f, 6.0f), std::memory_order_relaxed);
    ch.highDb.store(std::clamp(highDb, -36.0f, 6.0f), std::memory_order_relaxed);
    ch.filterNorm.store(std::clamp(filterNorm, -1.0f, 1.0f), std::memory_order_relaxed);
    std::scoped_lock lk(ch.dspMutex);
    updateDjChannelCoeffsLocked(ch);
}

void AudioEngine::djSetCrossfader(float crossfader, bool sharpCut) {
    djCrossfader_.store(std::clamp(crossfader, 0.0f, 1.0f), std::memory_order_relaxed);
    djSharpCut_.store(sharpCut, std::memory_order_relaxed);
}

void AudioEngine::djStopDeck(int deckIdx) {
    if (deckIdx != 0 && deckIdx != 1) return;
    djChannels_[deckIdx].playing.store(false, std::memory_order_release);
    djChannels_[deckIdx].loaded.store(false, std::memory_order_release);
    decks_[deckIdx].decoder.stop();
    decks_[deckIdx].resetResampler();
    djChannels_[deckIdx].reset();
}

DjMixerProgress AudioEngine::djProgress() const {
    DjMixerProgress out;
    out.active = djMode_.load(std::memory_order_acquire);
    out.crossfader = djCrossfader_.load(std::memory_order_relaxed);
    out.sharpCut = djSharpCut_.load(std::memory_order_relaxed);

    auto fillDeck = [&](int idx, DjDeckProgress& d) {
        const auto& ch = djChannels_[idx];
        d.loaded = ch.loaded.load(std::memory_order_relaxed);
        d.playing = ch.playing.load(std::memory_order_relaxed);
        d.state = decks_[idx].decoder.state();
        double pos = decks_[idx].decoder.positionSec();
        const double dur = decks_[idx].decoder.durationSec();
        if (pos > 0.02 && d.playing) {
            const double sr = static_cast<double>(StreamDecoder::kOutputSampleRate);
            const double lead = decks_[idx].stretcher.queuedSourceFrames() / sr;
            pos = std::max(0.0, pos - lead);
            if (dur > 0.0) pos = std::min(pos, dur);
        }
        d.positionSec = pos;
        d.durationSec = dur;
        d.bufferedSec = decks_[idx].decoder.bufferedSec();
        d.cueSec = ch.cueSec.load(std::memory_order_relaxed);
        d.tempoRatio = ch.tempoRatio.load(std::memory_order_relaxed);
        d.preservePitch = ch.preservePitch.load(std::memory_order_relaxed);
        d.fader = ch.fader.load(std::memory_order_relaxed);
        d.trim = ch.trim.load(std::memory_order_relaxed);
        d.eqLowDb = ch.lowDb.load(std::memory_order_relaxed);
        d.eqMidDb = ch.midDb.load(std::memory_order_relaxed);
        d.eqHighDb = ch.highDb.load(std::memory_order_relaxed);
        d.filterNorm = ch.filterNorm.load(std::memory_order_relaxed);
        d.vuLevel = std::min(1.0f, ch.meterPeak.load(std::memory_order_relaxed));
        d.errorMessage = decks_[idx].decoder.errorMessage();
    };
    fillDeck(0, out.deckA);
    fillDeck(1, out.deckB);
    return out;
}

void AudioEngine::notificationCallback(const void* /*pNotification*/) {}

}  // namespace our::audio
