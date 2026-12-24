package com.aswain.mobile

import kotlin.math.max
import kotlin.random.Random

data class QueueSnapshot(
    val tracks: List<Track>,
    val currentIndex: Int,
    val shuffle: Boolean,
    val repeat: String,
)

/** Mirrors the desktop PlaybackQueue: linear list + shuffle order + repeat mode. */
class QueueState {
    val tracks = ArrayList<Track>()
    var currentIndex = -1
        private set
    var shuffle = false
        private set
    var repeat = "off"
        private set
    private val shuffleOrder = ArrayList<Int>()
    private var shuffleCursor = -1

    private fun rebuildShuffleOrder() {
        shuffleOrder.clear()
        for (i in tracks.indices) shuffleOrder.add(i)
        if (tracks.size <= 1) {
            shuffleCursor = if (tracks.isEmpty()) -1 else 0
            return
        }
        shuffleOrder.shuffle(Random.Default)
        if (currentIndex in tracks.indices) {
            val pos = shuffleOrder.indexOf(currentIndex)
            if (pos > 0) {
                val tmp = shuffleOrder[0]
                shuffleOrder[0] = shuffleOrder[pos]
                shuffleOrder[pos] = tmp
            }
            shuffleCursor = 0
        } else {
            shuffleCursor = -1
        }
    }

    fun setQueue(newTracks: List<Track>, startIndex: Int) {
        tracks.clear()
        tracks.addAll(newTracks)
        if (tracks.isEmpty()) {
            currentIndex = -1
            shuffleOrder.clear()
            shuffleCursor = -1
            return
        }
        currentIndex = if (startIndex !in tracks.indices) 0 else startIndex
        if (shuffle) rebuildShuffleOrder()
    }

    fun setShuffle(enabled: Boolean) {
        if (shuffle == enabled) return
        shuffle = enabled
        if (shuffle) {
            rebuildShuffleOrder()
        } else {
            shuffleOrder.clear()
            shuffleCursor = -1
        }
    }

    fun setRepeat(mode: String) {
        if (mode == "off" || mode == "all" || mode == "one") repeat = mode
    }

    fun enqueueNext(track: Track) {
        if (tracks.isEmpty()) {
            tracks.add(track)
            currentIndex = 0
            if (shuffle) rebuildShuffleOrder()
            return
        }
        val pos = (currentIndex + 1).coerceIn(0, tracks.size)
        tracks.add(pos, track)
        if (shuffle) rebuildShuffleOrder()
    }

    fun appendBatch(batch: List<Track>): List<Track> {
        val existing = tracks.map { it.id }.toHashSet()
        val added = ArrayList<Track>()
        for (t in batch) {
            if (t.id <= 0 || !existing.add(t.id)) continue
            tracks.add(t)
            added.add(t)
            if (shuffle) shuffleOrder.add(tracks.size - 1)
        }
        if (tracks.isNotEmpty() && currentIndex < 0) {
            currentIndex = 0
            if (shuffle && shuffleOrder.isEmpty()) rebuildShuffleOrder()
        }
        return added
    }

    fun remainingCount(): Int {
        if (tracks.isEmpty() || currentIndex < 0) return 0
        if (shuffle) {
            if (shuffleCursor < 0 || shuffleCursor >= shuffleOrder.size) return 0
            return shuffleOrder.size - shuffleCursor - 1
        }
        return max(0, tracks.size - currentIndex - 1)
    }

    fun removeAt(index: Int): Boolean {
        if (index !in tracks.indices) return false
        tracks.removeAt(index)
        if (tracks.isEmpty()) {
            currentIndex = -1
            shuffleOrder.clear()
            shuffleCursor = -1
            return true
        }
        if (index < currentIndex) {
            currentIndex--
        } else if (index == currentIndex && currentIndex >= tracks.size) {
            currentIndex = tracks.size - 1
        }
        if (shuffle) rebuildShuffleOrder()
        return true
    }

