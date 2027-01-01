package com.aswain.mobile

import android.os.Handler
import android.os.Looper
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import okhttp3.OkHttpClient
import okhttp3.Request
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong

interface AppHost {
    fun launchAuth()
    fun clearWebViewData()
    fun openExternal(url: String)
    fun copyToClipboard(text: String)
    fun clearWebCache()
    fun readAuthCookies(): Pair<String, String> = Pair("", "")
    fun appVersionName(): String = ""
    fun isUiVisible(): Boolean = true
    fun updateTempDir(): File? = null
    fun installUpdateApk(path: String) {}
}

data class AppSettings(
    var volume: Float = 0.85f,
    var muted: Boolean = false,
    var boostPercent: Int = 100,
    var eqPreset: String = "default",
    var eqBands: MutableList<Float> = MutableList(10) { 0f },
    var playbackSpeed: Float = 1.0f,
    var preservePitch: Boolean = true,
    var reverbPercent: Int = 0,
    var normalizeVolume: Boolean = false,
    var crossfadeSeconds: Int = 0,
    var audioDeviceId: String = "",
    var language: String = "ru",
    var accentColor: String = "#ff5500",
    var themeSurface: String = "espresso",
    var cacheMaxMb: Int = 128,
    var globalMediaKeys: Boolean = true,
    var minimizeToTray: Boolean = true,
    var customHotkeysEnabled: Boolean = true,
    var hkPlayPause: String = "Ctrl+Alt+P",
    var hkNext: String = "Ctrl+Alt+Right",
    var hkPrev: String = "Ctrl+Alt+Left",
    var hkLike: String = "Ctrl+Alt+L",
    var hkMiniMode: String = "Ctrl+Alt+M",
    var discordRpc: Boolean = true,
    var discordClientId: String = "1583897862448615487",
    var networkMode: String = "auto",
    var customProxy: String = "",
) {
    fun toJson(): JSONObject = JSONObject()
        .put("volume", volume.toDouble())
        .put("muted", muted)
        .put("boostPercent", boostPercent)
        .put("eqPreset", eqPreset)
        .put("eqBands", floatsToJsonArray(eqBands))
        .put("playbackSpeed", playbackSpeed.toDouble())
        .put("preservePitch", preservePitch)
        .put("reverbPercent", reverbPercent)
        .put("normalizeVolume", normalizeVolume)
        .put("crossfadeSeconds", crossfadeSeconds)
        .put("audioDeviceId", audioDeviceId)
        .put("language", language)
        .put("accentColor", accentColor)
        .put("themeSurface", themeSurface)
        .put("cacheMaxMb", cacheMaxMb)
        .put("globalMediaKeys", globalMediaKeys)
        .put("minimizeToTray", minimizeToTray)
        .put("customHotkeysEnabled", customHotkeysEnabled)
        .put("hkPlayPause", hkPlayPause)
        .put("hkNext", hkNext)
        .put("hkPrev", hkPrev)
        .put("hkLike", hkLike)
        .put("hkMiniMode", hkMiniMode)
        .put("discordRpc", discordRpc)
        .put("discordClientId", discordClientId)
        .put("networkMode", networkMode)
        .put("customProxy", customProxy)

    fun dspJson(): JSONObject = JSONObject()
        .put("boostPercent", boostPercent)
        .put("eqPreset", eqPreset)
        .put("eqBands", floatsToJsonArray(eqBands))
        .put("playbackSpeed", playbackSpeed.toDouble())
        .put("preservePitch", preservePitch)
        .put("reverbPercent", reverbPercent)
        .put("normalizeVolume", normalizeVolume)
        .put("crossfadeSeconds", crossfadeSeconds)

    companion object {
        private val DEFAULT_BANDS = floatArrayOf(0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f)
        val BASS = listOf(7.5f, 8.5f, 4.5f, 1.0f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f, 1.5f)
        val VOICE = listOf(-6.0f, -4.0f, -1.5f, 0.5f, 1.5f, 3.0f, 5.5f, 4.0f, 2.5f, 1.5f)
        val CLUB = listOf(5.5f, 7.5f, 4.0f, 0.0f, -1.0f, 0.0f, 1.5f, 3.0f, 4.0f, 4.0f)

        fun presetBands(name: String): List<Float> = when (name) {
            "bass" -> BASS
            "voice" -> VOICE
            "club" -> CLUB
            else -> DEFAULT_BANDS.toList()
        }

        fun fromJson(raw: String): AppSettings {
            val s = AppSettings()
            if (raw.isEmpty()) return s
            try {
                val j = JSONObject(raw)
                if (j.has("volume")) s.volume = j.dbl("volume", 0.85).toFloat().coerceIn(0f, 1f)
                s.muted = j.bool("muted", false)
                s.boostPercent = j.i64("boostPercent", 100).toInt().coerceIn(0, 600)
                val ep = j.str("eqPreset", "default")
                if (ep in listOf("default", "voice", "bass", "club", "custom")) s.eqPreset = ep
                val bands = j.arr("eqBands")
                if (bands != null && bands.length() == 10) {
                    for (i in 0 until 10) s.eqBands[i] = bands.optDouble(i, 0.0).toFloat()
                } else if (s.eqPreset != "custom") {
                    s.eqBands = presetBands(s.eqPreset).toMutableList()
                }
                s.playbackSpeed = j.dbl("playbackSpeed", 1.0).toFloat().coerceIn(0.5f, 1.5f)
                s.preservePitch = j.bool("preservePitch", true)
                s.reverbPercent = j.i64("reverbPercent", 0).toInt().coerceIn(0, 100)
                s.normalizeVolume = j.bool("normalizeVolume", false)
                s.crossfadeSeconds = j.i64("crossfadeSeconds", 0).toInt().coerceIn(0, 8)
                s.audioDeviceId = j.str("audioDeviceId", "")
                val lang = j.str("language", "ru")
                if (lang == "ru" || lang == "en") s.language = lang
                val ac = j.str("accentColor", "#ff5500")
                if (Regex("^#[0-9a-fA-F]{6}$").matches(ac)) s.accentColor = ac
                val surf = j.str("themeSurface", "espresso")
                if (surf in listOf("espresso", "graphite", "rose", "oled")) s.themeSurface = surf
                s.cacheMaxMb = j.i64("cacheMaxMb", 128).toInt().coerceIn(16, 2048)
                s.globalMediaKeys = j.bool("globalMediaKeys", true)
                s.minimizeToTray = j.bool("minimizeToTray", true)
                s.customHotkeysEnabled = j.bool("customHotkeysEnabled", true)
                s.hkPlayPause = j.str("hkPlayPause", s.hkPlayPause)
                s.hkNext = j.str("hkNext", s.hkNext)
                s.hkPrev = j.str("hkPrev", s.hkPrev)
                s.hkLike = j.str("hkLike", s.hkLike)
                s.hkMiniMode = j.str("hkMiniMode", s.hkMiniMode)
                s.discordRpc = j.bool("discordRpc", true)
                s.discordClientId = j.str("discordClientId", s.discordClientId)
                val nm = j.str("networkMode", "auto")
                if (nm in listOf("auto", "bypass", "direct", "custom")) s.networkMode = nm
                s.customProxy = j.str("customProxy", "")
            } catch (_: Exception) {
            }
            return s
        }
    }
}

internal fun floatsToJsonArray(values: Collection<Float>): JSONArray {
    val arr = JSONArray()
    for (v in values) arr.put(v.toDouble())
    return arr
}

internal fun tracksToJson(tracks: Collection<Track>): JSONArray {
    val arr = JSONArray()
    for (t in tracks) arr.put(t.toJson())
    return arr
}

internal fun playlistsToJson(playlists: Collection<Playlist>): JSONArray {
    val arr = JSONArray()
    for (p in playlists) arr.put(p.toJson(false))
    return arr
}

internal fun usersToJson(users: Collection<User>): JSONArray {
    val arr = JSONArray()
    for (u in users) arr.put(u.toJson())
    return arr
}

internal fun commentsToJson(comments: Collection<Comment>): JSONArray {
    val arr = JSONArray()
    for (c in comments) arr.put(c.toJson())
    return arr
}

internal fun mixesToJson(sections: Collection<MixSection>): JSONArray {
    val arr = JSONArray()
    for (s in sections) arr.put(s.toJson())
    return arr
}

internal fun trackFromUiPayload(item: JSONObject): Track? {
    val id = item.i64("id")
    if (id <= 0) return null
    return Track(
        id = id,
        urn = item.str("urn").ifEmpty { "soundcloud:tracks:$id" },
        title = item.str("title"),
        artistName = item.str("artistName"),
        artistId = item.i64("artistId"),
        artistAvatarUrl = item.str("artistAvatarUrl"),
        genre = item.str("genre"),
        description = item.str("description"),
        tagList = item.str("tagList"),
        createdAt = item.str("createdAt"),
        artworkUrl = item.str("artworkUrl"),
        waveformUrl = item.str("waveformUrl"),
        permalinkUrl = item.str("permalinkUrl"),
        durationMs = item.i64("durationMs"),
        fullDurationMs = item.i64("fullDurationMs", item.i64("durationMs")),
        playbackCount = item.i64("playbackCount"),
        likesCount = item.i64("likesCount"),
        repostsCount = item.i64("repostsCount"),
        commentCount = item.i64("commentCount"),
        policy = item.str("policy"),
        isSnipped = item.bool("isSnipped"),
        repostedBy = item.str("repostedBy"),
        liked = item.bool("liked"),
        reposted = item.bool("reposted"),
        offlineCached = item.bool("offlineCached"),
    )
}

class AppBackend(private val prefs: Prefs) {
    val api = SoundCloudApi(prefs)

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val mainHandler = Handler(Looper.getMainLooper())

    @Volatile
    private var emitter: ((String) -> Unit)? = null
    var host: AppHost? = null

    private val queue = QueueState()
    private val queueLock = Any()

    @Volatile
    private var settings: AppSettings = AppSettings.fromJson(prefs.settingsJson)
    private val settingsLock = Any()

    @Volatile
    var currentUser: User? = null
        private set

    @Volatile
    private var activeContext: PlaybackContext = PlaybackContext()
    @Volatile
    private var activeTrack: Track? = null
    @Volatile
    private var service: PlaybackService? = null
    @Volatile
    private var lastState: String = "idle"
    @Volatile
    private var lastPositionMs: Long = 0L
    @Volatile
    private var pendingSeekMs: Long = 0L

    private val playGen = AtomicLong(0)
    private val consecutiveErrors = AtomicInteger(0)
    private var crossfadePrepInFlight = false
    private var crossfadePreparedTrackId = -1L
    private var crossfadePreparedCodec = ""
    private var crossfadePreparedSnipped = false
    private val waveSeen = LinkedHashSet<Long>()
    private val waveRecent = ArrayDeque<Long>()
    private val waveRefillBusy = AtomicBoolean(false)
    private var waveMode = "taste"
    private var initialized = false
    private var lastMainTick = 0L

    private val lyricsLock = Any()
    private var lyricsRequest: JSONObject? = null
    private var lyricsKey = ""
    private var lyricsBase: JSONObject = JSONObject().put("state", "idle")
    private val lyricsCache = object : LinkedHashMap<String, JSONObject>(16, 0.75f, true) {
        override fun removeEldestEntry(eldest: MutableMap.MutableEntry<String, JSONObject>?): Boolean = size > 200
    }
    private val lyricsOffsets = HashMap<String, Double>()
    private val lyricsGen = AtomicLong(0)
    private val lyricsHttp = OkHttpClient.Builder()
        .connectTimeout(10, TimeUnit.SECONDS)
        .readTimeout(12, TimeUnit.SECONDS)
        .callTimeout(15, TimeUnit.SECONDS)
        .build()
    private val updateHttp = OkHttpClient.Builder()
        .connectTimeout(8, TimeUnit.SECONDS)
        .readTimeout(10, TimeUnit.SECONDS)
        .callTimeout(12, TimeUnit.SECONDS)
        .build()
    private val updateDownloadHttp = OkHttpClient.Builder()
        .connectTimeout(15, TimeUnit.SECONDS)
        .readTimeout(60, TimeUnit.SECONDS)
        .callTimeout(0, TimeUnit.MILLISECONDS)
        .build()
    @Volatile private var updateCheckStarted = false
    @Volatile private var updateApkUrl = ""
    @Volatile private var updateApkVersion = ""
    @Volatile private var updateApkSize = 0L
    private val updateDownloading = AtomicBoolean(false)

    init {
        api.onTokensRefreshed = { oldToken, newToken, newRefresh ->
            updateAccountTokens(oldToken, newToken, newRefresh)
            emitAccountsState()
        }
    }

