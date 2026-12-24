#include "audio/StreamDecoder.hpp"

#include "soundcloud/HlsParser.hpp"

#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>

#if !defined(_MSC_VER)
extern "C" HRESULT WINAPI MFCreateMFByteStreamOnStream(IStream* pStream, IMFByteStream** ppByteStream);
#endif
#include <miniaudio.h>
#include <propvarutil.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>

namespace our::audio {

using Microsoft::WRL::ComPtr;

namespace {

struct ComMfThreadGuard {
    bool comInitialized = false;
    bool mfStarted = false;

    ComMfThreadGuard() {
        const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        comInitialized = (hrCom == S_OK || hrCom == S_FALSE);
        mfStarted = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET));
    }

    ~ComMfThreadGuard() {
        if (mfStarted) {
            MFShutdown();
        }
        if (comInitialized) {
            CoUninitialize();
        }
    }
};

struct ProgressiveSource {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<uint8_t> bytes;
    int64_t expectedTotal = -1;
    size_t cursor = 0;
    bool finished = false;
    bool failed = false;
    std::atomic<bool> cancel{false};
};

ma_result progressiveReadCb(ma_decoder* pDecoder, void* pBufferOut, size_t bytesToRead, size_t* pBytesRead) {
    auto* src = static_cast<ProgressiveSource*>(pDecoder->pUserData);
    if (!src || !pBytesRead) {
        return MA_INVALID_ARGS;
    }
    *pBytesRead = 0;

    std::unique_lock lock(src->mutex);
    for (;;) {
        if (src->cancel.load(std::memory_order_relaxed)) {
            return MA_CANCELLED;
        }
        if (src->cursor < src->bytes.size()) {
            const size_t avail = src->bytes.size() - src->cursor;
            const size_t n = std::min(avail, bytesToRead);
            std::memcpy(pBufferOut, src->bytes.data() + src->cursor, n);
            src->cursor += n;
            *pBytesRead = n;
            return MA_SUCCESS;
        }
        if (src->finished || src->failed) {
            return MA_AT_END;
        }
        src->cv.wait_for(lock, std::chrono::milliseconds(50));
    }
}

ma_result progressiveSeekCb(ma_decoder* pDecoder, ma_int64 byteOffset, ma_seek_origin origin) {
    auto* src = static_cast<ProgressiveSource*>(pDecoder->pUserData);
    if (!src) {
        return MA_INVALID_ARGS;
    }

    std::unique_lock lock(src->mutex);
    int64_t target = 0;
    if (origin == ma_seek_origin_start) {
        target = byteOffset;
    } else if (origin == ma_seek_origin_current) {
        target = static_cast<int64_t>(src->cursor) + byteOffset;
    } else if (origin == ma_seek_origin_end) {
        while (!src->finished && src->expectedTotal < 0 && !src->cancel.load(std::memory_order_relaxed)) {
            src->cv.wait_for(lock, std::chrono::milliseconds(50));
        }
        if (src->cancel.load(std::memory_order_relaxed)) {
            return MA_CANCELLED;
        }
        const int64_t total = src->finished ? static_cast<int64_t>(src->bytes.size()) : src->expectedTotal;
        if (total < 0) {
            return MA_ERROR;
        }
        target = total + byteOffset;
    }

    if (target < 0) {
        return MA_INVALID_ARGS;
    }
    while (static_cast<size_t>(target) > src->bytes.size() &&
           !src->finished &&
           !src->failed &&
           !src->cancel.load(std::memory_order_relaxed)) {
        src->cv.wait_for(lock, std::chrono::milliseconds(50));
    }
    if (src->cancel.load(std::memory_order_relaxed)) {
        return MA_CANCELLED;
    }
    if (static_cast<size_t>(target) > src->bytes.size()) {
        return MA_INVALID_ARGS;
    }
    src->cursor = static_cast<size_t>(target);
    return MA_SUCCESS;
}

}  // namespace

bool StreamDecoder::decodeMemoryMp3ToStereo44k(const std::vector<uint8_t>& bytes, std::vector<float>& outStereoFrames) {
    if (bytes.empty()) {
        return false;
    }
    ma_decoder_config cfg = ma_decoder_config_init(
        ma_format_f32,
        StreamDecoder::kOutputChannels,
        StreamDecoder::kOutputSampleRate);
    ma_decoder decoder{};
    if (ma_decoder_init_memory(bytes.data(), bytes.size(), &cfg, &decoder) != MA_SUCCESS) {
        return false;
    }
    constexpr size_t kChunkFrames = 4096;
    std::vector<float> chunk(kChunkFrames * StreamDecoder::kOutputChannels);
    for (;;) {
        ma_uint64 read = 0;
        const ma_result r = ma_decoder_read_pcm_frames(&decoder, chunk.data(), kChunkFrames, &read);
        if (read > 0) {
            outStereoFrames.insert(
                outStereoFrames.end(),
                chunk.begin(),
                chunk.begin() + static_cast<ptrdiff_t>(read * StreamDecoder::kOutputChannels));
        }
        if (r != MA_SUCCESS || read == 0) {
            break;
        }
    }
    ma_decoder_uninit(&decoder);
    return !outStereoFrames.empty();
}

