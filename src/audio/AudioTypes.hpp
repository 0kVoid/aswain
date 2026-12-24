#pragma once

#include <cstdint>
#include <string>

namespace our::audio {

enum class PlaybackState {
    Idle,
    Buffering,
    Playing,
    Paused,
    Ended,
    Error
};

struct AudioDeviceInfo {
    std::string id;
    std::string name;
    bool isDefault = false;
};

struct PlaybackProgress {
    PlaybackState state = PlaybackState::Idle;
    double positionSec = 0.0;
    double durationSec = 0.0;
    double bufferedSec = 0.0;
    std::string errorMessage;
};

struct DjDeckProgress {
    bool loaded = false;
    bool playing = false;
    PlaybackState state = PlaybackState::Idle;
    double positionSec = 0.0;
    double durationSec = 0.0;
    double bufferedSec = 0.0;
    double cueSec = 0.0;
    float tempoRatio = 1.0f;
    bool preservePitch = true;
    float fader = 1.0f;
    float trim = 1.0f;
    float eqLowDb = 0.0f;
    float eqMidDb = 0.0f;
    float eqHighDb = 0.0f;
    float filterNorm = 0.0f;  // -1.0 (LPF) .. 0.0 (bypass) .. +1.0 (HPF)
    float vuLevel = 0.0f;
    std::string errorMessage;
};

struct DjMixerProgress {
    bool active = false;
    float crossfader = 0.5f;   // 0.0 = Deck A, 0.5 = Center, 1.0 = Deck B
    bool sharpCut = false;
    DjDeckProgress deckA;
    DjDeckProgress deckB;
};

}  // namespace our::audio