    private fun updateAccountTokens(oldToken: String, newToken: String, newRefresh: String) {
        if (oldToken.isEmpty() || newToken.isEmpty()) return
        val arr = prefs.jsonArrayFromString(prefs.accountsJson)
        if (arr.length() == 0) return
        var changed = false
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            if (o.str("token") == oldToken) {
                o.put("token", newToken)
                if (newRefresh.isNotEmpty()) o.put("refreshToken", newRefresh)
                if (o.str("clientId").isEmpty() && api.clientId.isNotEmpty()) o.put("clientId", api.clientId)
                changed = true
            }
        }
        if (changed) prefs.accountsJson = arr.toString()
    }

    // ------------------------------------------------------------- Infrastructure

    fun setEmitter(fn: ((String) -> Unit)?) {
        emitter = fn
    }

    fun emit(event: String, payload: JSONObject = JSONObject()) {
        val env = JSONObject().put("event", event).put("payload", payload)
        val text = env.toString()
        mainHandler.post { emitter?.invoke(text) }
    }

    private fun runOnMain(block: () -> Unit) {
        if (Looper.myLooper() == Looper.getMainLooper()) block() else mainHandler.post(block)
    }

    private fun toast(level: String, message: String) {
        if (message.isEmpty()) return
        emit("toast", JSONObject().put("level", level).put("message", message))
    }

    private fun ru(): Boolean = settings.language == "ru"

    private fun tr(ruText: String, enText: String): String = if (ru()) ruText else enText

    private fun persistSettings() {
        prefs.settingsJson = settings.toJson().toString()
    }

    @Volatile private var uiView: String = "discover"
    private var spectrumRunning = false
    private var spectrumWasNonZero = false
    private val spectrumRunnable = object : Runnable {
        override fun run() {
            if (!spectrumRunning) return
            val svc = service
            val uiVisible = host?.isUiVisible() ?: true
            if (svc != null && uiView == "now" && uiVisible) {
                val playingHint = lastState == "playing" || lastState == "buffering"
                if (playingHint || spectrumWasNonZero) {
                    val bars = svc.spectrumBars()
                    if (bars != null) {
                        var any = false
                        val arr = JSONArray()
                        for (v in bars) {
                            if (v > 0.002f) any = true
                            // 3 decimals is plenty for 168-200px tall bars and keeps bridge JSON short.
                            arr.put(Math.round(v * 1000.0) / 1000.0)
                        }
                        if (any || spectrumWasNonZero) {
                            spectrumWasNonZero = any
                            emit("spectrumUpdated", JSONObject().put("bars", arr))
                        }
                    } else {
                        spectrumWasNonZero = false
                    }
                }
            }
            mainHandler.postDelayed(this, 40L)
        }
    }

    fun attachService(svc: PlaybackService?) {
        service = svc
        if (svc != null) {
            svc.listener = serviceListener
            val s = settings
            svc.setVolume(if (s.muted) 0f else s.volume)
            svc.applyDsp(s)
            // The spectrum scene is desktop-only, so phones never start the FFT/push loop.
        }
    }

    fun detachService() {
        service?.listener = null
        service = null
        spectrumRunning = false
        spectrumWasNonZero = false
        mainHandler.removeCallbacks(spectrumRunnable)
    }

    // ---------------------------------------------------------- Playback service

    private val serviceListener = object : PlaybackService.Listener {
        override fun onPlaybackStateChanged(state: String) {
            if (state == "idle" || state == "ended") return
            lastState = state
            if (state == "paused") persistQueueState()
        }

        override fun onPlaybackEnded() {
            lastState = "ended"
            val next = synchronized(queueLock) { queue.next(false) }
            if (next != null) {
                playTrackObject(next)
                emitQueueState()
                maybeRefillWave()
            } else {
                lastState = "idle"
                val cur = synchronized(queueLock) { queue.current() }
                emit(
                    "playbackProgress",
                    JSONObject()
                        .put("state", "idle")
                        .put("positionSec", 0.0)
                        .put("durationSec", (cur?.durationMs ?: 0L) / 1000.0)
                        .put("bufferedSec", 0.0)
                        .put("errorMessage", "")
                )
            }
        }

        override fun onPlaybackFailed(message: String) {
            handlePlaybackError(message)
        }

        override fun onCrossfadePrep() {
            prepareCrossfadeNext()
        }

        override fun onCrossfadeStarted(track: Track) {
            commitCrossfadeTrack(track)
        }

        override fun onPositionTick(state: String, positionMs: Long, durationMs: Long, bufferedMs: Long) {
            if (state == "idle") return
            lastState = state
            lastPositionMs = positionMs
            val track = activeTrack ?: return
            // While the next track is still being resolved, the service may briefly report the old item.
            if (state == "playing" || state == "paused" || state == "buffering") {
                if (playGen.get() != 0L && state == "playing" && activeTrack == null) return
            }
            val durSec = if (durationMs > 0) durationMs / 1000.0 else track.durationMs / 1000.0
            emit(
                "playbackProgress",
                JSONObject()
                    .put("state", state)
                    .put("positionSec", positionMs / 1000.0)
                    .put("durationSec", durSec)
                    .put("bufferedSec", bufferedMs / 1000.0)
                    .put("errorMessage", "")
            )
        }
    }

    private fun codecLabel(resolved: ResolvedStream): String {
        val mime = resolved.mimeType.lowercase()
        if (resolved.protocol == "hls") {
            return if (mime.contains("mp4") || mime.contains("aac")) "HLS AAC · 44.1 kHz" else "HLS MP3 · 44.1 kHz"
        }
        return if (mime.contains("mp4") || mime.contains("aac")) "AAC · 44.1 kHz" else "MP3 · 44.1 kHz"
    }

    private fun emitNowPlaying(track: Track?, isSnipped: Boolean, codecLabel: String) {
        emit(
            "nowPlaying",
            JSONObject()
                .put("track", if (track != null) track.toJson() else JSONObject.NULL)
                .put("isSnipped", isSnipped)
                .put("codecLabel", codecLabel)
                .put("context", activeContext.toJson() ?: JSONObject.NULL)
        )
    }

    private fun emitProgress(state: String, positionSec: Double, durationSec: Double, bufferedSec: Double, error: String) {
        emit(
            "playbackProgress",
            JSONObject()
                .put("state", state)
                .put("positionSec", positionSec)
                .put("durationSec", durationSec)
                .put("bufferedSec", bufferedSec)
                .put("errorMessage", error)
        )
    }

    private fun emitQueueState() {
        val snap = synchronized(queueLock) { queue.snapshot() }
        emit(
            "queueUpdated",
            JSONObject()
                .put("tracks", tracksToJson(snap.tracks))
                .put("currentIndex", snap.currentIndex)
                .put("shuffle", snap.shuffle)
                .put("repeat", snap.repeat)
                .put("context", activeContext.toJson() ?: JSONObject.NULL)
        )
    }

    private fun persistQueueState() {
        try {
            val snap = synchronized(queueLock) { queue.snapshot() }
            val ctx = activeContext
            val posSec = when {
                pendingSeekMs > 0 -> pendingSeekMs / 1000.0
                lastState == "idle" || lastState == "ended" -> 0.0
                else -> lastPositionMs / 1000.0
            }
            val obj = JSONObject()
                .put("tracks", tracksToJson(snap.tracks))
                .put("currentIndex", snap.currentIndex)
                .put("shuffle", snap.shuffle)
                .put("repeat", snap.repeat)
                .put("positionSec", posSec)
                .put("context", ctx.toJson() ?: JSONObject.NULL)
            prefs.queueJson = obj.toString()
        } catch (_: Exception) {
        }
    }

    private fun emitWaveformAsync(track: Track, gen: Long) {
        if (track.waveformUrl.isEmpty()) return
        scope.launch {
            val wf = api.fetchWaveform(track.waveformUrl, 120)
            if (playGen.get() != gen || wf.samples.isEmpty()) return@launch
            emit(
                "waveformLoaded",
                JSONObject().put("trackId", track.id).put("samples", floatsToJsonArray(wf.samples))
            )
        }
    }

    private fun playCurrentInQueue() {
        val cur = synchronized(queueLock) { queue.current() }
        if (cur != null) playTrackObject(cur)
    }

    private fun playTrackObject(track: Track) {
        if (Looper.myLooper() != Looper.getMainLooper()) {
            mainHandler.post { playTrackObject(track) }
            return
        }
        val gen = playGen.incrementAndGet()
        crossfadePrepInFlight = false
        crossfadePreparedTrackId = -1L
        val ctx = activeContext
        synchronized(queueLock) {
            // make sure the playing entry is the same object the queue holds (keeps queue updates in sync)
            val idx = queue.tracks.indexOfFirst { it.id == track.id }
            if (idx >= 0) queue.tracks[idx] = track
        }
        service?.stopAndClear()
        activeTrack = track
        lastState = "buffering"
        lastPositionMs = 0L
        consecutiveErrors.set(0)
        emitNowPlaying(track, track.isSnipped, "")
        emitProgress("buffering", 0.0, track.durationMs / 1000.0, 0.0, "")
        scope.launch {
            var full = track
            var fetchedFresh = false
            if (full.transcodings.isEmpty()) {
                val cached = api.getCachedTrack(full.id)
                if (cached != null) {
                    if (full.liked) cached.liked = true
                    if (full.reposted) cached.reposted = true
                    full = cached
                } else {
                    val parsed = api.fetchTrackDetail(full.id)
                    if (parsed != null) {
                        if (full.liked) parsed.liked = true
                        if (full.reposted) parsed.reposted = true
                        full = parsed
                        fetchedFresh = true
                    }
                }
            }
            if (playGen.get() != gen) return@launch
            var resolved = api.resolveStream(full)
            if ((resolved.error.isNotEmpty() || resolved.url.isEmpty()) && !fetchedFresh) {
                if (playGen.get() != gen) return@launch
                val fresh = api.fetchTrackDetail(full.id)
                if (fresh != null) {
                    if (full.liked) fresh.liked = true
                    if (full.reposted) fresh.reposted = true
                    full = fresh
                    resolved = api.resolveStream(full)
                }
            }
            if (playGen.get() != gen) return@launch
            if (resolved.error.isNotEmpty() || resolved.url.isEmpty()) {
                handleResolveFailure(gen, full, resolved.error)
                return@launch
            }
            val fullFinal = full
            val resolvedFinal = resolved
            emitWaveformAsync(fullFinal, gen)
            runOnMain {
                if (playGen.get() != gen) return@runOnMain
                activeTrack = fullFinal
                synchronized(queueLock) {
                    val idx = queue.tracks.indexOfFirst { it.id == fullFinal.id }
                    if (idx >= 0) queue.tracks[idx] = fullFinal
                }
                emitNowPlaying(fullFinal, resolvedFinal.isSnipped, codecLabel(resolvedFinal))
                val startPos = pendingSeekMs
                pendingSeekMs = 0L
                val svc = service
                if (svc != null) {
                    svc.play(resolvedFinal, fullFinal, startPos)
                } else {
                    mainHandler.postDelayed({
                        if (playGen.get() == gen) {
                            service?.play(resolvedFinal, fullFinal, startPos)
                        }
                    }, 300)
                }
                consecutiveErrors.set(0)
                lastState = "buffering"
                persistQueueState()
            }
            api.recordPlay(fullFinal, ctx.urn)
            if (ctx.urn.isNotEmpty()) runOnMain { emitRecentMixesNow() }
        }
    }

    /**
     * Service asked for the upcoming track while the current one approaches the crossfade window.
     * Resolve it off the main thread; the result is preloaded silently by PlaybackService.
     */
    private fun prepareCrossfadeNext() {
        if (Looper.myLooper() != Looper.getMainLooper()) {
            mainHandler.post { prepareCrossfadeNext() }
            return
        }
        if (crossfadePrepInFlight) return
        if (settings.crossfadeSeconds <= 0) return
        val next = synchronized(queueLock) { queue.peekNext(false) } ?: return
        val gen = playGen.get()
        crossfadePrepInFlight = true
        scope.launch {
            try {
                var full = next
                var fetchedFresh = false
                if (full.transcodings.isEmpty()) {
                    val cached = api.getCachedTrack(full.id)
                    if (cached != null) {
                        if (full.liked) cached.liked = true
                        if (full.reposted) cached.reposted = true
                        full = cached
                    } else {
                        val parsed = api.fetchTrackDetail(full.id)
                        if (parsed != null) {
                            if (full.liked) parsed.liked = true
                            if (full.reposted) parsed.reposted = true
                            full = parsed
                            fetchedFresh = true
                        }
                    }
                }
                if (playGen.get() != gen) return@launch
                var resolved = api.resolveStream(full)
                if ((resolved.error.isNotEmpty() || resolved.url.isEmpty()) && !fetchedFresh) {
                    if (playGen.get() != gen) return@launch
                    val fresh = api.fetchTrackDetail(full.id)
                    if (fresh != null) {
                        if (full.liked) fresh.liked = true
                        if (full.reposted) fresh.reposted = true
                        full = fresh
                        resolved = api.resolveStream(full)
                    }
                }
                if (playGen.get() != gen) return@launch
                if (resolved.error.isNotEmpty() || resolved.url.isEmpty()) {
                    runOnMain { if (playGen.get() == gen) crossfadePrepInFlight = false }
                    return@launch
                }
                val fullFinal = full
                val resolvedFinal = resolved
                val codec = codecLabel(resolvedFinal)
                runOnMain {
                    if (playGen.get() != gen) return@runOnMain
                    val svc = service
                    if (svc != null && svc.hasMedia) {
                        crossfadePreparedTrackId = fullFinal.id
                        crossfadePreparedCodec = codec
                        crossfadePreparedSnipped = resolvedFinal.isSnipped
                        svc.prepareCrossfade(resolvedFinal, fullFinal)
                    }
                    crossfadePrepInFlight = false
                }
            } catch (_: Exception) {
                runOnMain { if (playGen.get() == gen) crossfadePrepInFlight = false }
            }
        }
    }

    /** Service switched playback to the preloaded next track; mirror that in queue/UI state. */
    private fun commitCrossfadeTrack(track: Track) {
        if (Looper.myLooper() != Looper.getMainLooper()) {
            mainHandler.post { commitCrossfadeTrack(track) }
            return
        }
        val wasPrepared = crossfadePreparedTrackId == track.id
        val codec = if (wasPrepared) crossfadePreparedCodec else ""
        val snipped = wasPrepared && crossfadePreparedSnipped
        crossfadePrepInFlight = false
        crossfadePreparedTrackId = -1L
        val gen = playGen.incrementAndGet()
        val ctx = activeContext
        synchronized(queueLock) {
            val expected = queue.peekNext(false)
            if (expected != null && expected.id == track.id) {
                queue.next(false)
            } else {
                val idx = queue.tracks.indexOfFirst { it.id == track.id }
                if (idx >= 0) queue.jumpTo(idx)
            }
            val idx = queue.tracks.indexOfFirst { it.id == track.id }
            if (idx >= 0) queue.tracks[idx] = track
        }
        activeTrack = track
        lastState = "playing"
        lastPositionMs = 0L
        consecutiveErrors.set(0)
        pendingSeekMs = 0L
        emitNowPlaying(track, snipped, codec)
        emitQueueState()
        persistQueueState()
        emitWaveformAsync(track, gen)
        maybeRefillWave()
        api.recordPlay(track, ctx.urn)
        if (ctx.urn.isNotEmpty()) runOnMain { emitRecentMixesNow() }
    }

    private fun handleResolveFailure(gen: Long, track: Track, error: String) {
        val errStreak = consecutiveErrors.incrementAndGet()
        val next = synchronized(queueLock) { if (queue.remainingCount() > 0) queue.next(false) else null }
        if (errStreak <= 3 && next != null) {
            runOnMain {
                if (playGen.get() != gen) return@runOnMain
                toast(
                    "info",
                    tr(
                        "Трек недоступен — включаем следующий",
                        "Track unavailable, skipping next" + (if (error.isEmpty()) "" else " ($error)")
                    )
                )
                playTrackObject(next)
                emitQueueState()
                maybeRefillWave()
            }
            return
        }
        runOnMain {
            if (playGen.get() != gen) return@runOnMain
            lastState = "error"
            service?.stopAndClear()
            toast("error", error.ifEmpty { tr("Поток трека недоступен", "Track stream unavailable") })
            emitProgress("error", 0.0, track.durationMs / 1000.0, 0.0, error)
            persistQueueState()
        }
    }

    private fun handlePlaybackError(message: String) {
        val errStreak = consecutiveErrors.incrementAndGet()
        val next = synchronized(queueLock) { if (queue.remainingCount() > 0) queue.next(false) else null }
        if (errStreak <= 3 && next != null) {
            toast("info", tr("Трек недоступен — включаем следующий", "Track unavailable, skipping next"))
            playTrackObject(next)
            emitQueueState()
            maybeRefillWave()
            return
        }
        lastState = "error"
        service?.stopAndClear()
        toast("error", message.ifEmpty { tr("Ошибка воспроизведения", "Playback error") })
        emitProgress("error", 0.0, (activeTrack?.durationMs ?: 0L) / 1000.0, 0.0, message)
    }

    private fun togglePlayPause() {
        runOnMain {
            val svc = service
            if (svc != null && svc.hasMedia && (lastState == "playing" || lastState == "buffering")) {
                svc.pause()
                lastState = "paused"
                persistQueueState()
            } else if (svc != null && svc.hasMedia && lastState == "paused") {
                svc.resume()
                lastState = "buffering"
            } else {
                playCurrentInQueue()
            }
        }
    }

    private fun nextTrack() {
        runOnMain {
            consecutiveErrors.set(0)
            val next = synchronized(queueLock) { queue.next(true) }
            if (next != null) {
                playTrackObject(next)
                emitQueueState()
                persistQueueState()
                maybeRefillWave()
            }
        }
    }

    private fun prevTrack() {
        runOnMain {
            val svc = service
            if (svc != null && svc.hasMedia && svc.positionMs > 4000) {
                svc.seekTo(0)
                return@runOnMain
            }
            consecutiveErrors.set(0)
            val prev = synchronized(queueLock) { queue.previous() }
            if (prev != null) {
                playTrackObject(prev)
                emitQueueState()
                persistQueueState()
            }
        }
    }

    private fun seekToSeconds(sec: Double) {
        runOnMain {
            val svc = service
            val target = sec.coerceAtLeast(0.0)
            if (svc != null && svc.hasMedia && lastState != "idle" && lastState != "ended" && lastState != "error") {
                svc.seekTo((target * 1000.0).toLong())
            } else {
                val at = activeTrack
                if (at != null) {
                    pendingSeekMs = (target * 1000.0).toLong()
                    lastPositionMs = pendingSeekMs
                    val dur = at.durationMs / 1000.0
                    lastState = "paused"
                    emitProgress("paused", minOf(target, if (dur > 0) dur else target), dur, 0.0, "")
                    persistQueueState()
                }
            }
        }
    }

    // ---------------------------------------------------------------- Bootstrap

    private fun handleInit() {
        restoreQueueIfNeeded()
        // Restore the last verified profile from the cached account so the UI starts signed in
        // even before /me answers (or when the phone is offline at launch).
        if (api.hasToken && currentUser == null && api.meUserId > 0) {
            currentUser = cachedAccountUser(api.meUserId)
        }
        // Older installs stored only the access token; recover the refresh cookie from the WebView
        // cookie jar once so the session can refresh itself instead of expiring after 24h.
        if (api.hasToken && api.refreshToken.isEmpty()) {
            val (cookieToken, cookieRefresh) = host?.readAuthCookies() ?: Pair("", "")
            if (cookieToken.isNotEmpty() && cookieRefresh.isNotEmpty() && cookieToken == api.token) {
                api.adoptRefreshToken(cookieToken, cookieRefresh)
            }
        }
        val s = settings
        val disliked = api.dislikedIdsSnapshot()
        emit(
            "bootstrap",
            JSONObject()
                .put("user", currentUser?.toJson() ?: JSONObject.NULL)
                .put("appVersion", appVersion())
                .put("settings", s.toJson())
                .put("audioDevices", JSONArray())
                .put("cacheBytes", 0L)
                .put("dislikedIds", JSONArray(disliked))
                .put("dislikedCount", disliked.size)
                .put("djMixEnabled", false)
        )
        emitNetworkStatus(false, 0)
        emit("offlineLoaded", JSONObject().put("tracks", JSONArray()).put("totalBytes", 0L))
        emitTasteProfile(savedTasteJson())
        emitCustomMixesState()
        emitAccountsState()

        if (!updateCheckStarted) {
            updateCheckStarted = true
            scope.launch {
                delay(4000)
                checkForUpdates(false)
            }
        }

        scope.launch {
            api.ensureClientId(false)
            var discoverLoaded = false
            if (api.hasToken) {
                val epochAtStart = api.sessionEpoch
                val check = api.verifySession()
                if (api.sessionEpoch != epochAtStart) {
                    // Account was switched/signed out while verification was in flight.
                } else if (check.user != null) {
                    val me = check.user
                    currentUser = me
                    upsertCurrentAccount(me)
                    emit("authUpdated", JSONObject().put("user", me.toJson()))
                    emitAccountsState()
                    val likedOk = api.refreshLikedIds()
                    api.refreshFollowedIds()
                    val repostedOk = api.refreshRepostedIds()
                    if (likedOk) emit("likedIdsSynced", JSONObject().put("ids", JSONArray(api.likedIdsSnapshot())))
                    if (likedOk || repostedOk) {
                        emit(
                            "socialIdsSynced",
                            JSONObject()
                                .put("followedArtistIds", JSONArray(api.followedIdsSnapshot()))
                                .put("repostedTrackIds", JSONArray(api.repostedIdsSnapshot()))
                        )
                    }
                    val at = activeTrack
                    if (at != null) {
                        at.liked = api.isTrackLikedLocal(at.id)
                        at.reposted = api.isTrackRepostedLocal(at.id)
                        updateQueueTrack(at.id) { q ->
                            q.liked = at.liked
                            q.reposted = at.reposted
                        }
                        emit(
                            "likeUpdated",
                            JSONObject()
                                .put("trackId", at.id)
                                .put("liked", at.liked)
                                .put("track", at.toJson())
                        )
                        emit("repostUpdated", JSONObject().put("trackId", at.id).put("reposted", at.reposted))
                    }
                    handleDiscover(false)
                    discoverLoaded = true
                } else if (check.authInvalid) {
                    // Only clear a token that is still rejected after client_id refresh and retries.
                    api.clearSession()
                    host?.clearWebViewData()
                    synchronized(waveSeen) {
                        waveSeen.clear()
                        waveRecent.clear()
                    }
                    currentUser = null
                    emit("authUpdated", JSONObject().put("user", JSONObject.NULL))
                    emitAccountsState()
                    toast("info", tr("Сессия SoundCloud истекла. Войдите снова.", "SoundCloud session expired. Please sign in again."))
                } else {
                    // Transient network/API failure: keep the token and cached profile instead of
                    // dropping the session. The next API call or periodic check will revalidate.
                    if (currentUser != null) {
                        emit("authUpdated", JSONObject().put("user", currentUser!!.toJson()))
                        emitAccountsState()
                    }
                }
            }
            // always load discover even without a session
            if (!discoverLoaded) handleDiscover(false)
            checkNetworkNow()
            startSessionWatch()
        }
    }

    private fun cachedAccountUser(id: Long): User? {
        if (id <= 0) return null
        val arr = prefs.jsonArrayFromString(prefs.accountsJson)
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            if (o.i64("id") == id) {
                return User(
                    id = id,
                    username = o.str("username"),
                    permalinkUrl = o.str("permalinkUrl"),
                    avatarUrl = o.str("avatarUrl"),
                )
            }
        }
        return null
    }

    @Volatile
    private var sessionWatchStarted = false

    /** Periodic silent token validation: expired tokens are surfaced, transient errors are ignored. */
    private fun startSessionWatch() {
        if (sessionWatchStarted) return
        sessionWatchStarted = true
        scope.launch {
            while (isActive) {
                delay(8 * 60 * 1000L)
                if (!api.hasToken) continue
                val beforeEpoch = api.sessionEpoch
                val check = api.verifySession()
                if (api.sessionEpoch != beforeEpoch) continue
                if (check.user != null) {
                    if (currentUser == null || currentUser?.id != check.user.id) {
                        currentUser = check.user
                        upsertCurrentAccount(check.user)
                        emitAuthState()
                    }
                } else if (check.authInvalid) {
                    api.clearSession()
                    host?.clearWebViewData()
                    synchronized(waveSeen) {
                        waveSeen.clear()
                        waveRecent.clear()
                    }
                    currentUser = null
                    emitAuthState()
                    toast("error", tr("Сессия SoundCloud истекла. Войдите снова.", "SoundCloud session expired. Please sign in again."))
                }
            }
        }
    }

    private fun restoreQueueIfNeeded() {
        if (synchronized(queueLock) { queue.tracks.isNotEmpty() }) return
        val raw = prefs.queueJson
        if (raw.isEmpty()) return
        try {
            val j = JSONObject(raw)
            val arr = j.arr("tracks") ?: return
            val tracks = ArrayList<Track>()
            for (i in 0 until arr.length()) {
                val o = arr.optJSONObject(i) ?: continue
                val t = Track.fromUiJson(o) ?: continue
                // merge with cached full track when possible
                val cached = api.getCachedTrack(t.id)
                if (cached != null) {
                    cached.liked = t.liked || cached.liked
                    cached.reposted = t.reposted || cached.reposted
                    tracks.add(cached)
                } else {
                    tracks.add(t)
                }
            }
            if (tracks.isEmpty()) return
            val idx = j.i64("currentIndex", 0).toInt().coerceIn(0, tracks.size - 1)
            synchronized(queueLock) {
                queue.setShuffle(j.bool("shuffle", false))
                queue.setRepeat(j.str("repeat", "off"))
                queue.setQueue(tracks, idx)
            }
            activeContext = PlaybackContext.fromJson(j.obj("context"))
            val cur = synchronized(queueLock) { queue.current() } ?: return
            activeTrack = cur
            lastState = "paused"
            pendingSeekMs = (j.dbl("positionSec", 0.0) * 1000.0).toLong().coerceAtLeast(0L)
            lastPositionMs = pendingSeekMs
            ifaceRestoreEmit(cur)
            if (activeContext.kind == "wave") {
                synchronized(waveSeen) { for (t in tracks) waveSeen.add(t.id) }
            }
            emitWaveformAsync(cur, playGen.get())
        } catch (_: Exception) {
        }
    }

    private fun ifaceRestoreEmit(cur: Track) {
        emitQueueState()
        emitNowPlaying(cur, cur.isSnipped, "")
        val durSec = cur.durationMs / 1000.0
        val posSec = minOf(pendingSeekMs / 1000.0, if (durSec > 0) durSec else pendingSeekMs / 1000.0)
        emitProgress("paused", posSec, durSec, 0.0, "")
    }

    // -------------------------------------------------------------- Discover etc.

    private fun handleDiscover(force: Boolean) {
        scope.launch {
            val data = api.fetchDiscover(force)
            emit(
                "discoverLoaded",
                JSONObject()
                    .put("sections", mixesToJson(data.sections))
                    .put("charts", tracksToJson(data.charts))
                    .put("error", data.error)
            )
            loadHistoryNow()
            emitRecentMixesNow()
        }
    }

    private fun loadHistoryNow() {
        val (tracks, err) = api.fetchPlayHistory()
        emit("historyLoaded", JSONObject().put("tracks", tracksToJson(tracks)).put("error", err))
    }

    private fun emitRecentMixesNow() {
        val mixes = api.fetchRecentMixes()
        emit("recentMixesLoaded", JSONObject().put("mixes", playlistsToJson(mixes)).put("error", ""))
        // refresh UI if discover is visible: UI handles recentMixesLoaded only when discover isn't loading
    }

    private fun savedTasteJson(): JSONObject {
        val raw = prefs.tasteJson
        if (raw.isNotEmpty()) {
            try {
                return JSONObject(raw)
            } catch (_: Exception) {
            }
        }
        return JSONObject()
            .put("updatedAtSec", 0L)
            .put("nextRefreshSec", 0L)
            .put("intervalHours", 12)
            .put("artists", JSONArray())
            .put("genres", JSONArray())
    }

    private fun emitTasteProfile(batch: WaveBatch) {
        val nowSec = System.currentTimeMillis() / 1000
        val obj = JSONObject()
            .put("updatedAtSec", nowSec)
            .put("nextRefreshSec", nowSec + 12 * 3600)
            .put("intervalHours", 12)
            .put("artists", JSONArray(batch.tasteArtists))
            .put("genres", JSONArray(batch.tasteGenres))
        prefs.tasteJson = obj.toString()
        emit("tasteProfileUpdated", obj)
    }

    private fun emitTasteProfile(saved: JSONObject) {
        emit("tasteProfileUpdated", saved)
    }

    private fun handleStream(nextHref: String, forceRefresh: Boolean) {
        scope.launch {
            val fc = api.fetchStream(nextHref, forceRefresh)
            emit(
                "streamLoaded",
                JSONObject()
                    .put("tracks", tracksToJson(fc.tracks))
                    .put("playlists", playlistsToJson(fc.playlists))
                    .put("nextHref", fc.nextHref)
                    .put("append", nextHref.isNotEmpty())
                    .put("error", fc.error)
            )
        }
    }

    private fun handleLikes(nextHref: String) {
        scope.launch {
            val fc = api.fetchLikes(nextHref)
            if (nextHref.isEmpty() && fc.error.isEmpty()) {
                emit("likedIdsSynced", JSONObject().put("ids", JSONArray(api.likedIdsSnapshot())))
                val at = activeTrack
                if (at != null) {
                    val syncedLike = api.isTrackLikedLocal(at.id)
                    if (syncedLike != at.liked) {
                        at.liked = syncedLike
                        updateQueueTrack(at.id) { it.liked = syncedLike }
                        emit("likeUpdated", JSONObject().put("trackId", at.id).put("liked", syncedLike))
                    }
                }
            }
            emit(
                "likesLoaded",
                JSONObject()
                    .put("tracks", tracksToJson(fc.tracks))
                    .put("nextHref", fc.nextHref)
                    .put("append", nextHref.isNotEmpty())
                    .put("error", fc.error)
            )
        }
    }

    private fun handleLibrary() {
        scope.launch {
            val (playlists, err) = api.fetchLibraryPlaylists()
            emit("libraryLoaded", JSONObject().put("playlists", playlistsToJson(playlists)).put("error", err))
        }
    }

    private fun handlePlaylist(id: Long, urn: String, permalinkUrl: String) {
        scope.launch {
            val (pl, err) = api.fetchPlaylistDetail(id, urn, permalinkUrl)
            if (pl == null) {
                emit("playlistLoaded", JSONObject().put("playlist", JSONObject.NULL).put("error", err))
            } else {
                emit("playlistLoaded", JSONObject().put("playlist", pl.toJson(true)).put("error", ""))
            }
        }
    }

    private fun handlePlayPlaylist(id: Long, urn: String, permalinkUrl: String) {
        scope.launch {
            val (pl, err) = api.fetchPlaylistDetail(id, urn, permalinkUrl)
            if (pl == null || pl.tracks.isEmpty()) {
                toast("error", err.ifEmpty { tr("Плейлист пуст или недоступен", "Playlist is empty or unavailable") })
                return@launch
            }
            api.recordMixPlay(pl)
            val ctx = PlaybackContext(
                kind = if (pl.isMix) "mix" else if (pl.isAlbum) "album" else "playlist",
                id = pl.id,
                urn = pl.urn,
                title = pl.title,
                permalinkUrl = pl.permalinkUrl,
            )
            runOnMain {
                activeContext = ctx
                synchronized(queueLock) {
                    queue.setQueue(pl.tracks, 0)
                }
                emitQueueState()
                playCurrentInQueue()
            }
            emitRecentMixesNow()
        }
    }

    private fun handleArtist(userId: Long) {
        scope.launch {
            val data = api.fetchUserDetail(userId)
            emit(
                "artistLoaded",
                JSONObject()
                    .put("user", data.user?.toJson() ?: JSONObject.NULL)
                    .put("tracks", tracksToJson(data.tracks))
                    .put("playlists", playlistsToJson(data.playlists))
                    .put("followed", api.isArtistFollowedLocal(userId))
                    .put("error", data.error)
            )
        }
    }

    private fun handleStartStation(trackId: Long) {
        scope.launch {
            val (relatedRaw, err) = api.fetchRelatedTracks(trackId)
            val disliked = api.dislikedIdsSnapshot().toHashSet()
            val related = relatedRaw.filter { it.id != trackId && it.isPlayable && !disliked.contains(it.id) }
            if (related.isEmpty()) {
                toast("error", err.ifEmpty { tr("Не найдено похожих треков для радио", "No related tracks found for station") })
                return@launch
            }
            val src = api.getCachedTrack(trackId) ?: api.fetchTrackDetail(trackId)
            val stTitle = if (src != null && src.title.isNotEmpty()) {
                tr("Радио: ", "Station: ") + src.title
            } else {
                tr("Радио по треку", "Track station")
            }
            runOnMain {
                activeContext = PlaybackContext(kind = "station", id = trackId, urn = "", title = stTitle, permalinkUrl = "")
                synchronized(queueLock) {
                    queue.setQueue(related, 0)
                }
                emitQueueState()
                playCurrentInQueue()
                toast("info", tr("Запущено радио по треку", "Started track station"))
            }
        }
    }

    private fun handleLoadRelated(trackId: Long) {
        scope.launch {
            val (tracks, err) = api.fetchRelatedTracks(trackId)
            emit(
                "relatedLoaded",
                JSONObject().put("trackId", trackId).put("tracks", tracksToJson(tracks)).put("error", err)
            )
        }
    }

    private fun handleLoadTrackExtras(trackId: Long) {
        scope.launch {
            val detail = api.fetchTrackDetail(trackId)
            if (detail != null) {
                val at = activeTrack
                if (at != null && at.id == detail.id) {
                    detail.liked = at.liked || detail.liked
                    detail.reposted = at.reposted || detail.reposted || api.isTrackRepostedLocal(detail.id)
                    activeTrack = detail
                    updateQueueTrack(detail.id) { q ->
                        q.liked = detail.liked
                        q.reposted = detail.reposted
                    }
                }
                emit(
                    "trackDetailLoaded",
                    JSONObject()
                        .put("track", detail.toJson())
                        .put("artistFollowed", api.isArtistFollowedLocal(detail.artistId))
                )
            }
            handleLoadRelated(trackId)
            handleLoadComments(trackId, "")
        }
    }

    private fun handleLoadComments(trackId: Long, nextHref: String) {
        scope.launch {
            val (cc, err) = api.fetchTrackComments(trackId, nextHref)
            emit(
                "commentsLoaded",
                JSONObject()
                    .put("trackId", trackId)
                    .put("comments", commentsToJson(cc.comments))
                    .put("nextHref", cc.nextHref)
                    .put("append", nextHref.isNotEmpty())
                    .put("error", err)
            )
        }
    }

    private fun looksLikeSoundCloudUrl(query: String): Boolean {
        val q = query.trim().lowercase()
        if (!q.startsWith("http://") && !q.startsWith("https://") && !q.startsWith("soundcloud.com/") && !q.startsWith("www.soundcloud.com/") && !q.startsWith("m.soundcloud.com/") && !q.startsWith("on.soundcloud.com/")) {
            return false
        }
        return q.contains("soundcloud.com") || q.contains("snd.sc")
    }

    private fun handleSearch(query: String, category: String, nextHref: String) {
        if (nextHref.isEmpty() && looksLikeSoundCloudUrl(query)) {
            resolveUrlAndEmit(query)
            // clear the search loading state as well
            emit(
                "searchLoaded",
                JSONObject()
                    .put("query", query)
                    .put("category", category)
                    .put("tracks", JSONArray())
                    .put("playlists", JSONArray())
                    .put("users", JSONArray())
                    .put("nextHref", "")
                    .put("append", false)
                    .put("error", "")
            )
            return
        }
        scope.launch {
            val (fc, err) = api.search(query, category, nextHref)
            emit(
                "searchLoaded",
                JSONObject()
                    .put("query", query)
                    .put("category", category)
                    .put("tracks", tracksToJson(fc.tracks))
                    .put("playlists", playlistsToJson(fc.playlists))
                    .put("users", usersToJson(fc.users))
                    .put("nextHref", fc.nextHref)
                    .put("append", nextHref.isNotEmpty())
                    .put("error", err)
            )
        }
    }

    private fun handleSearchSuggestions(query: String) {
        val q = query.trim()
        if (q.isEmpty()) {
            emit(
                "searchSuggestionsLoaded",
                JSONObject().put("query", q).put("suggestions", JSONArray())
            )
            return
        }
        scope.launch {
            val suggestions = api.searchSuggestions(q, 8)
            emit(
                "searchSuggestionsLoaded",
                JSONObject()
                    .put("query", q)
                    .put("suggestions", JSONArray().apply { suggestions.forEach { put(it) } })
            )
        }
    }

    private fun resolveUrlAndEmit(url: String) {
        scope.launch {
            val res = api.resolveUrl(url)
            if (res.error.isNotEmpty() || res.kind.isEmpty()) {
                toast("error", res.error.ifEmpty { tr("Не удалось открыть ссылку SoundCloud", "Could not open SoundCloud link") })
                return@launch
            }
            when (res.kind) {
                "track" -> {
                    val t = res.track ?: return@launch
                    runOnMain {
                        activeContext = PlaybackContext(kind = "url", id = t.id, urn = t.urn, title = t.title, permalinkUrl = t.permalinkUrl)
                        synchronized(queueLock) { queue.setQueue(listOf(t), 0) }
                        emitQueueState()
                        persistQueueState()
                        emit("urlResolved", JSONObject().put("kind", "track").put("track", t.toJson()))
                        playCurrentInQueue()
                    }
                }
                "playlist" -> {
                    val pl = res.playlist ?: return@launch
                    emit("playlistLoaded", JSONObject().put("playlist", pl.toJson(true)).put("error", ""))
                    emit("urlResolved", JSONObject().put("kind", "playlist").put("playlist", pl.toJson(false)))
                }
                "user" -> {
                    val detail = res.userDetail ?: return@launch
                    val u = detail.user
                    emit(
                        "artistLoaded",
                        JSONObject()
                            .put("user", u?.toJson() ?: JSONObject.NULL)
                            .put("tracks", tracksToJson(detail.tracks))
                            .put("playlists", playlistsToJson(detail.playlists))
                            .put("followed", if (u != null) api.isArtistFollowedLocal(u.id) else false)
                            .put("error", detail.error)
                    )
                    if (u != null) emit("urlResolved", JSONObject().put("kind", "user").put("user", u.toJson()))
                }
            }
        }
    }

    // ---------------------------------------------------------------------- Wave

    private fun effectiveWaveMode(requested: String): String {
        val m = if (requested == "discovery" || requested == "current" || requested == "taste") requested else waveMode
        waveMode = m
        return m
    }

    private fun handleLoadWave(append: Boolean, seedTrackId: Long, forceRefresh: Boolean, uiExcludeIds: List<Long>, requestedMode: String) {
        val effMode = effectiveWaveMode(requestedMode)
        scope.launch {
            val exclude: List<Long>
            if (append) {
                synchronized(waveSeen) {
                    val s = LinkedHashSet<Long>(waveSeen)
                    synchronized(queueLock) { for (t in queue.tracks) s.add(t.id) }
                    exclude = s.toList()
                }
            } else {
                synchronized(waveSeen) {
                    for (id in uiExcludeIds) {
                        if (id > 0 && !waveRecent.contains(id)) waveRecent.addLast(id)
                    }
                    while (waveRecent.size > 75) waveRecent.removeFirst()
                    exclude = waveRecent.toList()
                    waveSeen.clear()
                    waveSeen.addAll(waveRecent)
                }
            }
            var effectiveSeed = seedTrackId
            if (effectiveSeed <= 0) effectiveSeed = activeTrack?.id ?: 0L
            var batch = api.fetchWaveBatch(exclude, effectiveSeed)
            if (!append && batch.tracks.size < 10 && exclude.size > uiExcludeIds.size) {
                batch = api.fetchWaveBatch(uiExcludeIds, effectiveSeed)
                synchronized(waveSeen) { waveRecent.clear() }
            }
            synchronized(waveSeen) {
                for (t in batch.tracks) {
                    waveSeen.add(t.id)
                    if (!append) {
                        waveRecent.addLast(t.id)
                        while (waveRecent.size > 75) waveRecent.removeFirst()
                    }
                }
            }
            emit(
                "waveLoaded",
                JSONObject()
                    .put("tracks", tracksToJson(batch.tracks))
                    .put("basis", batch.basis)
                    .put("waveMode", effMode)
                    .put("tasteArtists", JSONArray(batch.tasteArtists))
                    .put("tasteGenres", JSONArray(batch.tasteGenres))
                    .put("append", append)
                    .put("error", batch.error)
            )
            if (batch.tasteArtists.isNotEmpty() || batch.tasteGenres.isNotEmpty()) emitTasteProfile(batch)
        }
    }

    private fun handleStartWave(seedTrackId: Long, requestedMode: String) {
        val effMode = effectiveWaveMode(requestedMode)
        scope.launch {
            synchronized(waveSeen) { waveSeen.clear() }
            val seed = if (seedTrackId > 0) seedTrackId else (activeTrack?.id ?: 0L)
            val batch = api.fetchWaveBatch(emptyList(), seed)
            if (batch.tracks.isEmpty()) {
                emit(
                    "waveLoaded",
                    JSONObject()
                        .put("tracks", JSONArray())
                        .put("basis", batch.basis)
                        .put("waveMode", effMode)
                        .put("tasteArtists", JSONArray(batch.tasteArtists))
                        .put("tasteGenres", JSONArray(batch.tasteGenres))
                        .put("append", false)
                        .put("error", batch.error)
                )
                return@launch
            }
            synchronized(waveSeen) {
                for (t in batch.tracks) {
                    waveSeen.add(t.id)
                    waveRecent.addLast(t.id)
                    while (waveRecent.size > 75) waveRecent.removeFirst()
                }
            }
            runOnMain {
                activeContext = PlaybackContext(kind = "wave", id = 0, urn = "", title = tr("Моя волна", "My Wave"), permalinkUrl = "")
                synchronized(queueLock) { queue.setQueue(batch.tracks, 0) }
                emit(
                    "waveLoaded",
                    JSONObject()
                        .put("tracks", tracksToJson(batch.tracks))
                        .put("basis", batch.basis)
                        .put("waveMode", effMode)
                        .put("tasteArtists", JSONArray(batch.tasteArtists))
                        .put("tasteGenres", JSONArray(batch.tasteGenres))
                        .put("append", false)
                        .put("error", batch.error)
                )
                if (batch.tasteArtists.isNotEmpty() || batch.tasteGenres.isNotEmpty()) emitTasteProfile(batch)
                emitQueueState()
                playCurrentInQueue()
            }
        }
    }

    private fun maybeRefillWave() {
        if (activeContext.kind != "wave") return
        val remaining = synchronized(queueLock) { queue.remainingCount() }
        if (remaining > 4) return
        if (!waveRefillBusy.compareAndSet(false, true)) return
        scope.launch {
            try {
                val exclude = LinkedHashSet<Long>()
                synchronized(waveSeen) { exclude.addAll(waveSeen) }
                synchronized(queueLock) { for (t in queue.tracks) exclude.add(t.id) }
                val seed = activeTrack?.id ?: 0L
                val batch = api.fetchWaveBatch(exclude, seed)
                if (batch.tracks.isEmpty()) return@launch
                runOnMain {
                    if (activeContext.kind != "wave") return@runOnMain
                    val added = synchronized(queueLock) { queue.appendBatch(batch.tracks) }
                    if (added.isEmpty()) return@runOnMain
                    synchronized(waveSeen) { for (t in added) waveSeen.add(t.id) }
                    emitQueueState()
                    persistQueueState()
                    emit(
                        "waveLoaded",
                        JSONObject()
                            .put("tracks", tracksToJson(added))
                            .put("basis", batch.basis)
                            .put("waveMode", waveMode)
                            .put("append", true)
                            .put("error", "")
                    )
                }
            } finally {
                waveRefillBusy.set(false)
            }
        }
    }

    // ---------------------------------------------------------------- Likes etc.

    private fun updateQueueTrack(id: Long, f: (Track) -> Unit) {
        synchronized(queueLock) {
            for (t in queue.tracks) if (t.id == id) f(t)
        }
    }

    private fun handleToggleLike(trackId: Long, like: Boolean) {
        val meId = currentUser?.id ?: 0L
        if (meId <= 0) {
            emit("likeFailed", JSONObject().put("trackId", trackId))
            toast("info", tr("Войдите в аккаунт SoundCloud, чтобы ставить лайки", "Sign in to like tracks"))
            return
        }
        scope.launch {
            val resp = api.setTrackLike(meId, trackId, like)
            if (resp.ok) {
                api.markTrackLikedLocal(trackId, like)
                updateQueueTrack(trackId) { it.liked = like }
                var trackJson: Any = JSONObject.NULL
                val at = activeTrack
                if (at != null && at.id == trackId) {
                    at.liked = like
                    trackJson = at.toJson()
                } else {
                    val cached = api.getCachedTrack(trackId)
                    if (cached != null) {
                        cached.liked = like
                        trackJson = cached.toJson()
                    }
                }
                emit(
                    "likeUpdated",
                    JSONObject().put("trackId", trackId).put("liked", like).put("track", trackJson)
                )
            } else {
                emit("likeFailed", JSONObject().put("trackId", trackId))
                toast("error", resp.message.let { if (resp.code == 403) tr("SoundCloud запросил проверку браузера. Войдите в аккаунт заново в приложении.", "SoundCloud requested browser verification. Please sign in again.") else it })
            }
        }
    }

    private fun handleToggleFollow(artistId: Long, follow: Boolean) {
        val meId = currentUser?.id ?: 0L
        if (meId <= 0) {
            toast("info", tr("Войдите в аккаунт SoundCloud, чтобы подписываться на артистов", "Sign in to follow artists"))
            return
        }
        scope.launch {
            val resp = api.setArtistFollowed(artistId, follow)
            if (resp.ok) {
                api.markArtistFollowedLocal(artistId, follow)
                emit(
                    "followUpdated",
                    JSONObject().put("artistId", artistId).put("userId", artistId).put("followed", follow)
                )
                toast("info", tr(if (follow) "Вы подписались на артиста" else "Подписка отменена", if (follow) "Artist followed" else "Unfollowed"))
            } else {
                emit("followFailed", JSONObject().put("artistId", artistId))
                toast("error", resp.message)
            }
        }
    }

    private fun handleToggleRepost(trackId: Long, repost: Boolean) {
        val meId = currentUser?.id ?: 0L
        if (meId <= 0) {
            toast("info", tr("Войдите в аккаунт SoundCloud, чтобы делать репосты", "Sign in to repost tracks"))
            return
        }
        scope.launch {
            val resp = api.setTrackReposted(trackId, repost)
            if (resp.ok) {
                api.markTrackRepostedLocal(trackId, repost)
                updateQueueTrack(trackId) { it.reposted = repost }
                val at = activeTrack
                if (at != null && at.id == trackId) at.reposted = repost
                emit("repostUpdated", JSONObject().put("trackId", trackId).put("reposted", repost))
                toast("info", tr(if (repost) "Трек репостнут" else "Репост удалён", if (repost) "Track reposted" else "Repost removed"))
            } else {
                emit("repostFailed", JSONObject().put("trackId", trackId))
                toast("error", resp.message)
            }
        }
    }

    private fun handleDislikeTrack(trackId: Long, disliked: Boolean) {
        api.setTrackDisliked(trackId, disliked)
        emit(
            "dislikeUpdated",
            JSONObject()
                .put("trackId", trackId)
                .put("disliked", disliked)
                .put("dislikedCount", api.dislikedCount())
        )
        if (!disliked) {
            toast("info", tr("Ограничение для трека снято", "Track unhidden"))
            return
        }
        runOnMain {
            val isWaveCtx = activeContext.kind == "wave"
            val at = activeTrack
            val activeId = at?.id ?: 0L
            if (isWaveCtx || activeId == trackId) {
                var skipped = false
                if (activeId == trackId) {
                    val next = synchronized(queueLock) { queue.next(true) }
                    if (next != null) {
                        playTrackObject(next)
                        skipped = true
                    }
                }
                synchronized(queueLock) {
                    for (i in queue.tracks.indices.reversed()) {
                        if (queue.tracks[i].id == trackId) queue.removeAt(i)
                    }
                }
                emitQueueState()
                persistQueueState()
                if (!skipped && activeId == trackId) {
                    if (isWaveCtx) {
                        handleStartWave(0L, "")
                    } else {
                        service?.stopAndClear()
                        activeTrack = null
                        lastState = "idle"
                        emitNowPlaying(null, false, "")
                        emitProgress("idle", 0.0, 0.0, 0.0, "")
                    }
                } else if (isWaveCtx) {
                    maybeRefillWave()
                }
            }
            toast("info", tr("Трек скрыт из рекомендаций", "Track hidden from My Wave"))
        }
    }

    private fun handleClearDisliked() {
        api.clearDislikedTracks()
        emit("dislikedCleared", JSONObject().put("dislikedCount", 0))
        toast("info", tr("Список скрытых треков очищен", "Hidden tracks cleared"))
    }

    private fun handlePostComment(trackId: Long, body: String, timestampMs: Long) {
        val me = currentUser
        if (me == null || me.id <= 0) {
            toast("info", tr("Войдите в аккаунт SoundCloud, чтобы оставлять комментарии", "Sign in to post comments"))
            emit("commentPostFailed", JSONObject().put("trackId", trackId))
            return
        }
        scope.launch {
            val (c, resp) = api.postTrackComment(trackId, body, timestampMs)
            if (!resp.ok) {
                emit("commentPostFailed", JSONObject().put("trackId", trackId))
                toast("error", resp.message)
                return@launch
            }
            val comment = c ?: Comment()
            if (comment.body.isEmpty()) comment.body = body
            if (comment.timestampMs < 0 && timestampMs >= 0) comment.timestampMs = timestampMs
            if (comment.userId <= 0) comment.userId = me.id
            if (comment.username.isEmpty()) comment.username = me.username
            if (comment.avatarUrl.isEmpty()) comment.avatarUrl = me.avatarUrl
            val at = activeTrack
            if (at != null && at.id == trackId) { /* comment count is derived in UI */ }
            emit("commentAdded", JSONObject().put("trackId", trackId).put("comment", comment.toJson()))
            toast("info", tr("Комментарий опубликован", "Comment posted"))
        }
    }

    private fun handleDeleteComment(trackId: Long, commentId: Long) {
        scope.launch {
            val resp = api.deleteTrackComment(commentId)
            if (resp.ok) {
                emit("commentDeleted", JSONObject().put("trackId", trackId).put("commentId", commentId))
                toast("info", tr("Комментарий удалён", "Comment deleted"))
            } else {
                toast("error", resp.message)
            }
        }
    }

    private fun handleCreatePlaylist(title: String, isPublic: Boolean, initialTrackId: Long) {
        if ((currentUser?.id ?: 0L) <= 0) {
            toast("info", tr("Войдите в аккаунт SoundCloud", "Sign in required"))
            return
        }
        val ids = if (initialTrackId > 0) listOf(initialTrackId) else emptyList()
        scope.launch {
            val (created, resp) = api.createPlaylist(title, isPublic, ids)
            if (!resp.ok) {
                toast("error", resp.message)
                return@launch
            }
            if (created != null && created.id > 0) {
                emit("playlistCreated", JSONObject().put("playlist", created.toJson(true)))
            }
            handleLibrary()
            if (initialTrackId > 0) {
                toast("info", tr("Плейлист «$title» создан и трек добавлен", "Playlist created & track added"))
            } else {
                toast("info", tr("Плейлист «$title» создан", "Playlist created"))
            }
        }
    }

    private fun handleModifyPlaylistTrack(playlistId: Long, trackId: Long, add: Boolean) {
        scope.launch {
            val (pl, err) = api.fetchPlaylistDetail(playlistId, "")
            if (pl == null) {
                toast("error", err.ifEmpty { "Failed to load playlist" })
                return@launch
            }
            val ids = ArrayList<Long>()
            var already = false
            for (t in pl.tracks) {
                if (t.id <= 0) continue
                if (t.id == trackId) {
                    already = true
                    if (!add) continue
                }
                ids.add(t.id)
            }
            if (add && already) {
                toast("info", tr("Трек уже в этом плейлисте", "Track is already in this playlist"))
                return@launch
            }
            if (add) ids.add(trackId)
            val (updated, resp) = api.updatePlaylistTracks(playlistId, ids)
            if (!resp.ok) {
                toast("error", resp.message)
                return@launch
            }
            if (updated != null) {
                emit("playlistLoaded", JSONObject().put("playlist", updated.toJson(true)).put("error", ""))
            } else {
                handlePlaylist(playlistId, "", "")
            }
            handleLibrary()
            toast("info", tr(if (add) "Трек добавлен в плейлист" else "Трек удалён из плейлиста", if (add) "Added to playlist" else "Removed from playlist"))
        }
    }

    private fun handleDeletePlaylist(playlistId: Long) {
        scope.launch {
            val resp = api.deletePlaylist(playlistId)
            if (resp.ok) {
                handleLibrary()
                emit("playlistDeleted", JSONObject().put("playlistId", playlistId))
                toast("info", tr("Плейлист удалён", "Playlist deleted"))
            } else {
                toast("error", resp.message)
            }
        }
    }

    // --------------------------------------------------------------- Auth/accounts

    private fun emitAccountsState() {
        val activeId = currentUser?.id ?: 0L
        emit(
            "accountsUpdated",
            JSONObject()
                .put("accounts", accountsJson(activeId))
                .put("activeUserId", activeId)
        )
    }

    private fun accountsJson(activeId: Long): JSONArray {
        val out = JSONArray()
        val arr = prefs.jsonArrayFromString(prefs.accountsJson)
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val id = o.i64("id")
            out.put(
                JSONObject()
                    .put("id", id)
                    .put("username", o.str("username"))
                    .put("avatarUrl", o.str("avatarUrl"))
                    .put("permalinkUrl", o.str("permalinkUrl"))
                    .put("lastUsedSec", o.i64("lastUsedSec"))
                    .put("active", activeId > 0 && id == activeId)
            )
        }
        return out
    }

    private fun upsertCurrentAccount(me: User) {
        if (me.id <= 0 || api.token.isEmpty()) return
        val arr = prefs.jsonArrayFromString(prefs.accountsJson)
        val out = ArrayList<JSONObject>()
        out.add(
            JSONObject()
                .put("id", me.id)
                .put("username", me.username)
                .put("avatarUrl", me.avatarUrl)
                .put("permalinkUrl", me.permalinkUrl)
                .put("token", api.token)
                .put("refreshToken", api.refreshToken)
                .put("clientId", api.clientId)
                .put("lastUsedSec", System.currentTimeMillis() / 1000)
        )
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            if (o.i64("id") == me.id) continue
            out.add(o)
            if (out.size >= 8) break
        }
        val ja = JSONArray()
        for (o in out) ja.put(o)
        prefs.accountsJson = ja.toString()
    }

    private fun emitAuthState() {
        emit("authUpdated", JSONObject().put("user", currentUser?.toJson() ?: JSONObject.NULL))
        emitAccountsState()
    }

    fun onAuthTokenReceived(tokenRaw: String, refreshRaw: String = "") {
        val token = sanitizeToken(tokenRaw)
        val refresh = sanitizeToken(refreshRaw)
        emit("authModalState", JSONObject().put("open", false))
        if (token.isEmpty()) {
            toast("error", tr("Введите непустой OAuth-токен", "Enter a valid OAuth token"))
            return
        }
        scope.launch {
            api.ensureClientId(false)
            val prevToken = api.token
            val prevClientId = api.clientId
            val prevRefresh = api.refreshToken
            val prevUser = currentUser
            api.setSession(token, "", refresh)
            val check = api.verifySession()
            val me = check.user
            if (me != null) {
                currentUser = me
                upsertCurrentAccount(me)
                emitAuthState()
                toast("info", tr("Аккаунт SoundCloud подключён", "Signed in to SoundCloud"))
                scope.launch {
                    api.refreshLikedIds()
                    api.refreshFollowedIds()
                    api.refreshRepostedIds()
                    emit("likedIdsSynced", JSONObject().put("ids", JSONArray(api.likedIdsSnapshot())))
                    emit(
                        "socialIdsSynced",
                        JSONObject()
                            .put("followedArtistIds", JSONArray(api.followedIdsSnapshot()))
                            .put("repostedTrackIds", JSONArray(api.repostedIdsSnapshot()))
                    )
                    handleDiscover(true)
                }
            } else if (check.authInvalid) {
                if (prevToken.isNotEmpty() && prevToken != token) {
                    // Never throw away a working session because a fresh token was rejected.
                    api.setSession(prevToken, prevClientId, prevRefresh)
                    currentUser = prevUser
                    emitAuthState()
                    toast("error", tr("Токен не подошёл. Предыдущая сессия сохранена.", "Token rejected. Previous session kept."))
                } else if (prevToken == token && prevRefresh.isNotEmpty() && refresh.isEmpty()) {
                    // Re-authenticating the same account with a fresh token cookie: keep the
                    // previous session if the new token was rejected.
                    api.setSession(prevToken, prevClientId, prevRefresh)
                    currentUser = prevUser
                    emitAuthState()
                    toast("error", tr("Токен не подошёл. Предыдущая сессия сохранена.", "Token rejected. Previous session kept."))
                } else {
                    api.clearSession()
                    host?.clearWebViewData()
                    currentUser = null
                    emitAuthState()
                    toast("error", tr("Токен SoundCloud не подошёл. Войдите ещё раз.", "SoundCloud rejected the token. Please sign in again."))
                }
            } else {
                // Network/API hiccup: keep the freshly saved token for the next launch/check,
                // but do not break an already working session in the current UI.
                if (prevToken.isNotEmpty() && prevToken != token) {
                    api.setSession(prevToken, prevClientId, prevRefresh)
                    currentUser = prevUser
                    emitAuthState()
                }
                toast("error", tr("Не удалось проверить сессию: ", "Could not verify session: ") + check.error.ifEmpty { "network error" })
            }
        }
    }

    fun onAuthCancelled() {
        emit("authModalState", JSONObject().put("open", false))
    }

    private fun sanitizeToken(raw: String): String {
        var t = raw.trim()
        while (t.isNotEmpty() && (t.first() == ' ' || t.first() == '"' || t.first() == '\r' || t.first() == '\n')) t = t.drop(1)
        while (t.isNotEmpty() && (t.last() == ' ' || t.last() == '"' || t.last() == '\r' || t.last() == '\n')) t = t.dropLast(1)
        return t
    }

    private fun handleSignOut() {
        api.clearSession()
        currentUser = null
        synchronized(waveSeen) {
            waveSeen.clear()
            waveRecent.clear()
        }
        host?.clearWebViewData()
        emitAuthState()
        handleDiscover(true)
    }

    private fun handleSwitchAccount(userId: Long) {
        if (userId <= 0) return
        val arr = prefs.jsonArrayFromString(prefs.accountsJson)
        var target: JSONObject? = null
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            if (o.i64("id") == userId) { target = o; break }
        }
        val t = target
        val token = t?.str("token") ?: ""
        if (t == null || token.isEmpty()) {
            toast("error", tr("Сохранённая сессия не найдена", "Saved account session not found"))
            return
        }
        val targetRefresh = t.str("refreshToken")
        scope.launch {
            val prevToken = api.token
            val prevClientId = api.clientId
            val prevRefresh = api.refreshToken
            val prevUser = currentUser
            api.setSession(token, t.str("clientId"), targetRefresh)
            val check = api.verifySession()
            val me = check.user
            if (me != null) {
                currentUser = me
                upsertCurrentAccount(me)
                host?.clearWebViewData()
                emitAuthState()
                toast("info", tr("Переключено на ", "Switched to ") + me.username)
                scope.launch {
                    api.refreshLikedIds()
                    api.refreshFollowedIds()
                    api.refreshRepostedIds()
                    emit("likedIdsSynced", JSONObject().put("ids", JSONArray(api.likedIdsSnapshot())))
                    emit(
                        "socialIdsSynced",
                        JSONObject()
                            .put("followedArtistIds", JSONArray(api.followedIdsSnapshot()))
                            .put("repostedTrackIds", JSONArray(api.repostedIdsSnapshot()))
                    )
                    handleDiscover(true)
                }
            } else {
                // Switch failed: put the previous session back so the app stays usable.
                if (prevToken.isNotEmpty()) api.setSession(prevToken, prevClientId, prevRefresh) else api.clearSession()
                currentUser = prevUser
                emitAuthState()
                val msg = if (check.authInvalid) {
                    tr("Сессия аккаунта истекла, войдите заново", "Account session expired, please sign in again")
                } else {
                    tr("Не удалось проверить сессию (сеть)", "Could not verify session (network)")
                }
                toast("error", msg)
            }
        }
    }

    private fun handleRemoveAccount(userId: Long) {
        if (userId <= 0) return
        val arr = prefs.jsonArrayFromString(prefs.accountsJson)
        val out = ArrayList<JSONObject>()
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            if (o.i64("id") != userId) out.add(o)
        }
        val ja = JSONArray()
        for (o in out) ja.put(o)
        prefs.accountsJson = ja.toString()
        toast("info", tr("Аккаунт удалён из списка", "Account removed from saved list"))
        if (currentUser?.id == userId && out.isNotEmpty()) {
            handleSwitchAccount(out.first().i64("id"))
        } else if (currentUser?.id == userId) {
            // Removed the active account and no saved accounts remain: sign out cleanly.
            scope.launch {
                api.clearSession()
                currentUser = null
                synchronized(waveSeen) {
                    waveSeen.clear()
                    waveRecent.clear()
                }
                host?.clearWebViewData()
                emitAuthState()
                handleDiscover(true)
            }
        } else {
            emitAccountsState()
        }
    }

    // ------------------------------------------------------------- Settings/DSP

    private fun handleUpdateSettings(payload: JSONObject) {
        val cur = settings
        val s = cur.copy(eqBands = cur.eqBands.toMutableList())
        if (payload.has("language") && payload.opt("language") is String) {
            val lang = payload.str("language")
            if (lang == "ru" || lang == "en") s.language = lang
        }
        if (payload.has("audioDeviceId") && payload.opt("audioDeviceId") is String) s.audioDeviceId = payload.str("audioDeviceId")
        if (payload.has("cacheMaxMb") && payload.opt("cacheMaxMb") is Number) s.cacheMaxMb = payload.i64("cacheMaxMb").toInt().coerceIn(16, 2048)
        if (payload.has("globalMediaKeys") && payload.opt("globalMediaKeys") is Boolean) s.globalMediaKeys = payload.bool("globalMediaKeys")
        if (payload.has("minimizeToTray") && payload.opt("minimizeToTray") is Boolean) s.minimizeToTray = payload.bool("minimizeToTray")
        if (payload.has("customHotkeysEnabled") && payload.opt("customHotkeysEnabled") is Boolean) s.customHotkeysEnabled = payload.bool("customHotkeysEnabled")
        if (payload.has("hkPlayPause") && payload.opt("hkPlayPause") is String) s.hkPlayPause = payload.str("hkPlayPause")
        if (payload.has("hkNext") && payload.opt("hkNext") is String) s.hkNext = payload.str("hkNext")
        if (payload.has("hkPrev") && payload.opt("hkPrev") is String) s.hkPrev = payload.str("hkPrev")
        if (payload.has("hkLike") && payload.opt("hkLike") is String) s.hkLike = payload.str("hkLike")
        if (payload.has("hkMiniMode") && payload.opt("hkMiniMode") is String) s.hkMiniMode = payload.str("hkMiniMode")
        if (payload.has("discordRpc") && payload.opt("discordRpc") is Boolean) s.discordRpc = payload.bool("discordRpc")
        if (payload.has("accentColor") && payload.opt("accentColor") is String) {
            val hex = payload.str("accentColor")
            if (Regex("^#[0-9a-fA-F]{6}$").matches(hex)) s.accentColor = hex
        }
        if (payload.has("themeSurface") && payload.opt("themeSurface") is String) {
            val surf = payload.str("themeSurface")
            if (surf in listOf("espresso", "graphite", "rose", "oled")) s.themeSurface = surf
        }
        if (payload.has("discordClientId") && payload.opt("discordClientId") is String) {
            val cid = payload.str("discordClientId")
            if (cid.isNotEmpty()) s.discordClientId = cid
        }
        if (payload.has("networkMode") && payload.opt("networkMode") is String) {
            val nm = payload.str("networkMode")
            if (nm in listOf("auto", "bypass", "direct", "custom")) s.networkMode = nm
        }
        if (payload.has("customProxy") && payload.opt("customProxy") is String) s.customProxy = payload.str("customProxy")
        synchronized(settingsLock) {
            settings = s
            persistSettings()
        }
        emit("settingsUpdated", s.toJson())
    }

    private fun handleSetAudioDsp(payload: JSONObject) {
        val cur = settings
        val s = cur.copy(eqBands = cur.eqBands.toMutableList())
        if (payload.has("boostPercent") && payload.opt("boostPercent") is Number) {
            s.boostPercent = payload.i64("boostPercent").toInt().coerceIn(0, 600)
        }
        var appliedNamedPreset = false
        if (payload.has("eqPreset") && payload.opt("eqPreset") is String) {
            val presetStr = payload.str("eqPreset")
            if (presetStr == "default" || presetStr == "voice" || presetStr == "bass" || presetStr == "club" || presetStr == "custom") {
                s.eqPreset = presetStr
                if (presetStr != "custom") {
                    s.eqBands = AppSettings.presetBands(presetStr).toMutableList()
                    appliedNamedPreset = true
                }
            }
        }
        if (!appliedNamedPreset && payload.has("eqBands") && payload.opt("eqBands") is JSONArray) {
            val arr = payload.arr("eqBands")
            if (arr != null) {
                for (i in 0 until 10) {
                    if (i < arr.length()) {
                        val v = arr.optDouble(i, Double.NaN)
                        s.eqBands[i] = if (v.isNaN()) 0f else v.toFloat().coerceIn(-12f, 12f)
                    }
                }
            }
            s.eqPreset = "custom"
        }
        if (payload.has("playbackSpeed") && payload.opt("playbackSpeed") is Number) {
            val sp = payload.dbl("playbackSpeed", 1.0)
            if (!sp.isNaN() && !sp.isInfinite()) s.playbackSpeed = sp.toFloat().coerceIn(0.5f, 1.5f)
        }
        if (payload.has("preservePitch") && payload.opt("preservePitch") is Boolean) {
            s.preservePitch = payload.bool("preservePitch")
        }
        if (payload.has("reverbPercent") && payload.opt("reverbPercent") is Number) {
            s.reverbPercent = payload.i64("reverbPercent").toInt().coerceIn(0, 100)
        }
        if (payload.has("normalizeVolume") && payload.opt("normalizeVolume") is Boolean) {
            s.normalizeVolume = payload.bool("normalizeVolume")
        }
        if (payload.has("crossfadeSeconds") && payload.opt("crossfadeSeconds") is Number) {
            s.crossfadeSeconds = payload.i64("crossfadeSeconds").toInt().coerceIn(0, 8)
        }
        synchronized(settingsLock) {
            settings = s
            persistSettings()
        }
        // The bridge invokes this off the main thread, while ExoPlayer requires all player
        // access (including playbackParameters) on its application thread.
        runOnMain { service?.applyDsp(s) }
        emit("dspUpdated", s.dspJson())
    }

    private fun emitNetworkStatus(checked: Boolean, latencyMs: Long) {
        emit(
            "networkStatus",
            JSONObject()
                .put("mode", settings.networkMode)
                .put("bypassActive", false)
                .put("customProxyActive", false)
                .put("checked", checked)
                .put("soundcloudOk", true)
                .put("apiOk", true)
                .put("cdnOk", true)
                .put("latencyMs", latencyMs)
                .put("summary", "Android")
        )
    }

    private fun checkNetworkNow() {
        scope.launch {
            val start = System.currentTimeMillis()
            val res = api.checkConnectivity()
            val dt = System.currentTimeMillis() - start
            emit(
                "networkStatus",
                JSONObject()
                    .put("mode", settings.networkMode)
                    .put("bypassActive", false)
                    .put("customProxyActive", false)
                    .put("checked", true)
                    .put("soundcloudOk", res.ok)
                    .put("apiOk", res.ok)
                    .put("cdnOk", res.ok)
                    .put("latencyMs", if (res.ok) dt else 0L)
                    .put("summary", if (res.ok) "OK" else "Offline")
            )
        }
    }

    private fun appVersion(): String {
        val v = host?.appVersionName() ?: ""
        return v.ifEmpty { FALLBACK_VERSION }
    }

    private fun normalizeVersion(raw: String): String {
        val m = Regex("""[vV]?\s*(\d+(?:\.\d+)*)""").find(raw.trim()) ?: return ""
        return m.groupValues[1]
    }

    private fun compareVersions(a: String, b: String): Int {
        val pa = a.split(".").map { it.toIntOrNull() ?: 0 }
        val pb = b.split(".").map { it.toIntOrNull() ?: 0 }
        for (i in 0 until maxOf(pa.size, pb.size)) {
            val x = pa.getOrElse(i) { 0 }
            val y = pb.getOrElse(i) { 0 }
            if (x != y) return if (x > y) 1 else -1
        }
        return 0
    }

    private fun checkForUpdates(manual: Boolean) {
        scope.launch {
            val current = normalizeVersion(appVersion()).ifEmpty { FALLBACK_VERSION }
            var latest = ""
            var url = RELEASE_PAGE_URL
            var downloadUrl = ""
            var downloadSize = 0L
            var error = ""
            try {
                val req = Request.Builder()
                    .url("https://api.github.com/repos/0kVoid/aswain/releases/tags/aswain")
                    .header("User-Agent", "aswain/$current (https://github.com/0kVoid/aswain)")
                    .header("Accept", "application/vnd.github+json")
                    .build()
                updateHttp.newCall(req).execute().use { resp ->
                    val body = resp.body?.string() ?: ""
                    if (!resp.isSuccessful) {
                        error = "HTTP ${resp.code}"
                    } else {
                        val obj = JSONObject(body)
                        latest = normalizeVersion(obj.str("name"))
                        val html = obj.str("html_url")
                        if (html.isNotEmpty()) url = html
                        val assets = obj.optJSONArray("assets")
                        if (assets != null) {
                            for (i in 0 until assets.length()) {
                                val asset = assets.optJSONObject(i) ?: continue
                                if (asset.optString("name") == "Aswain-android.apk") {
                                    val assetUrl = asset.optString("browser_download_url")
                                    if (assetUrl.isNotEmpty()) {
                                        downloadUrl = assetUrl
                                        downloadSize = asset.optLong("size")
                                        break
                                    }
                                }
                            }
                        }
                    }
                }
            } catch (e: Exception) {
                error = e.message ?: "network error"
            }
            updateApkUrl = downloadUrl
            updateApkVersion = latest
            updateApkSize = downloadSize
            val available = error.isEmpty() && latest.isNotEmpty() && compareVersions(latest, current) > 0
            emit(
                "updateCheckResult",
                JSONObject()
                    .put("status", if (error.isNotEmpty()) "error" else if (available) "available" else "current")
                    .put("currentVersion", current)
                    .put("latestVersion", latest)
                    .put("url", url)
                    .put("downloadUrl", downloadUrl)
                    .put("downloadSize", downloadSize)
                    .put("error", error)
                    .put("manual", manual)
            )
            if (available) {
                emit(
                    "updateAvailable",
                    JSONObject()
                        .put("version", latest)
                        .put("url", url)
                        .put("downloadUrl", downloadUrl)
                        .put("downloadSize", downloadSize)
                )
            }
        }
    }

    private fun emitUpdateDownloadState(status: String, progress: Int, error: String = "") {
        val payload = JSONObject()
            .put("status", status)
            .put("progress", progress)
            .put("version", updateApkVersion)
        if (error.isNotEmpty()) payload.put("error", error)
        emit("updateDownloadState", payload)
    }

    private fun downloadUpdate() {
        if (!updateDownloading.compareAndSet(false, true)) return
        scope.launch {
            try {
                val url = updateApkUrl
                emitUpdateDownloadState("downloading", 0)
                if (url.isEmpty()) {
                    emitUpdateDownloadState("error", 0, "download url missing")
                    return@launch
                }
                val dir = host?.updateTempDir()
                if (dir == null) {
                    emitUpdateDownloadState("error", 0, "no temp dir")
                    return@launch
                }
                try {
                    dir.deleteRecursively()
                } catch (_: Exception) {
                }
                dir.mkdirs()
                val outFile = File(dir, "Aswain-android.apk")
                val partFile = File(dir, "Aswain-android.apk.part")
                val req = Request.Builder()
                    .url(url)
                    .header("User-Agent", "aswain/${normalizeVersion(appVersion())} (https://github.com/0kVoid/aswain)")
                    .build()
                var failure = ""
                var success = false
                try {
                    updateDownloadHttp.newCall(req).execute().use { resp ->
                        if (!resp.isSuccessful) {
                            failure = "HTTP ${resp.code}"
                            return@use
                        }
                        val body = resp.body
                        if (body == null) {
                            failure = "empty response"
                            return@use
                        }
                        val total = body.contentLength().takeIf { it > 0 } ?: updateApkSize
                        var received = 0L
                        var lastPercent = -1
                        var lastEmit = 0L
                        body.byteStream().use { input ->
                            FileOutputStream(partFile).use { output ->
                                val buf = ByteArray(64 * 1024)
                                while (true) {
                                    val n = input.read(buf)
                                    if (n <= 0) break
                                    output.write(buf, 0, n)
                                    received += n
                                    val percent = if (total > 0) ((received * 100) / total).toInt().coerceIn(0, 100) else 0
                                    val now = System.currentTimeMillis()
                                    if (percent != lastPercent && (now - lastEmit >= 160 || percent == 100)) {
                                        lastPercent = percent
                                        lastEmit = now
                                        emitUpdateDownloadState("downloading", percent)
                                    }
                                }
                            }
                        }
                        if (received <= 0L) {
                            failure = "empty file"
                            return@use
                        }
                        if (outFile.exists()) outFile.delete()
                        if (!partFile.renameTo(outFile)) {
                            failure = "cannot finalize download"
                            return@use
                        }
                        success = true
                    }
                } catch (e: Exception) {
                    failure = e.message ?: "network error"
                }
                if (success) {
                    emitUpdateDownloadState("ready", 100)
                } else {
                    try {
                        partFile.delete()
                    } catch (_: Exception) {
                    }
                    emitUpdateDownloadState("error", 0, failure.ifEmpty { "download failed" })
                }
            } finally {
                updateDownloading.set(false)
            }
        }
    }

    private fun emitCustomMixesState() {
        // Custom mixes are a desktop-only feature; keep the mobile Mix Lab view empty but responsive.
        emit(
            "customMixesUpdated",
            JSONObject().put("savedMixes", JSONArray()).put("mixHistory", JSONArray())
        )
    }

    // ------------------------------------------------------------ Message router

    fun handleMessage(raw: String) {
        val msg = try {
            JSONObject(raw)
        } catch (_: Exception) {
            return
        }
        val action = msg.str("action")
        val payload = msg.optJSONObject("payload") ?: JSONObject()
        when (action) {
            "init" -> scope.launch { handleInit() }
            "signIn", "addAccount" -> {
                emit("authModalState", JSONObject().put("open", true))
                host?.launchAuth()
            }
            "signInWithToken" -> onAuthTokenReceived(payload.str("token"), payload.str("refreshToken"))
            "signOut" -> scope.launch { handleSignOut() }
            "switchAccount" -> handleSwitchAccount(payload.i64("userId"))
            "removeAccount" -> handleRemoveAccount(payload.i64("userId"))

            "loadDiscover" -> handleDiscover(payload.bool("force"))
            "loadStream" -> handleStream(payload.str("nextHref"), payload.bool("forceRefresh"))
            "loadWave" -> {
                val excludeIds = ArrayList<Long>()
                payload.arr("excludeIds")?.let { arr ->
                    for (i in 0 until arr.length()) {
                        val v = arr.optLong(i, 0L)
                        if (v > 0) excludeIds.add(v)
                    }
                }
                handleLoadWave(payload.bool("append"), payload.i64("seedTrackId"), payload.bool("forceRefresh"), excludeIds, payload.str("waveMode"))
            }
            "startWave" -> handleStartWave(payload.i64("seedTrackId"), payload.str("waveMode"))
            "loadLikes" -> handleLikes(payload.str("nextHref"))
            "loadLibrary" -> handleLibrary()
            "loadHistory" -> scope.launch { loadHistoryNow() }
            "clearHistory" -> scope.launch {
                api.clearPlayHistory()
                loadHistoryNow()
                emitRecentMixesNow()
                toast("info", tr("История очищена", "History cleared"))
            }
            "loadPlaylist" -> handlePlaylist(payload.i64("id"), payload.str("urn"), payload.str("permalinkUrl"))
            "playPlaylist" -> handlePlayPlaylist(payload.i64("id"), payload.str("urn"), payload.str("permalinkUrl"))
            "loadArtist" -> { val id = payload.i64("id"); if (id > 0) handleArtist(id) }
            "startStation" -> { val id = payload.i64("trackId"); if (id > 0) handleStartStation(id) }
            "loadTrackExtras" -> { val id = payload.i64("trackId"); if (id > 0) handleLoadTrackExtras(id) }
            "loadComments" -> { val id = payload.i64("trackId"); if (id > 0) handleLoadComments(id, payload.str("nextHref")) }
            "search" -> handleSearch(payload.str("query"), payload.str("category").ifEmpty { "tracks" }, payload.str("nextHref"))
            "searchSuggestions" -> { val q = payload.str("query"); if (q.isNotBlank()) handleSearchSuggestions(q) }
            "resolveUrl" -> { val u = payload.str("url"); if (u.isNotEmpty()) resolveUrlAndEmit(u) }

            "playList" -> handlePlayList(payload)
            "togglePlayPause" -> togglePlayPause()
            "nextTrack" -> nextTrack()
            "prevTrack" -> prevTrack()
            "seek" -> seekToSeconds(payload.dbl("seconds", 0.0))
            "setVolume" -> {
                val vol = payload.dbl("volume", 0.85).toFloat().coerceIn(0f, 1f)
                synchronized(settingsLock) {
                    settings = settings.copy(volume = vol)
                    persistSettings()
                }
                runOnMain { service?.setVolume(if (settings.muted) 0f else vol) }
            }
            "setMuted" -> {
                val muted = payload.bool("muted", false)
                synchronized(settingsLock) {
                    settings = settings.copy(muted = muted)
                    persistSettings()
                }
                runOnMain { service?.setVolume(if (muted) 0f else settings.volume) }
            }
            "setAudioDsp" -> handleSetAudioDsp(payload)
            "toggleShuffle" -> {
                synchronized(queueLock) { queue.setShuffle(!queue.shuffle) }
                emitQueueState()
                persistQueueState()
            }
            "cycleRepeat" -> {
                synchronized(queueLock) {
                    val cur = queue.repeat
                    queue.setRepeat(when (cur) {
                        "off" -> "all"
                        "all" -> "one"
                        else -> "off"
                    })
                }
                emitQueueState()
                persistQueueState()
            }
            "jumpQueue" -> {
                val idx = payload.i64("index", 0).toInt()
                runOnMain {
                    val t = synchronized(queueLock) { queue.jumpTo(idx) }
                    if (t != null) {
                        pendingSeekMs = 0L
                        playTrackObject(t)
                        emitQueueState()
                        persistQueueState()
                        maybeRefillWave()
                    }
                }
            }
            "removeQueue" -> handleRemoveQueue(payload.i64("index", 0).toInt())
            "reorderQueue" -> {
                val ok = synchronized(queueLock) { queue.moveItem(payload.i64("fromIndex").toInt(), payload.i64("toIndex").toInt()) }
                if (ok) {
                    emitQueueState()
                    persistQueueState()
                }
            }
            "clearQueue" -> handleClearQueue()
            "enqueueNext" -> handleEnqueueNext(payload)

            "toggleLike" -> { val id = payload.i64("trackId"); if (id > 0) handleToggleLike(id, payload.bool("like", true)) }
            "toggleFollow", "toggleFollowArtist" -> {
                val id = payload.i64("userId").let { if (it > 0) it else payload.i64("artistId") }
                if (id > 0) handleToggleFollow(id, payload.bool("follow", true))
            }
            "toggleRepost" -> { val id = payload.i64("trackId"); if (id > 0) handleToggleRepost(id, payload.bool("repost", true)) }
            "dislikeTrack" -> { val id = payload.i64("trackId"); if (id > 0) handleDislikeTrack(id, payload.bool("disliked", true)) }
            "clearDisliked" -> handleClearDisliked()
            "postComment" -> {
                val id = payload.i64("trackId")
                val body = payload.str("body")
                if (id > 0 && body.isNotEmpty()) handlePostComment(id, body, payload.i64("timestampMs", -1))
            }
            "deleteComment" -> {
                val tid = payload.i64("trackId"); val cid = payload.i64("commentId")
                if (tid > 0 && cid > 0) handleDeleteComment(tid, cid)
            }
            "createPlaylist" -> {
                val title = payload.str("title")
                if (title.isNotEmpty()) handleCreatePlaylist(title, payload.bool("isPublic", true), payload.i64("trackId"))
            }
            "addTrackToPlaylist" -> {
                val pid = payload.i64("playlistId"); val tid = payload.i64("trackId")
                if (pid > 0 && tid > 0) handleModifyPlaylistTrack(pid, tid, true)
            }
            "removeTrackFromPlaylist" -> {
                val pid = payload.i64("playlistId"); val tid = payload.i64("trackId")
                if (pid > 0 && tid > 0) handleModifyPlaylistTrack(pid, tid, false)
            }
            "deletePlaylist" -> { val pid = payload.i64("playlistId"); if (pid > 0) handleDeletePlaylist(pid) }

            "loadLyrics" -> handleLoadLyrics(payload)
            "nudgeLyrics" -> handleNudgeLyrics(payload.dbl("seconds", 0.0))
            "retryLyrics" -> handleRetryLyrics()
            "setLyricsFollow" -> { /* follow toggle is a UI preference */ }

            "updateSettings" -> handleUpdateSettings(payload)
            "reportUiContext" -> uiView = payload.str("view").ifEmpty { "discover" }
            "checkNetwork" -> checkNetworkNow()
            "checkUpdate" -> checkForUpdates(true)
            "downloadUpdate" -> downloadUpdate()
            "installUpdate" -> {
                val apk = host?.updateTempDir()?.let { File(it, "Aswain-android.apk") }
                if (apk != null && apk.exists()) {
                    emitUpdateDownloadState("installing", 100)
                    val path = apk.absolutePath
                    runOnMain { host?.installUpdateApk(path) }
                } else {
                    emitUpdateDownloadState("error", 0, "installer missing")
                }
            }
            "clearCache" -> {
                host?.clearWebCache()
                emit("cacheStats", JSONObject().put("bytes", 0L))
                toast("info", tr("Кэш очищен", "Cache cleared"))
            }
            "openExternal" -> { val u = payload.str("url"); if (u.isNotEmpty()) host?.openExternal(u) }
            "openBrowserCheck" -> host?.openExternal(payload.str("url").ifEmpty { "https://soundcloud.com/discover" })
            "copyText" -> {
                val text = payload.str("text")
                if (text.isNotEmpty()) {
                    host?.copyToClipboard(text)
                    if (payload.bool("notify", true)) toast("info", tr("Ссылка скопирована", "Link copied"))
                }
            }

            // ---- desktop-only features kept benign on mobile ----
            "saveCustomMix", "deleteSavedCustomMix", "deleteCustomMixHistory", "clearCustomMixHistory" -> emitCustomMixesState()
            "searchMixCandidates" -> emit(
                "mixCandidatesLoaded",
                JSONObject().put("query", payload.str("query")).put("tracks", JSONArray()).put("error", "")
            )
            "generateCustomMix" -> {
                emit("customMixGenerated", JSONObject().put("mix", JSONObject.NULL).put("error", tr("Сборники недоступны в мобильной версии", "Custom mixes are not available on mobile")))
                toast("info", tr("Сборники недоступны в мобильной версии", "Custom mixes are not available on mobile"))
            }
            "playCustomMix" -> { /* not supported */ }
            "syncTasteProfile" -> emitTasteProfile(savedTasteJson())
            "saveOffline", "removeOffline", "exportTrack" -> toast("info", tr("Недоступно в мобильной версии", "Not available in the mobile version"))
            "loadOffline" -> emit("offlineLoaded", JSONObject().put("tracks", JSONArray()).put("totalBytes", 0L))
            "loadStats" -> emit(
                "statsLoaded",
                JSONObject()
                    .put("totalPlays", 0)
                    .put("totalDurationMs", 0L)
                    .put("uniqueTracks", 0)
                    .put("uniqueArtists", 0)
                    .put("topTracks", JSONArray())
                    .put("topArtists", JSONArray())
                    .put("topMixes", JSONArray())
            )
            "clearStats" -> {
                emit(
                    "statsLoaded",
                    JSONObject()
                        .put("totalPlays", 0)
                        .put("totalDurationMs", 0L)
                        .put("uniqueTracks", 0)
                        .put("uniqueArtists", 0)
                        .put("topTracks", JSONArray())
                        .put("topArtists", JSONArray())
                        .put("topMixes", JSONArray())
                )
                toast("info", tr("Статистика очищена", "Listening stats cleared"))
            }
            "toggleMiniMode" -> emit("miniModeUpdated", JSONObject().put("miniMode", false))
            "djSetMode", "djDeckTransport", "djDeckTempo", "djDeckMixer", "djSetCrossfader" -> { /* desktop-only */ }
            "winMinimize", "winToggleMaximize", "winClose", "winStartDrag", "winResizeTop", "exitApp" -> {
                if (action == "exitApp") runOnMain { /* handled by activity if needed */ }
            }
        }
    }

    // ------------------------------------------------------- Lyrics (LRCLIB)

    private fun composeLyricsPayloadLocked(req: JSONObject, key: String): JSONObject {
        val p = try {
            JSONObject(lyricsBase.toString())
        } catch (_: Exception) {
            JSONObject().put("state", "idle")
        }
        p.put("trackId", req.optLong("trackId", 0L))
        p.put("title", req.optString("title", ""))
        p.put("artist", req.optString("artist", ""))
        if (p.optString("state") == "synced") p.put("offset", lyricsOffsets[key] ?: 0.0)
        return p
    }

    private fun handleLoadLyrics(payload: JSONObject) {
        var title = payload.str("title")
        var artist = payload.str("artist")
        var url = payload.str("url")
        var duration = payload.dbl("durationSec", 0.0)
        var trackId = payload.i64("trackId")
        if (title.isEmpty() || artist.isEmpty()) {
            val at = activeTrack ?: return
            if (title.isEmpty()) title = at.title
            if (artist.isEmpty()) artist = at.artistName
            if (url.isEmpty()) url = at.permalinkUrl
            if (trackId == 0L) trackId = at.id
            if (!(duration > 0.0)) duration = at.durationMs / 1000.0
        }
        if (title.isEmpty()) return
        val key = if (url.isNotEmpty()) url else "$artist\n$title"
        val req = JSONObject()
            .put("trackId", trackId)
            .put("title", title)
            .put("artist", artist)
            .put("url", url)
            .put("durationSec", duration)
        var out = JSONObject()
        var ticket = 0L
        var needFetch = false
        synchronized(lyricsLock) {
            lyricsRequest = req
            lyricsKey = key
            ticket = lyricsGen.incrementAndGet()
            val cached = lyricsCache[key]
            if (cached != null) {
                lyricsBase = cached
            } else {
                lyricsBase = JSONObject().put("state", "loading")
                needFetch = true
            }
            out = composeLyricsPayloadLocked(req, key)
        }
        emit("lyricsUpdated", out)
        if (needFetch) {
            scope.launch { fetchLyrics(req, key, ticket) }
        }
    }

    private fun handleNudgeLyrics(seconds: Double) {
        if (!seconds.isFinite()) return
        var out: JSONObject? = null
        synchronized(lyricsLock) {
            val req = lyricsRequest ?: return
            if (lyricsBase.optString("state") != "synced" || lyricsKey.isEmpty()) return
            val cur = lyricsOffsets[lyricsKey] ?: 0.0
            val next = Math.round((cur + seconds).coerceIn(-30.0, 30.0) * 10.0) / 10.0
            lyricsOffsets[lyricsKey] = next
            out = composeLyricsPayloadLocked(req, lyricsKey)
        }
        out?.let { emit("lyricsUpdated", it) }
    }

    private fun handleRetryLyrics() {
        var reqOut: JSONObject? = null
        var keyOut = ""
        var out: JSONObject? = null
        var ticket = 0L
        synchronized(lyricsLock) {
            val req = lyricsRequest ?: return
            val key = lyricsKey
            if (key.isEmpty()) return
            lyricsCache.remove(key)
            lyricsBase = JSONObject().put("state", "loading")
            ticket = lyricsGen.incrementAndGet()
            reqOut = req
            keyOut = key
            out = composeLyricsPayloadLocked(req, key)
        }
        emit("lyricsUpdated", out ?: return)
        val r = reqOut ?: return
        val k = keyOut
        scope.launch { fetchLyrics(r, k, ticket) }
    }

    private fun fetchLyrics(req: JSONObject, key: String, ticket: Long) {
        val base = try {
            val look = Lyrics.lookUpLyrics(req.str("title"), req.str("artist"), req.dbl("durationSec", 0.0)) { url ->
                try {
                    val request = Request.Builder().url(url)
                        .header("User-Agent", "aswain/0.0.4 (https://github.com/0kVoid/aswain)")
                        .header("Accept", "application/json")
                        .build()
                    lyricsHttp.newCall(request).execute().use { resp ->
                        Pair(resp.code, resp.body?.string() ?: "")
                    }
                } catch (_: Exception) {
                    null
                }
            }
            val rec = look.record
            if (rec == null) {
                val q = look.searched
                JSONObject()
                    .put("state", "none")
                    .put(
                        "searched",
                        JSONObject()
                            .put("artist", q?.artist ?: req.str("artist"))
                            .put("track", q?.track ?: req.str("title"))
                    )
            } else {
                val st = Lyrics.buildState(rec, look.synced)
                if (st.optString("state") == "none") {
                    st.put("searched", JSONObject().put("artist", req.str("artist")).put("track", req.str("title")))
                }
                st
            }
        } catch (_: Exception) {
            JSONObject().put("state", "error")
        }
        var out: JSONObject? = null
        synchronized(lyricsLock) {
            if (base.optString("state") != "error") {
                lyricsCache[key] = JSONObject(base.toString())
            }
            if (ticket == lyricsGen.get() && key == lyricsKey) {
                val cur = lyricsRequest
                if (cur != null) {
                    lyricsBase = base
                    out = composeLyricsPayloadLocked(cur, key)
                }
            }
        }
        out?.let { emit("lyricsUpdated", it) }
    }

    // ------------------------------------------------------- Queue edit handlers

    private fun handlePlayList(payload: JSONObject) {
        val tracks = ArrayList<Track>()
        val arr = payload.arr("tracks")
        if (arr != null) {
            for (i in 0 until arr.length()) {
                val item = arr.optJSONObject(i) ?: continue
                val id = item.i64("id")
                if (id <= 0) continue
                val cached = api.getCachedTrack(id)
                if (cached != null) {
                    cached.liked = item.bool("liked", cached.liked)
                    cached.reposted = item.bool("reposted", cached.reposted)
                    tracks.add(cached)
                } else {
                    val t = trackFromUiPayload(item) ?: continue
                    t.liked = item.bool("liked", false)
                    t.reposted = item.bool("reposted", false)
                    tracks.add(t)
                }
            }
        }
        if (tracks.isEmpty()) return
        val startIdx = payload.i64("startIndex", 0).toInt()
        val hasExplicitShuffle = payload.has("shuffle") && payload.opt("shuffle") is Boolean
        val requestedShuffle = if (hasExplicitShuffle) payload.bool("shuffle") else false
        val ctxObj = payload.obj("context")
        val ctx = if (ctxObj != null) PlaybackContext(
            kind = ctxObj.str("kind"),
            id = ctxObj.i64("id"),
            urn = ctxObj.str("urn"),
            title = ctxObj.str("title"),
            permalinkUrl = ctxObj.str("permalinkUrl"),
        ) else PlaybackContext()

        consecutiveErrors.set(0)
        val mixRefresh = ctx.urn.startsWith("local:custom_mix:").not() &&
            (ctx.kind == "mix" || ctx.kind == "playlist" || ctx.kind == "album") && ctx.title.isNotEmpty()
        if (mixRefresh) {
            val cached = api.getCachedPlaylist(ctx.id, ctx.urn)
            if (cached != null) api.recordMixPlay(cached)
            else if (ctx.urn.isNotEmpty() || ctx.id > 0) {
                api.recordMixPlay(
                    Playlist(
                        id = ctx.id,
                        urn = ctx.urn,
                        title = ctx.title,
                        permalinkUrl = ctx.permalinkUrl,
                        isMix = ctx.kind == "mix",
                        isAlbum = ctx.kind == "album",
                    )
                )
            }
        }
        val isWaveCtx = ctx.kind == "wave"
        if (isWaveCtx) {
            synchronized(waveSeen) { for (t in tracks) waveSeen.add(t.id) }
        }
        runOnMain {
            activeContext = ctx
            pendingSeekMs = 0L
            synchronized(queueLock) {
                if (hasExplicitShuffle) queue.setShuffle(requestedShuffle)
                queue.setQueue(tracks, startIdx)
            }
            emitQueueState()
            playCurrentInQueue()
            if (isWaveCtx) maybeRefillWave()
        }
        if (mixRefresh) emitRecentMixesNow()
    }

    private fun handleRemoveQueue(index: Int) {
        var empty = false
        val removed = synchronized(queueLock) {
            val ok = queue.removeAt(index)
            empty = queue.tracks.isEmpty()
            ok
        }
        if (!removed) return
        if (empty) {
            runOnMain {
                service?.stopAndClear()
                activeTrack = null
                lastState = "idle"
                activeContext = PlaybackContext()
                persistQueueState()
                emitNowPlaying(null, false, "")
                emitProgress("idle", 0.0, 0.0, 0.0, "")
            }
        }
        emitQueueState()
        persistQueueState()
    }

    private fun handleClearQueue() {
        runOnMain {
            service?.stopAndClear()
            synchronized(queueLock) { queue.clear() }
            activeTrack = null
            activeContext = PlaybackContext()
            lastState = "idle"
            pendingSeekMs = 0L
            lastPositionMs = 0L
            playGen.incrementAndGet()
            syncWaveSeenFromQueue()
            persistQueueState()
            emitQueueState()
            emitNowPlaying(null, false, "")
            emitProgress("idle", 0.0, 0.0, 0.0, "")
        }
    }

    private fun syncWaveSeenFromQueue() {
        synchronized(waveSeen) {
            waveSeen.clear()
            synchronized(queueLock) { for (t in queue.tracks) waveSeen.add(t.id) }
        }
    }

    private fun handleEnqueueNext(payload: JSONObject) {
        val id = payload.i64("id")
        if (id <= 0) return
        val cached = api.getCachedTrack(id)
        val t = cached ?: (trackFromUiPayload(payload) ?: return)
        synchronized(queueLock) { queue.enqueueNext(t) }
        emitQueueState()
        persistQueueState()
        toast("info", tr("Добавлено следующим в очередь", "Added to play next"))
    }

    companion object {
        private const val FALLBACK_VERSION = "1.0.0.0.0.0"
        private const val RELEASE_PAGE_URL = "https://github.com/0kVoid/aswain/releases/tag/aswain"
    }
}