namespace {

constexpr size_t kVocalFftSize = 512;
constexpr size_t kVocalHopSize = 256;

void fft512InPlace(std::array<float, kVocalFftSize>& re, std::array<float, kVocalFftSize>& im, bool inverse) {
    constexpr float kPi = 3.14159265358979323846f;
    size_t j = 0;
    for (size_t i = 1; i < kVocalFftSize; ++i) {
        size_t bit = kVocalFftSize >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (size_t len = 2; len <= kVocalFftSize; len <<= 1) {
        const float ang = (inverse ? 2.0f : -2.0f) * kPi / static_cast<float>(len);
        const float wLenRe = std::cos(ang);
        const float wLenIm = std::sin(ang);
        const size_t halfLen = len >> 1;
        for (size_t i = 0; i < kVocalFftSize; i += len) {
            float wRe = 1.0f;
            float wIm = 0.0f;
            for (size_t k = 0; k < halfLen; ++k) {
                const size_t idx1 = i + k;
                const size_t idx2 = idx1 + halfLen;
                const float uRe = re[idx1];
                const float uIm = im[idx1];
                const float vRe = re[idx2] * wRe - im[idx2] * wIm;
                const float vIm = re[idx2] * wIm + im[idx2] * wRe;
                re[idx1] = uRe + vRe;
                im[idx1] = uIm + vIm;
                re[idx2] = uRe - vRe;
                im[idx2] = uIm - vIm;
                const float nextWRe = wRe * wLenRe - wIm * wLenIm;
                wIm = wRe * wLenIm + wIm * wLenRe;
                wRe = nextWRe;
            }
        }
    }
    if (inverse) {
        constexpr float kInvN = 1.0f / static_cast<float>(kVocalFftSize);
        for (size_t i = 0; i < kVocalFftSize; ++i) {
            re[i] *= kInvN;
            im[i] *= kInvN;
        }
    }
}

bool convertStereo44kToChannels16k(
    const std::vector<float>& stereo44k,
    ma_uint32 outChannels,
    std::vector<float>& outSamples) {
    outSamples.clear();
    if (stereo44k.size() < 2) {
        return false;
    }
    const ma_uint64 inFrames = stereo44k.size() / 2;
    ma_data_converter_config cfg = ma_data_converter_config_init(
        ma_format_f32, ma_format_f32, 2, outChannels, 44100, 16000);
    ma_data_converter conv{};
    if (ma_data_converter_init(&cfg, nullptr, &conv) != MA_SUCCESS) {
        return false;
    }
    ma_uint64 expectedOut = 0;
    ma_data_converter_get_expected_output_frame_count(&conv, inFrames, &expectedOut);
    outSamples.resize(static_cast<size_t>((expectedOut + 256) * outChannels));
    ma_uint64 inP = inFrames;
    ma_uint64 outP = expectedOut + 256;
    const ma_result r = ma_data_converter_process_pcm_frames(
        &conv, stereo44k.data(), &inP, outSamples.data(), &outP);
    ma_data_converter_uninit(&conv, nullptr);
    if (r != MA_SUCCESS) {
        outSamples.clear();
        return false;
    }
    outSamples.resize(static_cast<size_t>(outP * outChannels));
    return !outSamples.empty();
}

bool decodeLocalFileToChannels16k(
    const std::string& filePathUtf8,
    const std::string& mimeType,
    ma_uint32 outChannels,
    std::vector<float>& outSamples) {
    outSamples.clear();
    if (filePathUtf8.empty()) {
        return false;
    }
    const int wn = MultiByteToWideChar(CP_UTF8, 0, filePathUtf8.data(), static_cast<int>(filePathUtf8.size()), nullptr, 0);
    if (wn <= 0) {
        return false;
    }
    std::wstring wPath(static_cast<size_t>(wn), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, filePathUtf8.data(), static_cast<int>(filePathUtf8.size()), wPath.data(), wn);

    const bool isM4a = mimeType.find("mp4") != std::string::npos ||
                       (filePathUtf8.size() >= 4 && (filePathUtf8.compare(filePathUtf8.size() - 4, 4, ".m4a") == 0 ||
                                                     filePathUtf8.compare(filePathUtf8.size() - 4, 4, ".M4A") == 0));
    if (!isM4a) {
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, outChannels, 16000);
        ma_decoder decoder{};
        if (ma_decoder_init_file_w(wPath.c_str(), &cfg, &decoder) != MA_SUCCESS) {
            return false;
        }
        constexpr size_t kChunkFrames = 4096;
        std::vector<float> chunk(kChunkFrames * outChannels);
        for (;;) {
            ma_uint64 framesRead = 0;
            const ma_result r = ma_decoder_read_pcm_frames(&decoder, chunk.data(), kChunkFrames, &framesRead);
            if (framesRead > 0) {
                outSamples.insert(outSamples.end(), chunk.begin(), chunk.begin() + static_cast<ptrdiff_t>(framesRead * outChannels));
            }
            if (r != MA_SUCCESS || framesRead == 0) {
                break;
            }
        }
        ma_decoder_uninit(&decoder);
        return !outSamples.empty();
    }

    struct MfGuard {
        bool comInitialized = false;
        bool mfStarted = false;
        MfGuard() {
            const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            comInitialized = (hrCom == S_OK || hrCom == S_FALSE);
            mfStarted = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET));
        }
        ~MfGuard() {
            if (mfStarted) MFShutdown();
            if (comInitialized) CoUninitialize();
        }
    } guard;

    ComPtr<IMFAttributes> attrs;
    MFCreateAttributes(&attrs, 1);
    if (attrs) {
        attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    }
    ComPtr<IMFSourceReader> reader;
    if (FAILED(MFCreateSourceReaderFromURL(wPath.c_str(), attrs.Get(), &reader)) || !reader) {
        return false;
    }
    ComPtr<IMFMediaType> requestedType;
    if (FAILED(MFCreateMediaType(&requestedType))) {
        return false;
    }
    requestedType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    requestedType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    const DWORD kAudioStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    if (FAILED(reader->SetCurrentMediaType(kAudioStream, nullptr, requestedType.Get()))) {
        return false;
    }
    ComPtr<IMFMediaType> actualType;
    UINT32 srcChannels = 2;
    UINT32 srcSampleRate = 44100;
    if (SUCCEEDED(reader->GetCurrentMediaType(kAudioStream, &actualType)) && actualType) {
        actualType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &srcChannels);
        actualType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &srcSampleRate);
    }
    if (srcChannels == 0 || srcSampleRate == 0) {
        return false;
    }

    std::vector<float> rawSamples;
    for (;;) {
        DWORD streamFlags = 0;
        ComPtr<IMFSample> sample;
        const HRESULT hr = reader->ReadSample(kAudioStream, 0, nullptr, &streamFlags, nullptr, &sample);
        if (FAILED(hr) || (streamFlags & MF_SOURCE_READERF_ENDOFSTREAM)) {
            break;
        }
        if (!sample) continue;
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) continue;
        BYTE* ptr = nullptr;
        DWORD maxLen = 0;
        DWORD curLen = 0;
        if (SUCCEEDED(buffer->Lock(&ptr, &maxLen, &curLen)) && ptr && curLen >= sizeof(float)) {
            const auto* fPtr = reinterpret_cast<const float*>(ptr);
            rawSamples.insert(rawSamples.end(), fPtr, fPtr + (curLen / sizeof(float)));
            buffer->Unlock();
        }
    }
    if (rawSamples.empty()) {
        return false;
    }
    const ma_uint64 inFrames = rawSamples.size() / srcChannels;
    ma_data_converter_config convCfg = ma_data_converter_config_init(
        ma_format_f32, ma_format_f32, srcChannels, outChannels, srcSampleRate, 16000);
    ma_data_converter conv{};
    if (ma_data_converter_init(&convCfg, nullptr, &conv) != MA_SUCCESS) {
        return false;
    }
    ma_uint64 expectedOut = 0;
    ma_data_converter_get_expected_output_frame_count(&conv, inFrames, &expectedOut);
    outSamples.resize(static_cast<size_t>((expectedOut + 256) * outChannels));
    ma_uint64 inP = inFrames;
    ma_uint64 outP = expectedOut + 256;
    const ma_result cr = ma_data_converter_process_pcm_frames(&conv, rawSamples.data(), &inP, outSamples.data(), &outP);
    ma_data_converter_uninit(&conv, nullptr);
    if (cr != MA_SUCCESS) {
        outSamples.clear();
        return false;
    }
    outSamples.resize(static_cast<size_t>(outP * outChannels));
    return !outSamples.empty();
}

}  // namespace