    fun moveItem(fromIndex: Int, toIndex: Int): Boolean {
        if (fromIndex !in tracks.indices || toIndex !in tracks.indices || fromIndex == toIndex) return false
        val moved = tracks.removeAt(fromIndex)
        tracks.add(toIndex, moved)
        if (currentIndex >= 0) {
            val cur = currentIndex
            currentIndex = when {
                cur == fromIndex -> toIndex
                fromIndex < cur && cur <= toIndex -> cur - 1
                toIndex <= cur && cur < fromIndex -> cur + 1
                else -> cur
            }
        }
        if (shuffle) rebuildShuffleOrder()
        return true
    }

    fun clear() {
        tracks.clear()
        shuffleOrder.clear()
        currentIndex = -1
        shuffleCursor = -1
    }

    fun current(): Track? = if (currentIndex in tracks.indices) tracks[currentIndex] else null

    fun jumpTo(index: Int): Track? {
        if (index !in tracks.indices) return null
        currentIndex = index
        if (shuffle) {
            val pos = shuffleOrder.indexOf(index)
            if (pos >= 0) shuffleCursor = pos else rebuildShuffleOrder()
        }
        return tracks[index]
    }

    fun next(manualSkip: Boolean): Track? {
        if (tracks.isEmpty()) return null
        if (!manualSkip && repeat == "one" && currentIndex >= 0) return current()
        if (shuffle) {
            if (shuffleOrder.size != tracks.size) rebuildShuffleOrder()
            if (shuffleCursor + 1 < shuffleOrder.size) {
                shuffleCursor++
                currentIndex = shuffleOrder[shuffleCursor]
                return tracks[currentIndex]
            }
            if (repeat == "all" || (manualSkip && repeat == "one")) {
                rebuildShuffleOrder()
                shuffleCursor = 0
                currentIndex = shuffleOrder[0]
                return tracks[currentIndex]
            }
            return null
        }
        if (currentIndex + 1 < tracks.size) {
            currentIndex++
            return tracks[currentIndex]
        }
        if (repeat == "all" || (manualSkip && repeat == "one")) {
            currentIndex = 0
            return tracks[0]
        }
        return null
    }

    /** Non-mutating lookahead matching [next] for linear queues; null when unpredictable. */
    fun peekNext(manualSkip: Boolean): Track? {
        if (tracks.isEmpty()) return null
        if (!manualSkip && repeat == "one" && currentIndex >= 0) return current()
        if (shuffle) {
            if (shuffleOrder.size != tracks.size) return null
            if (shuffleCursor + 1 < shuffleOrder.size) return tracks[shuffleOrder[shuffleCursor + 1]]
            // Repeat-all reshuffles inside next(); let the normal end-of-track path handle it.
            return null
        }
        if (currentIndex + 1 < tracks.size) return tracks[currentIndex + 1]
        if (repeat == "all" || (manualSkip && repeat == "one")) return tracks[0]
        return null
    }

    fun previous(): Track? {
        if (tracks.isEmpty()) return null
        if (shuffle) {
            if (shuffleCursor > 0) {
                shuffleCursor--
                currentIndex = shuffleOrder[shuffleCursor]
                return tracks[currentIndex]
            }
            if (repeat == "all" && shuffleOrder.isNotEmpty()) {
                shuffleCursor = shuffleOrder.size - 1
                currentIndex = shuffleOrder[shuffleCursor]
                return tracks[currentIndex]
            }
            return tracks[max(0, currentIndex)]
        }
        if (currentIndex > 0) {
            currentIndex--
        } else if (repeat == "all") {
            currentIndex = tracks.size - 1
        }
        return tracks[max(0, currentIndex)]
    }

    fun snapshot(): QueueSnapshot = QueueSnapshot(ArrayList(tracks), currentIndex, shuffle, repeat)
}
