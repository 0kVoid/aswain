#pragma once

#include "audio/AudioTypes.hpp"
#include "soundcloud/SoundCloudClient.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace our::audio {

class PcmRingBuffer {
public:
    explicit PcmRingBuffer(size_t capacityFrames);

    void clear();
    size_t write(const float* interleavedStereo, size_t frameCount);
    size_t read(float* outInterleavedStereo, size_t frameCount);
    [[nodiscard]] size_t availableReadFrames() const;
    [[nodiscard]] size_t availableWriteFrames() const;

private:
    mutable std::mutex mutex_;
    std::vector<float> buffer_;
    size_t capacityFrames_ = 0;
    size_t readPos_ = 0;
    size_t writePos_ = 0;
    size_t count_ = 0;
};

class StreamDecoder {
public:
    static constexpr uint32_t kOutputSampleRate = 44100;
    static constexpr uint32_t kOutputChannels = 2;

    using RefreshStreamCallback = std::function<soundcloud::ResolvedStream()>;

    explicit StreamDecoder(soundcloud::HttpClient& http);
    ~StreamDecoder();

    StreamDecoder(const StreamDecoder&) = delete;
    StreamDecoder& operator=(const StreamDecoder&) = delete;

    void start(
        const soundcloud::ResolvedStream& stream,
        double trackDurationSec,
        RefreshStreamCallback refreshCb = {});
    void stop();
    void seek(double seconds);

    // Called from audio output thread (non-blocking)
    size_t readFrames(float* outStereo, size_t frameCount);

    [[nodiscard]] PlaybackState state() const;
    [[nodiscard]] double positionSec() const;
    [[nodiscard]] double durationSec() const;
    [[nodiscard]] double bufferedSec() const;
    [[nodiscard]] std::string errorMessage() const;

    // Exposed for unit/integration decoding tests & audio speech transcription
    static bool decodeFmp4SegmentToStereo44k(
        const std::vector<uint8_t>& combinedBytes,
        std::vector<float>& outStereoFrames);
    static bool decodeMemoryMp3ToStereo44k(
        const std::vector<uint8_t>& bytes,
        std::vector<float>& outStereoFrames);
    static bool convertStereo44kToMono16k(
        const std::vector<float>& stereo44k,
        std::vector<float>& outMono16k);
    static bool convertStereo44kToStereo16k(
        const std::vector<float>& stereo44k,
        std::vector<float>& outStereo16k);
    static bool extractCenterVocalMono16k(
        const std::vector<float>& stereo16k,
        std::vector<float>& outVocal16k);
    static void suppressSevereBassOverloadForSpeech(
        std::vector<float>& mono16k,
        bool hintBassBoosted = false);
    static bool decodeLocalFileToStereo16k(
        const std::string& filePathUtf8,
        const std::string& mimeType,
        std::vector<float>& outStereo16k);
    static bool decodeLocalFileToMono16k(
        const std::string& filePathUtf8,
        const std::string& mimeType,
        std::vector<float>& outMono16k);

private:
    void workerMain(
        uint64_t generation,
        soundcloud::ResolvedStream initialStream,
        RefreshStreamCallback refreshCb);

    bool runProgressiveMp3(uint64_t generation, const std::string& url, bool suppressInitError = false);
    void runLocalFile(uint64_t generation, const std::string& filePath, const std::string& mimeType);
    void runHls(
        uint64_t generation,
        const soundcloud::ResolvedStream& stream,
        const RefreshStreamCallback& refreshCb);

    bool pushFramesWait(uint64_t generation, const float* frames, size_t frameCount);
    bool isCancelled(uint64_t generation) const;

    soundcloud::HttpClient& http_;
    PcmRingBuffer ring_;

    std::atomic<uint64_t> generation_{0};
    std::atomic<bool> stopRequested_{false};
    std::atomic<bool> cancelNetwork_{false};

    std::atomic<PlaybackState> state_{PlaybackState::Idle};
    std::atomic<uint64_t> playedFrames_{0};
    std::atomic<uint64_t> seekBaseFrames_{0};
    std::atomic<double> durationSec_{0.0};
    std::atomic<double> bufferedSec_{0.0};

    std::mutex seekMutex_;
    bool hasPendingSeek_ = false;
    double pendingSeekSec_ = 0.0;
    std::condition_variable seekCv_;

    mutable std::mutex errorMutex_;
    std::string errorMessage_;

    std::thread worker_;
};

}  // namespace our::audio