bool StreamDecoder::convertStereo44kToMono16k(const std::vector<float>& stereo44k, std::vector<float>& outMono16k) {
    return convertStereo44kToChannels16k(stereo44k, 1, outMono16k);
}

bool StreamDecoder::convertStereo44kToStereo16k(const std::vector<float>& stereo44k, std::vector<float>& outStereo16k) {
    return convertStereo44kToChannels16k(stereo44k, 2, outStereo16k);
}

bool StreamDecoder::extractCenterVocalMono16k(const std::vector<float>& stereo16k, std::vector<float>& outVocal16k) {
    outVocal16k.clear();
    if (stereo16k.size() < 2) {
        return false;
    }
    const size_t nFrames = stereo16k.size() / 2;
    outVocal16k.resize(nFrames);

    // 2nd-order Butterworth high-pass biquad @ 110 Hz (fs = 16 kHz, Q = 0.7071):
    // strips sub-bass 808 rumble in time domain WITHOUT 512-FFT ringing or attenuating 4.8-8.0 kHz speech consonants!
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kW0 = 2.0 * kPi * 110.0 / 16000.0;
    const double kCos = std::cos(kW0);
    const double kSin = std::sin(kW0);
    const double kAlpha = kSin / (2.0 * 0.70710678);
    const double a0 = 1.0 + kAlpha;
    const float b0 = static_cast<float>((1.0 + kCos) * 0.5 / a0);
    const float b1 = static_cast<float>(-(1.0 + kCos) / a0);
    const float b2 = b0;
    const float a1 = static_cast<float>(-2.0 * kCos / a0);
    const float a2 = static_cast<float>((1.0 - kAlpha) / a0);

    float z1 = 0.0f;
    float z2 = 0.0f;
    double sqSum = 0.0;
    float peak = 0.0f;
    for (size_t i = 0; i < nFrames; ++i) {
        const float mid = 0.5f * (stereo16k[i * 2] + stereo16k[i * 2 + 1]);
        const float y = b0 * mid + z1;
        z1 = b1 * mid - a1 * y + z2;
        z2 = b2 * mid - a2 * y;
        outVocal16k[i] = y;
        sqSum += static_cast<double>(y) * y;
        peak = std::max(peak, std::abs(y));
    }

    // Gentle RMS normalization with peak safety (no tanh clipping distortion)
    const float rms = static_cast<float>(std::sqrt(sqSum / static_cast<double>(nFrames)));
    if (rms > 1e-4f && peak > 1e-4f) {
        const float targetGain = std::clamp(0.085f / rms, 0.4f, 6.0f);
        const float safeGain = std::min(targetGain, 0.92f / peak);
        for (float& s : outVocal16k) {
            s *= safeGain;
        }
    }
    return !outVocal16k.empty();
}

void StreamDecoder::suppressSevereBassOverloadForSpeech(
    std::vector<float>& mono16k,
    bool hintBassBoosted) {
    if (mono16k.size() < 320) return;

    // Gentle 85 Hz 1st-order sub-rumble filter ALWAYS removes non-vocal kick thump that triggers "жи жи" loops
    constexpr float subAlpha = 0.0328f;  // 1 - exp(-2*pi*85/16000)
    float subLp = 0.0f;
    for (float& s : mono16k) {
        subLp += subAlpha * (s - subLp);
        s -= subLp;
    }

    // 1st-order crossover at ~145 Hz (@ 16kHz): detect sub-bass clipping overload vs vocal mid band
    constexpr float lpAlpha = 0.0553f;  // 1 - exp(-2*pi*145/16000)
    float lpState = 0.0f;
    double lowSq = 0.0;
    double highSq = 0.0;
    for (float s : mono16k) {
        lpState += lpAlpha * (s - lpState);
        const float hp = s - lpState;
        lowSq += static_cast<double>(lpState) * lpState;
        highSq += static_cast<double>(hp) * hp;
    }
    const float lowRms = static_cast<float>(std::sqrt(lowSq / static_cast<double>(mono16k.size())));
    const float highRms = static_cast<float>(std::sqrt(highSq / static_cast<double>(mono16k.size())));
    // Only engage 145 Hz sub-bass cut when 110-145 Hz bass overload clearly exceeds vocal energy
    const bool overloaded = hintBassBoosted || (lowRms > highRms * 1.65f);
    if (!overloaded) return;

    // Cascaded 2-pole ~145 Hz high-pass cleans distorted car/bass-boost sub without clipping vocal transients
    float lp1 = 0.0f;
    float lp2 = 0.0f;
    double outSq = 0.0;
    float peak = 0.0f;
    for (float& s : mono16k) {
        lp1 += lpAlpha * (s - lp1);
        const float hp1 = s - lp1;
        lp2 += lpAlpha * (hp1 - lp2);
        const float clean = hp1 - lp2;
        s = clean;
        outSq += static_cast<double>(clean) * clean;
        peak = std::max(peak, std::abs(clean));
    }

    const float rms = static_cast<float>(std::sqrt(outSq / static_cast<double>(mono16k.size())));
    if (rms > 1e-4f && peak > 1e-4f) {
        const float targetGain = std::clamp(0.088f / rms, 0.5f, 4.5f);
        const float safeGain = std::min(targetGain, 0.92f / peak);
        for (float& s : mono16k) {
            s *= safeGain;
        }
    }
}

bool StreamDecoder::decodeLocalFileToStereo16k(
    const std::string& filePathUtf8,
    const std::string& mimeType,
    std::vector<float>& outStereo16k) {
    return decodeLocalFileToChannels16k(filePathUtf8, mimeType, 2, outStereo16k);
}

