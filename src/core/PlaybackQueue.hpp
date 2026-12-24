#pragma once

#include "core/Models.hpp"

#include <mutex>
#include <optional>
#include <vector>

namespace our::core {

enum class RepeatMode {
    Off,
    All,
    One
};

struct QueueSnapshot {
    std::vector<Track> tracks;
    int currentIndex = -1;
    bool shuffle = false;
    RepeatMode repeat = RepeatMode::Off;
};

class PlaybackQueue {
public:
    void setQueue(std::vector<Track> tracks, int startIndex = 0);
    std::vector<Track> appendBatch(const std::vector<Track>& tracks);
    void enqueueNext(const Track& track);
    void enqueueBack(const Track& track);
    bool removeAt(size_t index);
    bool moveItem(size_t fromIndex, size_t toIndex);
    void clear();

    [[nodiscard]] size_t remainingCount() const;

    std::optional<Track> current() const;
    std::optional<Track> jumpTo(size_t index);
    std::optional<Track> next(bool manualSkip = false);
    std::optional<Track> previous();

    void setShuffle(bool enabled);
    [[nodiscard]] bool shuffle() const;

    void setRepeat(RepeatMode mode);
    [[nodiscard]] RepeatMode repeat() const;

    void updateTrackLike(int64_t trackId, bool liked);
    void updateTrackRepost(int64_t trackId, bool reposted);
    void updateTrackOffline(int64_t trackId, bool offlineCached);

    [[nodiscard]] QueueSnapshot snapshot() const;

private:
    void rebuildShuffleOrderLocked();

    mutable std::mutex mutex_;
    std::vector<Track> tracks_;
    std::vector<size_t> shuffleOrder_;
    int currentIndex_ = -1;
    int shuffleCursor_ = -1;
    bool shuffle_ = false;
    RepeatMode repeat_ = RepeatMode::Off;
};

}  // namespace our::core
