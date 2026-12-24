#include "core/PlaybackQueue.hpp"

#include <algorithm>
#include <numeric>
#include <random>
#include <unordered_set>

namespace our::core {

void PlaybackQueue::setQueue(std::vector<Track> tracks, int startIndex) {
    std::scoped_lock lock(mutex_);
    tracks_ = std::move(tracks);
    if (tracks_.empty()) {
        currentIndex_ = -1;
        shuffleOrder_.clear();
        shuffleCursor_ = -1;
        return;
    }
    if (startIndex < 0 || startIndex >= static_cast<int>(tracks_.size())) {
        startIndex = 0;
    }
    currentIndex_ = startIndex;
    if (shuffle_) {
        rebuildShuffleOrderLocked();
    }
}

void PlaybackQueue::enqueueNext(const Track& track) {
    std::scoped_lock lock(mutex_);
    if (tracks_.empty()) {
        tracks_.push_back(track);
        currentIndex_ = 0;
        if (shuffle_) {
            rebuildShuffleOrderLocked();
        }
        return;
    }
    const size_t insertPos = static_cast<size_t>(std::clamp(currentIndex_ + 1, 0, static_cast<int>(tracks_.size())));
    tracks_.insert(tracks_.begin() + static_cast<ptrdiff_t>(insertPos), track);
    if (shuffle_) {
        rebuildShuffleOrderLocked();
    }
}

std::vector<Track> PlaybackQueue::appendBatch(const std::vector<Track>& tracks) {
    std::scoped_lock lock(mutex_);
    std::unordered_set<int64_t> existing;
    existing.reserve(tracks_.size() + tracks.size());
    for (const auto& t : tracks_) {
        if (t.id > 0) {
            existing.insert(t.id);
        }
    }

    std::vector<Track> added;
    for (const auto& t : tracks) {
        if (t.id <= 0 || !existing.insert(t.id).second) {
            continue;
        }
        tracks_.push_back(t);
        added.push_back(t);
        if (shuffle_) {
            shuffleOrder_.push_back(tracks_.size() - 1);
        }
    }
    if (!tracks_.empty() && currentIndex_ < 0) {
        currentIndex_ = 0;
        if (shuffle_ && shuffleOrder_.empty()) {
            rebuildShuffleOrderLocked();
        }
    }
    return added;
}

size_t PlaybackQueue::remainingCount() const {
    std::scoped_lock lock(mutex_);
    if (tracks_.empty() || currentIndex_ < 0) {
        return 0;
    }
    if (shuffle_) {
        if (shuffleCursor_ < 0 || shuffleCursor_ >= static_cast<int>(shuffleOrder_.size())) {
            return 0;
        }
        return shuffleOrder_.size() - static_cast<size_t>(shuffleCursor_) - 1;
    }
    if (currentIndex_ >= static_cast<int>(tracks_.size())) {
        return 0;
    }
    return tracks_.size() - static_cast<size_t>(currentIndex_) - 1;
}

void PlaybackQueue::enqueueBack(const Track& track) {
    std::scoped_lock lock(mutex_);
    tracks_.push_back(track);
    if (currentIndex_ < 0) {
        currentIndex_ = 0;
    }
    if (shuffle_) {
        shuffleOrder_.push_back(tracks_.size() - 1);
    }
}

bool PlaybackQueue::removeAt(size_t index) {
    std::scoped_lock lock(mutex_);
    if (index >= tracks_.size()) {
        return false;
    }
    tracks_.erase(tracks_.begin() + static_cast<ptrdiff_t>(index));
    if (tracks_.empty()) {
        currentIndex_ = -1;
        shuffleOrder_.clear();
        shuffleCursor_ = -1;
        return true;
    }
    if (static_cast<int>(index) < currentIndex_) {
        --currentIndex_;
    } else if (static_cast<int>(index) == currentIndex_) {
        if (currentIndex_ >= static_cast<int>(tracks_.size())) {
            currentIndex_ = static_cast<int>(tracks_.size()) - 1;
        }
    }
    if (shuffle_) {
        rebuildShuffleOrderLocked();
    }
    return true;
}

bool PlaybackQueue::moveItem(size_t fromIndex, size_t toIndex) {
    std::scoped_lock lock(mutex_);
    if (fromIndex >= tracks_.size() || toIndex >= tracks_.size() || fromIndex == toIndex) {
        return false;
    }
    Track moved = std::move(tracks_[fromIndex]);
    tracks_.erase(tracks_.begin() + static_cast<ptrdiff_t>(fromIndex));
    tracks_.insert(tracks_.begin() + static_cast<ptrdiff_t>(toIndex), std::move(moved));

    if (currentIndex_ >= 0) {
        const size_t cur = static_cast<size_t>(currentIndex_);
        if (cur == fromIndex) {
            currentIndex_ = static_cast<int>(toIndex);
        } else if (fromIndex < cur && cur <= toIndex) {
            --currentIndex_;
        } else if (toIndex <= cur && cur < fromIndex) {
            ++currentIndex_;
        }
    }
    if (shuffle_) {
        rebuildShuffleOrderLocked();
    }
    return true;
}

void PlaybackQueue::clear() {
    std::scoped_lock lock(mutex_);
    tracks_.clear();
    shuffleOrder_.clear();
    currentIndex_ = -1;
    shuffleCursor_ = -1;
}

std::optional<Track> PlaybackQueue::current() const {
    std::scoped_lock lock(mutex_);
    if (currentIndex_ < 0 || currentIndex_ >= static_cast<int>(tracks_.size())) {
        return std::nullopt;
    }
    return tracks_[static_cast<size_t>(currentIndex_)];
}

std::optional<Track> PlaybackQueue::jumpTo(size_t index) {
    std::scoped_lock lock(mutex_);
    if (index >= tracks_.size()) {
        return std::nullopt;
    }
    currentIndex_ = static_cast<int>(index);
    if (shuffle_) {
        auto it = std::find(shuffleOrder_.begin(), shuffleOrder_.end(), index);
        if (it != shuffleOrder_.end()) {
            shuffleCursor_ = static_cast<int>(std::distance(shuffleOrder_.begin(), it));
        } else {
            rebuildShuffleOrderLocked();
        }
    }
    return tracks_[index];
}

std::optional<Track> PlaybackQueue::next(bool manualSkip) {
    std::scoped_lock lock(mutex_);
    if (tracks_.empty()) {
        return std::nullopt;
    }
    if (!manualSkip && repeat_ == RepeatMode::One && currentIndex_ >= 0) {
        return tracks_[static_cast<size_t>(currentIndex_)];
    }

    if (shuffle_) {
        if (shuffleOrder_.size() != tracks_.size()) {
            rebuildShuffleOrderLocked();
        }
        if (shuffleCursor_ + 1 < static_cast<int>(shuffleOrder_.size())) {
            ++shuffleCursor_;
            currentIndex_ = static_cast<int>(shuffleOrder_[static_cast<size_t>(shuffleCursor_)]);
            return tracks_[static_cast<size_t>(currentIndex_)];
        }
        if (repeat_ == RepeatMode::All || (manualSkip && repeat_ == RepeatMode::One)) {
            rebuildShuffleOrderLocked();
            shuffleCursor_ = 0;
            currentIndex_ = static_cast<int>(shuffleOrder_[0]);
            return tracks_[static_cast<size_t>(currentIndex_)];
        }
        return std::nullopt;
    }

    if (currentIndex_ + 1 < static_cast<int>(tracks_.size())) {
        ++currentIndex_;
        return tracks_[static_cast<size_t>(currentIndex_)];
    }
    if (repeat_ == RepeatMode::All || (manualSkip && repeat_ == RepeatMode::One)) {
        currentIndex_ = 0;
        return tracks_[0];
    }
    return std::nullopt;
}

std::optional<Track> PlaybackQueue::previous() {
    std::scoped_lock lock(mutex_);
    if (tracks_.empty()) {
        return std::nullopt;
    }
    if (shuffle_) {
        if (shuffleCursor_ > 0) {
            --shuffleCursor_;
            currentIndex_ = static_cast<int>(shuffleOrder_[static_cast<size_t>(shuffleCursor_)]);
            return tracks_[static_cast<size_t>(currentIndex_)];
        }
        if (repeat_ == RepeatMode::All && !shuffleOrder_.empty()) {
            shuffleCursor_ = static_cast<int>(shuffleOrder_.size()) - 1;
            currentIndex_ = static_cast<int>(shuffleOrder_[static_cast<size_t>(shuffleCursor_)]);
            return tracks_[static_cast<size_t>(currentIndex_)];
        }
        return tracks_[static_cast<size_t>(std::max(0, currentIndex_))];
    }

    if (currentIndex_ > 0) {
        --currentIndex_;
    } else if (repeat_ == RepeatMode::All) {
        currentIndex_ = static_cast<int>(tracks_.size()) - 1;
    }
    return tracks_[static_cast<size_t>(currentIndex_)];
}

void PlaybackQueue::setShuffle(bool enabled) {
    std::scoped_lock lock(mutex_);
    if (shuffle_ == enabled) {
        return;
    }
    shuffle_ = enabled;
    if (shuffle_) {
        rebuildShuffleOrderLocked();
    } else {
        shuffleOrder_.clear();
        shuffleCursor_ = -1;
    }
}

bool PlaybackQueue::shuffle() const {
    std::scoped_lock lock(mutex_);
    return shuffle_;
}

void PlaybackQueue::setRepeat(RepeatMode mode) {
    std::scoped_lock lock(mutex_);
    repeat_ = mode;
}

RepeatMode PlaybackQueue::repeat() const {
    std::scoped_lock lock(mutex_);
    return repeat_;
}

void PlaybackQueue::updateTrackLike(int64_t trackId, bool liked) {
    std::scoped_lock lock(mutex_);
    for (auto& t : tracks_) {
        if (t.id == trackId) {
            t.liked = liked;
        }
    }
}

void PlaybackQueue::updateTrackRepost(int64_t trackId, bool reposted) {
    std::scoped_lock lock(mutex_);
    for (auto& t : tracks_) {
        if (t.id == trackId) {
            t.reposted = reposted;
        }
    }
}

void PlaybackQueue::updateTrackOffline(int64_t trackId, bool offlineCached) {
    std::scoped_lock lock(mutex_);
    for (auto& t : tracks_) {
        if (t.id == trackId) {
            t.offlineCached = offlineCached;
        }
    }
}

QueueSnapshot PlaybackQueue::snapshot() const {
    std::scoped_lock lock(mutex_);
    return QueueSnapshot{tracks_, currentIndex_, shuffle_, repeat_};
}

void PlaybackQueue::rebuildShuffleOrderLocked() {
    shuffleOrder_.resize(tracks_.size());
    std::iota(shuffleOrder_.begin(), shuffleOrder_.end(), 0);
    if (tracks_.size() <= 1) {
        shuffleCursor_ = tracks_.empty() ? -1 : 0;
        return;
    }
    std::random_device rd;
    std::mt19937 rng(rd());
    std::shuffle(shuffleOrder_.begin(), shuffleOrder_.end(), rng);

    if (currentIndex_ >= 0 && currentIndex_ < static_cast<int>(tracks_.size())) {
        auto it = std::find(shuffleOrder_.begin(), shuffleOrder_.end(), static_cast<size_t>(currentIndex_));
        if (it != shuffleOrder_.end() && it != shuffleOrder_.begin()) {
            std::iter_swap(shuffleOrder_.begin(), it);
        }
        shuffleCursor_ = 0;
    } else {
        shuffleCursor_ = -1;
    }
}

}  // namespace our::core