bool StreamDecoder::decodeLocalFileToMono16k(
    const std::string& filePathUtf8,
    const std::string& mimeType,
    std::vector<float>& outMono16k) {
    return decodeLocalFileToChannels16k(filePathUtf8, mimeType, 1, outMono16k);
}

PcmRingBuffer::PcmRingBuffer(size_t capacityFrames)
    : buffer_(capacityFrames * StreamDecoder::kOutputChannels, 0.0f),
      capacityFrames_(capacityFrames) {}

void PcmRingBuffer::clear() {
    std::scoped_lock lock(mutex_);
    readPos_ = 0;
    writePos_ = 0;
    count_ = 0;
}

size_t PcmRingBuffer::write(const float* interleavedStereo, size_t frameCount) {
    std::scoped_lock lock(mutex_);
    const size_t canWrite = std::min(frameCount, capacityFrames_ - count_);
    if (canWrite == 0) {
        return 0;
    }
    const size_t firstFrames = std::min(canWrite, capacityFrames_ - writePos_);
    const size_t secondFrames = canWrite - firstFrames;

    std::memcpy(
        buffer_.data() + writePos_ * StreamDecoder::kOutputChannels,
        interleavedStereo,
        firstFrames * StreamDecoder::kOutputChannels * sizeof(float));
    if (secondFrames > 0) {
        std::memcpy(
            buffer_.data(),
            interleavedStereo + firstFrames * StreamDecoder::kOutputChannels,
            secondFrames * StreamDecoder::kOutputChannels * sizeof(float));
    }

    writePos_ = (writePos_ + canWrite) % capacityFrames_;
    count_ += canWrite;
    return canWrite;
}

size_t PcmRingBuffer::read(float* outInterleavedStereo, size_t frameCount) {
    std::scoped_lock lock(mutex_);
    const size_t canRead = std::min(frameCount, count_);
    if (canRead == 0) {
        return 0;
    }
    const size_t firstFrames = std::min(canRead, capacityFrames_ - readPos_);
    const size_t secondFrames = canRead - firstFrames;

    std::memcpy(
        outInterleavedStereo,
        buffer_.data() + readPos_ * StreamDecoder::kOutputChannels,
        firstFrames * StreamDecoder::kOutputChannels * sizeof(float));
    if (secondFrames > 0) {
        std::memcpy(
            outInterleavedStereo + firstFrames * StreamDecoder::kOutputChannels,
            buffer_.data(),
            secondFrames * StreamDecoder::kOutputChannels * sizeof(float));
    }

    readPos_ = (readPos_ + canRead) % capacityFrames_;
    count_ -= canRead;
    return canRead;
}

size_t PcmRingBuffer::availableReadFrames() const {
    std::scoped_lock lock(mutex_);
    return count_;
}

size_t PcmRingBuffer::availableWriteFrames() const {
    std::scoped_lock lock(mutex_);
    return capacityFrames_ - count_;
}

StreamDecoder::StreamDecoder(soundcloud::HttpClient& http)
    : http_(http), ring_(kOutputSampleRate * 10) {}

StreamDecoder::~StreamDecoder() {
    stop();
}

void StreamDecoder::start(
    const soundcloud::ResolvedStream& stream,
    double trackDurationSec,
    RefreshStreamCallback refreshCb) {
    stop();

    const uint64_t gen = generation_.fetch_add(1) + 1;
    stopRequested_.store(false);
    cancelNetwork_.store(false);
    ring_.clear();
    playedFrames_.store(0);
    seekBaseFrames_.store(0);
    durationSec_.store(trackDurationSec);
    bufferedSec_.store(0.0);
    {
        std::scoped_lock lock(seekMutex_);
        hasPendingSeek_ = false;
        pendingSeekSec_ = 0.0;
    }
    {
        std::scoped_lock lock(errorMutex_);
        errorMessage_.clear();
    }
    state_.store(PlaybackState::Buffering);

    worker_ = std::thread([this, gen, stream, cb = std::move(refreshCb)]() mutable {
        workerMain(gen, std::move(stream), std::move(cb));
    });
}

void StreamDecoder::stop() {
    generation_.fetch_add(1);
    stopRequested_.store(true);
    cancelNetwork_.store(true);
    seekCv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    ring_.clear();
    state_.store(PlaybackState::Idle);
}

void StreamDecoder::seek(double seconds) {
    const double clamped = std::max(0.0, seconds);
    {
        std::scoped_lock lock(seekMutex_);
        hasPendingSeek_ = true;
        pendingSeekSec_ = clamped;
    }
    cancelNetwork_.store(true);
    seekCv_.notify_all();
}

size_t StreamDecoder::readFrames(float* outStereo, size_t frameCount) {
    const size_t n = ring_.read(outStereo, frameCount);
    if (n > 0) {
        playedFrames_.fetch_add(n);
    }
    return n;
}

PlaybackState StreamDecoder::state() const {
    return state_.load();
}

double StreamDecoder::positionSec() const {
    const uint64_t total = seekBaseFrames_.load() + playedFrames_.load();
    return static_cast<double>(total) / static_cast<double>(kOutputSampleRate);
}

double StreamDecoder::durationSec() const {
    return durationSec_.load();
}

double StreamDecoder::bufferedSec() const {
    return positionSec() + static_cast<double>(ring_.availableReadFrames()) / static_cast<double>(kOutputSampleRate);
}

std::string StreamDecoder::errorMessage() const {
    std::scoped_lock lock(errorMutex_);
    return errorMessage_;
}

bool StreamDecoder::isCancelled(uint64_t generation) const {
    return stopRequested_.load(std::memory_order_relaxed) ||
           generation_.load(std::memory_order_relaxed) != generation;
}

bool StreamDecoder::pushFramesWait(uint64_t generation, const float* frames, size_t frameCount) {
    size_t offset = 0;
    while (offset < frameCount) {
        if (isCancelled(generation)) {
            return false;
        }
        {
            std::scoped_lock lock(seekMutex_);
            if (hasPendingSeek_) {
                return false;
            }
        }
        const size_t written = ring_.write(frames + offset * kOutputChannels, frameCount - offset);
        if (written > 0) {
            offset += written;
            if (state_.load() == PlaybackState::Buffering && ring_.availableReadFrames() >= kOutputSampleRate / 4) {
                state_.store(PlaybackState::Playing);
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
    }
    return true;
}

bool StreamDecoder::decodeFmp4SegmentToStereo44k(
    const std::vector<uint8_t>& combinedBytes,
    std::vector<float>& outStereoFrames) {
    if (combinedBytes.empty()) {
        return false;
    }

    ComMfThreadGuard guard;
    if (!guard.mfStarted) {
        return false;
    }

    ComPtr<IStream> memStream;
    memStream.Attach(SHCreateMemStream(combinedBytes.data(), static_cast<UINT>(combinedBytes.size())));
    if (!memStream) {
        return false;
    }

    ComPtr<IMFByteStream> mfByteStream;
    if (FAILED(MFCreateMFByteStreamOnStream(memStream.Get(), &mfByteStream))) {
        return false;
    }

    ComPtr<IMFAttributes> attrs;
    MFCreateAttributes(&attrs, 1);
    if (attrs) {
        attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    }

    ComPtr<IMFSourceReader> reader;
    if (FAILED(MFCreateSourceReaderFromByteStream(mfByteStream.Get(), attrs.Get(), &reader))) {
        return false;
    }

    ComPtr<IMFMediaType> requestedType;
    if (FAILED(MFCreateMediaType(&requestedType))) {
        return false;
    }
    requestedType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    requestedType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    const DWORD kAudioStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    if (FAILED(reader->SetCurrentMediaType(kAudioStream, nullptr, requestedType.Get()))) {
        return false;
    }

    ComPtr<IMFMediaType> actualType;
    if (FAILED(reader->GetCurrentMediaType(kAudioStream, &actualType))) {
        return false;
    }

    UINT32 srcChannels = 2;
    UINT32 srcSampleRate = kOutputSampleRate;
    actualType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &srcChannels);
    actualType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &srcSampleRate);
    if (srcChannels == 0 || srcSampleRate == 0) {
        return false;
    }

    std::vector<float> rawSamples;
    for (;;) {
        DWORD streamFlags = 0;
        ComPtr<IMFSample> sample;
        const HRESULT hr = reader->ReadSample(
            kAudioStream,
            0,
            nullptr,
            &streamFlags,
            nullptr,
            &sample);
        if (FAILED(hr) || (streamFlags & MF_SOURCE_READERF_ENDOFSTREAM)) {
            break;
        }
        if (!sample) {
            continue;
        }
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) {
            continue;
        }
        BYTE* ptr = nullptr;
        DWORD maxLen = 0;
        DWORD curLen = 0;
        if (SUCCEEDED(buffer->Lock(&ptr, &maxLen, &curLen)) && ptr && curLen >= sizeof(float)) {
            const size_t floatCount = curLen / sizeof(float);
            const auto* fPtr = reinterpret_cast<const float*>(ptr);
            rawSamples.insert(rawSamples.end(), fPtr, fPtr + floatCount);
            buffer->Unlock();
        }
    }

    if (rawSamples.empty()) {
        return false;
    }

    if (srcChannels == kOutputChannels && srcSampleRate == kOutputSampleRate) {
        outStereoFrames = std::move(rawSamples);
        return true;
    }

    const ma_uint64 inFrames = rawSamples.size() / srcChannels;
    ma_data_converter_config convCfg = ma_data_converter_config_init(
        ma_format_f32,
        ma_format_f32,
        srcChannels,
        kOutputChannels,
        srcSampleRate,
        kOutputSampleRate);
    ma_data_converter conv{};
    if (ma_data_converter_init(&convCfg, nullptr, &conv) != MA_SUCCESS) {
        return false;
    }

    ma_uint64 expectedOut = 0;
    ma_data_converter_get_expected_output_frame_count(&conv, inFrames, &expectedOut);
    outStereoFrames.resize(static_cast<size_t>(expectedOut + 256) * kOutputChannels);
    ma_uint64 inFramesProcessed = inFrames;
    ma_uint64 outFramesProcessed = expectedOut + 256;
    const ma_result cr = ma_data_converter_process_pcm_frames(
        &conv,
        rawSamples.data(),
        &inFramesProcessed,
        outStereoFrames.data(),
        &outFramesProcessed);
    ma_data_converter_uninit(&conv, nullptr);
    if (cr != MA_SUCCESS) {
        outStereoFrames.clear();
        return false;
    }
    outStereoFrames.resize(static_cast<size_t>(outFramesProcessed) * kOutputChannels);
    return !outStereoFrames.empty();
}

void StreamDecoder::workerMain(
    uint64_t generation,
    soundcloud::ResolvedStream initialStream,
    RefreshStreamCallback refreshCb) {
    ComMfThreadGuard guard;

    if (initialStream.protocol == "file") {
        runLocalFile(generation, initialStream.url, initialStream.mimeType);
    } else if (initialStream.protocol == "progressive") {
        if (!runProgressiveMp3(generation, initialStream.url, static_cast<bool>(refreshCb)) &&
            !isCancelled(generation) && refreshCb) {
            cancelNetwork_.store(false);
            const auto refreshed = refreshCb();
            if (!isCancelled(generation) && !refreshed.url.empty()) {
                if (refreshed.protocol == "progressive") {
                    (void)runProgressiveMp3(generation, refreshed.url, false);
                } else {
                    runHls(generation, refreshed, refreshCb);
                }
            } else if (!isCancelled(generation)) {
                std::scoped_lock lock(errorMutex_);
                errorMessage_ = refreshed.error.empty() ? "Failed to initialize MP3 stream decoder" : refreshed.error;
                state_.store(PlaybackState::Error);
            }
        }
    } else {
        runHls(generation, initialStream, refreshCb);
    }
}

void StreamDecoder::runLocalFile(uint64_t generation, const std::string& filePath, const std::string& mimeType) {
    const int wn = MultiByteToWideChar(CP_UTF8, 0, filePath.data(), static_cast<int>(filePath.size()), nullptr, 0);
    if (wn <= 0) {
        std::scoped_lock lock(errorMutex_);
        errorMessage_ = "Invalid local offline path";
        state_.store(PlaybackState::Error);
        return;
    }
    std::wstring wPath(static_cast<size_t>(wn), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, filePath.data(), static_cast<int>(filePath.size()), wPath.data(), wn);

    const bool isM4a = mimeType.find("mp4") != std::string::npos ||
                       (filePath.size() >= 4 && (filePath.compare(filePath.size() - 4, 4, ".m4a") == 0 ||
                                                 filePath.compare(filePath.size() - 4, 4, ".M4A") == 0));
    if (!isM4a) {
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, kOutputChannels, kOutputSampleRate);
        ma_decoder decoder{};
        if (ma_decoder_init_file_w(wPath.c_str(), &cfg, &decoder) != MA_SUCCESS) {
            std::scoped_lock lock(errorMutex_);
            errorMessage_ = "Failed to open offline MP3 file";
            state_.store(PlaybackState::Error);
            return;
        }
        ma_uint64 totalFrames = 0;
        if (ma_decoder_get_length_in_pcm_frames(&decoder, &totalFrames) == MA_SUCCESS && totalFrames > 0) {
            durationSec_.store(static_cast<double>(totalFrames) / static_cast<double>(kOutputSampleRate));
        }
        constexpr size_t kChunkFrames = 4096;
        std::vector<float> chunk(kChunkFrames * kOutputChannels);
        bool atEnd = false;
        while (!isCancelled(generation)) {
            {
                std::scoped_lock lock(seekMutex_);
                if (hasPendingSeek_) {
                    const double sec = pendingSeekSec_;
                    hasPendingSeek_ = false;
                    const ma_uint64 targetFrame = static_cast<ma_uint64>(sec * kOutputSampleRate);
                    if (ma_decoder_seek_to_pcm_frame(&decoder, targetFrame) == MA_SUCCESS) {
                        ring_.clear();
                        seekBaseFrames_.store(targetFrame);
                        playedFrames_.store(0);
                        atEnd = false;
                        state_.store(PlaybackState::Playing);
                    }
                }
            }
            if (atEnd) {
                if (ring_.availableReadFrames() == 0) {
                    state_.store(PlaybackState::Ended);
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
                continue;
            }
            ma_uint64 framesRead = 0;
            const ma_result r = ma_decoder_read_pcm_frames(&decoder, chunk.data(), kChunkFrames, &framesRead);
            if (framesRead > 0) {
                pushFramesWait(generation, chunk.data(), static_cast<size_t>(framesRead));
                if (state_.load() == PlaybackState::Buffering) {
                    state_.store(PlaybackState::Playing);
                }
            }
            if (r != MA_SUCCESS || framesRead == 0) {
                if (ring_.availableReadFrames() > 0 && state_.load() == PlaybackState::Buffering) {
                    state_.store(PlaybackState::Playing);
                }
                atEnd = true;
            }
        }
        ma_decoder_uninit(&decoder);
        return;
    }

    ComPtr<IMFAttributes> attrs;
    MFCreateAttributes(&attrs, 1);
    if (attrs) {
        attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    }
    ComPtr<IMFSourceReader> reader;
    if (FAILED(MFCreateSourceReaderFromURL(wPath.c_str(), attrs.Get(), &reader)) || !reader) {
        std::scoped_lock lock(errorMutex_);
        errorMessage_ = "Failed to open offline M4A file";
        state_.store(PlaybackState::Error);
        return;
    }
    ComPtr<IMFMediaType> requestedType;
    if (FAILED(MFCreateMediaType(&requestedType))) {
        state_.store(PlaybackState::Error);
        return;
    }
    requestedType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    requestedType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    const DWORD kAudioStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    if (FAILED(reader->SetCurrentMediaType(kAudioStream, nullptr, requestedType.Get()))) {
        state_.store(PlaybackState::Error);
        return;
    }
    ComPtr<IMFMediaType> actualType;
    UINT32 srcChannels = 2;
    UINT32 srcSampleRate = kOutputSampleRate;
    if (SUCCEEDED(reader->GetCurrentMediaType(kAudioStream, &actualType)) && actualType) {
        actualType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &srcChannels);
        actualType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &srcSampleRate);
    }
    if (srcChannels == 0 || srcSampleRate == 0) {
        state_.store(PlaybackState::Error);
        return;
    }

    ma_data_converter conv{};
    bool useConv = false;
    if (srcChannels != kOutputChannels || srcSampleRate != kOutputSampleRate) {
        ma_data_converter_config convCfg = ma_data_converter_config_init(
            ma_format_f32, ma_format_f32, srcChannels, kOutputChannels, srcSampleRate, kOutputSampleRate);
        if (ma_data_converter_init(&convCfg, nullptr, &conv) != MA_SUCCESS) {
            state_.store(PlaybackState::Error);
            return;
        }
        useConv = true;
    }

    bool atEnd = false;
    std::vector<float> resampled;
    while (!isCancelled(generation)) {
        {
            std::scoped_lock lock(seekMutex_);
            if (hasPendingSeek_) {
                const double sec = pendingSeekSec_;
                hasPendingSeek_ = false;
                PROPVARIANT pv{};
                PropVariantInit(&pv);
                pv.vt = VT_I8;
                pv.hVal.QuadPart = static_cast<LONGLONG>(sec * 10000000.0);
                if (SUCCEEDED(reader->SetCurrentPosition(GUID_NULL, pv))) {
                    ring_.clear();
                    seekBaseFrames_.store(static_cast<uint64_t>(sec * kOutputSampleRate));
                    playedFrames_.store(0);
                    atEnd = false;
                    state_.store(PlaybackState::Playing);
                }
                PropVariantClear(&pv);
            }
        }
        if (atEnd) {
            if (ring_.availableReadFrames() == 0) {
                state_.store(PlaybackState::Ended);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            continue;
        }
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        const HRESULT hr = reader->ReadSample(kAudioStream, 0, nullptr, &flags, nullptr, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
            atEnd = true;
            continue;
        }
        if (!sample) continue;
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || !buffer) continue;
        BYTE* ptr = nullptr;
        DWORD maxLen = 0, curLen = 0;
        if (SUCCEEDED(buffer->Lock(&ptr, &maxLen, &curLen)) && ptr && curLen >= sizeof(float) * srcChannels) {
            const size_t floatCount = curLen / sizeof(float);
            const size_t inFrames = floatCount / srcChannels;
            const float* fPtr = reinterpret_cast<const float*>(ptr);
            if (!useConv) {
                pushFramesWait(generation, fPtr, inFrames);
            } else {
                ma_uint64 expOut = 0;
                ma_data_converter_get_expected_output_frame_count(&conv, inFrames, &expOut);
                resampled.resize(static_cast<size_t>(expOut + 64) * kOutputChannels);
                ma_uint64 inP = inFrames, outP = expOut + 64;
                if (ma_data_converter_process_pcm_frames(&conv, fPtr, &inP, resampled.data(), &outP) == MA_SUCCESS && outP > 0) {
                    pushFramesWait(generation, resampled.data(), static_cast<size_t>(outP));
                }
            }
            if (state_.load() == PlaybackState::Buffering && ring_.availableReadFrames() > 0) {
                state_.store(PlaybackState::Playing);
            }
            buffer->Unlock();
        }
    }
    if (useConv) {
        ma_data_converter_uninit(&conv, nullptr);
    }
}

bool StreamDecoder::runProgressiveMp3(uint64_t generation, const std::string& url, bool suppressInitError) {
    auto source = std::make_shared<ProgressiveSource>();

    std::thread downloader([this, generation, url, source]() {
        std::string err;
        const int status = http_.streamBinary(
            url,
            {},
            [source](const uint8_t* ptr, size_t len, int64_t contentLen) {
                std::scoped_lock lock(source->mutex);
                if (contentLen > 0 && source->expectedTotal < 0) {
                    source->expectedTotal = contentLen;
                    source->bytes.reserve(static_cast<size_t>(contentLen));
                }
                source->bytes.insert(source->bytes.end(), ptr, ptr + len);
                source->cv.notify_all();
                return !source->cancel.load(std::memory_order_relaxed);
            },
            &source->cancel,
            &err);

        std::scoped_lock lock(source->mutex);
        if (status < 200 || status >= 300) {
            source->failed = true;
        }
        source->finished = true;
        source->cv.notify_all();
    });

    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, kOutputChannels, kOutputSampleRate);
    ma_decoder decoder{};
    const ma_result initRes = ma_decoder_init(progressiveReadCb, progressiveSeekCb, source.get(), &cfg, &decoder);
    if (initRes != MA_SUCCESS) {
        source->cancel.store(true);
        source->cv.notify_all();
        if (downloader.joinable()) {
            downloader.join();
        }
        if (!isCancelled(generation) && !suppressInitError) {
            std::scoped_lock lock(errorMutex_);
            errorMessage_ = "Failed to initialize MP3 stream decoder";
            state_.store(PlaybackState::Error);
        }
        return false;
    }

    ma_uint64 totalFrames = 0;
    if (ma_decoder_get_length_in_pcm_frames(&decoder, &totalFrames) == MA_SUCCESS && totalFrames > 0) {
        durationSec_.store(static_cast<double>(totalFrames) / static_cast<double>(kOutputSampleRate));
    }

    constexpr size_t kChunkFrames = 4096;
    std::vector<float> chunk(kChunkFrames * kOutputChannels);
    bool atEnd = false;

    while (!isCancelled(generation)) {
        {
            std::scoped_lock lock(seekMutex_);
            if (hasPendingSeek_) {
                const double sec = pendingSeekSec_;
                hasPendingSeek_ = false;
                cancelNetwork_.store(false);
                const ma_uint64 targetFrame = static_cast<ma_uint64>(sec * kOutputSampleRate);
                if (ma_decoder_seek_to_pcm_frame(&decoder, targetFrame) == MA_SUCCESS) {
                    ring_.clear();
                    seekBaseFrames_.store(targetFrame);
                    playedFrames_.store(0);
                    atEnd = false;
                    state_.store(PlaybackState::Playing);
                }
            }
        }

        if (atEnd) {
            if (ring_.availableReadFrames() == 0) {
                state_.store(PlaybackState::Ended);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            continue;
        }

        ma_uint64 framesRead = 0;
        const ma_result r = ma_decoder_read_pcm_frames(&decoder, chunk.data(), kChunkFrames, &framesRead);
        if (framesRead > 0) {
            pushFramesWait(generation, chunk.data(), static_cast<size_t>(framesRead));
        }
        if (r != MA_SUCCESS || framesRead == 0) {
            if (r == MA_AT_END || framesRead == 0) {
                if (state_.load() == PlaybackState::Buffering && ring_.availableReadFrames() > 0) {
                    state_.store(PlaybackState::Playing);
                }
                atEnd = true;
            } else {
                std::scoped_lock lock(errorMutex_);
                errorMessage_ = "Error decoding progressive MP3 stream";
                state_.store(PlaybackState::Error);
                break;
            }
        }
    }

    source->cancel.store(true);
    source->cv.notify_all();
    ma_decoder_uninit(&decoder);
    if (downloader.joinable()) {
        downloader.join();
    }
    return true;
}

void StreamDecoder::runHls(
    uint64_t generation,
    const soundcloud::ResolvedStream& stream,
    const RefreshStreamCallback& refreshCb) {
    auto fetchPlaylist = [this](const std::string& m3u8Url) -> std::optional<soundcloud::HlsPlaylist> {
        const auto resp = http_.get(m3u8Url, {}, &cancelNetwork_);
        if (!resp.ok()) {
            return std::nullopt;
        }
        auto pl = soundcloud::parseM3u8(resp.body, m3u8Url);
        if (pl.isMasterPlaylist && !pl.variantUrl.empty()) {
            const auto varResp = http_.get(pl.variantUrl, {}, &cancelNetwork_);
            if (!varResp.ok()) {
                return std::nullopt;
            }
            pl = soundcloud::parseM3u8(varResp.body, pl.variantUrl);
        }
        return pl;
    };

    auto playlistOpt = fetchPlaylist(stream.url);
    if ((!playlistOpt || playlistOpt->segments.empty()) && refreshCb) {
        cancelNetwork_.store(false);
        const auto refreshed = refreshCb();
        if (!refreshed.url.empty()) {
            playlistOpt = fetchPlaylist(refreshed.url);
        }
    }
    if (!playlistOpt || playlistOpt->segments.empty()) {
        if (!isCancelled(generation)) {
            std::scoped_lock lock(errorMutex_);
            errorMessage_ = "Failed to load HLS audio playlist";
            state_.store(PlaybackState::Error);
        }
        return;
    }

    soundcloud::HlsPlaylist playlist = std::move(*playlistOpt);
    if (playlist.totalDurationSec > 0.0) {
        durationSec_.store(playlist.totalDurationSec);
    }

    std::vector<uint8_t> initBytes;
    if (!playlist.initMapUrl.empty()) {
        auto initResp = http_.getBinary(playlist.initMapUrl, {}, &cancelNetwork_);
        if (!initResp.ok() && refreshCb && !isCancelled(generation)) {
            cancelNetwork_.store(false);
            const auto refreshed = refreshCb();
            if (!refreshed.url.empty()) {
                if (auto newPl = fetchPlaylist(refreshed.url)) {
                    if (!newPl->segments.empty()) {
                        playlist = std::move(*newPl);
                        if (!playlist.initMapUrl.empty()) {
                            initResp = http_.getBinary(playlist.initMapUrl, {}, &cancelNetwork_);
                        }
                    }
                }
            }
        }
        if (!initResp.ok()) {
            if (!isCancelled(generation)) {
                std::scoped_lock lock(errorMutex_);
                errorMessage_ = "Failed to download HLS init segment";
                state_.store(PlaybackState::Error);
            }
            return;
        }
        initBytes = initResp.data;
    }

    const bool isMp4 = !initBytes.empty() || stream.mimeType.find("mp4") != std::string::npos;

    size_t segIndex = 0;
    size_t skipFramesInSeg = 0;

    // Prefetch helper for the next segment to eliminate gap pauses between segments
    std::future<soundcloud::HttpBinaryResponse> prefetchFuture;
    size_t prefetchedIndex = static_cast<size_t>(-1);

    auto startPrefetch = [&](size_t idx) {
        if (idx < playlist.segments.size() && prefetchedIndex != idx) {
            prefetchedIndex = idx;
            const std::string segUrl = playlist.segments[idx].url;
            prefetchFuture = std::async(std::launch::async, [this, segUrl]() {
                return http_.getBinary(segUrl, {}, &cancelNetwork_);
            });
        }
    };

    while (!isCancelled(generation)) {
        {
            std::scoped_lock lock(seekMutex_);
            if (hasPendingSeek_) {
                const double sec = pendingSeekSec_;
                hasPendingSeek_ = false;
                cancelNetwork_.store(false);
                ring_.clear();
                prefetchedIndex = static_cast<size_t>(-1);
                if (prefetchFuture.valid()) {
                    prefetchFuture.wait();
                }
                size_t targetSeg = 0;
                for (size_t i = 0; i < playlist.segments.size(); ++i) {
                    const auto& s = playlist.segments[i];
                    if (sec >= s.startSec && sec < s.startSec + s.durationSec) {
                        targetSeg = i;
                        break;
                    }
                    targetSeg = i;
                }
                segIndex = targetSeg;
                const double offsetInSeg = std::max(0.0, sec - playlist.segments[segIndex].startSec);
                skipFramesInSeg = static_cast<size_t>(offsetInSeg * kOutputSampleRate);
                seekBaseFrames_.store(static_cast<uint64_t>(sec * kOutputSampleRate));
                playedFrames_.store(0);
                state_.store(PlaybackState::Buffering);
            }
        }

        if (segIndex >= playlist.segments.size()) {
            if (ring_.availableReadFrames() == 0) {
                state_.store(PlaybackState::Ended);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            continue;
        }

        soundcloud::HttpBinaryResponse segResp;
        if (prefetchFuture.valid() && prefetchedIndex == segIndex) {
            segResp = prefetchFuture.get();
            prefetchedIndex = static_cast<size_t>(-1);
        } else {
            segResp = http_.getBinary(playlist.segments[segIndex].url, {}, &cancelNetwork_);
        }

        // Retry transient network hiccups or refresh expired signed CDN URLs seamlessly
        if ((segResp.statusCode == 0 || segResp.statusCode >= 500) && !isCancelled(generation)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(140));
            segResp = http_.getBinary(playlist.segments[segIndex].url, {}, &cancelNetwork_);
        }
        if ((segResp.statusCode == 401 || segResp.statusCode == 403 || segResp.statusCode == 404 || segResp.statusCode == 410) &&
            refreshCb && !isCancelled(generation)) {
            cancelNetwork_.store(false);
            const auto refreshed = refreshCb();
            if (!refreshed.url.empty()) {
                if (auto newPl = fetchPlaylist(refreshed.url)) {
                    if (!newPl->segments.empty()) {
                        playlist = std::move(*newPl);
                        if (!playlist.initMapUrl.empty()) {
                            auto newInit = http_.getBinary(playlist.initMapUrl, {}, &cancelNetwork_);
                            if (newInit.ok()) {
                                initBytes = std::move(newInit.data);
                            }
                        }
                        if (segIndex < playlist.segments.size()) {
                            segResp = http_.getBinary(playlist.segments[segIndex].url, {}, &cancelNetwork_);
                        }
                    }
                }
            }
        }

        if (isCancelled(generation)) {
            break;
        }

        // Check if seek cancelled the download
        {
            std::scoped_lock lock(seekMutex_);
            if (hasPendingSeek_) {
                continue;
            }
        }

        if (!segResp.ok() || segResp.data.empty()) {
            std::scoped_lock lock(errorMutex_);
            errorMessage_ = segResp.error.empty()
                                ? ("Segment HTTP " + std::to_string(segResp.statusCode))
                                : segResp.error;
            state_.store(PlaybackState::Error);
            break;
        }

        // Start prefetching next segment immediately while decoding current segment
        if (segIndex + 1 < playlist.segments.size()) {
            startPrefetch(segIndex + 1);
        }

        std::vector<float> decodedFrames;
        bool decodedOk = false;
        if (isMp4) {
            std::vector<uint8_t> combined;
            combined.reserve(initBytes.size() + segResp.data.size());
            combined.insert(combined.end(), initBytes.begin(), initBytes.end());
            combined.insert(combined.end(), segResp.data.begin(), segResp.data.end());
            decodedOk = decodeFmp4SegmentToStereo44k(combined, decodedFrames);
        } else {
            decodedOk = decodeMemoryMp3ToStereo44k(segResp.data, decodedFrames);
        }

        if (!decodedOk || decodedFrames.empty()) {
            std::scoped_lock lock(errorMutex_);
            errorMessage_ = "Failed to decode HLS audio segment";
            state_.store(PlaybackState::Error);
            break;
        }

        const size_t totalDecodedFrames = decodedFrames.size() / kOutputChannels;
        const size_t startFrame = std::min(skipFramesInSeg, totalDecodedFrames);
        skipFramesInSeg = 0;

        if (startFrame < totalDecodedFrames) {
            pushFramesWait(
                generation,
                decodedFrames.data() + startFrame * kOutputChannels,
                totalDecodedFrames - startFrame);
        }

        if (state_.load() == PlaybackState::Buffering && ring_.availableReadFrames() > 0) {
            state_.store(PlaybackState::Playing);
        }
        ++segIndex;
    }

    if (prefetchFuture.valid()) {
        cancelNetwork_.store(true);
        prefetchFuture.wait();
    }
}

}  // namespace our::audio
