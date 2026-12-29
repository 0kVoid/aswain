package com.aswain.mobile

import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.os.Binder
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.SystemClock
import androidx.core.app.NotificationCompat
import androidx.core.net.toUri
import androidx.media3.common.AudioAttributes
import androidx.media3.common.C
import androidx.media3.common.MediaItem
import androidx.media3.common.MediaMetadata
import androidx.media3.common.PlaybackException
import androidx.media3.common.PlaybackParameters
import androidx.media3.common.Player
import androidx.media3.datasource.DefaultHttpDataSource
import androidx.media3.exoplayer.DefaultRenderersFactory
import androidx.media3.exoplayer.ExoPlayer
import androidx.media3.exoplayer.audio.AudioSink
import androidx.media3.exoplayer.audio.DefaultAudioSink
import androidx.media3.exoplayer.hls.HlsMediaSource
import androidx.media3.exoplayer.source.MediaSource
import androidx.media3.exoplayer.source.ProgressiveMediaSource
import androidx.media3.session.MediaSession
import androidx.media3.session.MediaSessionService
import java.util.IdentityHashMap
import java.util.concurrent.CopyOnWriteArrayList
import kotlin.math.cos
import kotlin.math.sin

/**
 * Foreground media playback service. Owns the active ExoPlayer; the backend resolves the
 * stream URL for the current queue item and hands it over as a fully typed MediaSource.
 *
 * Crossfade uses a second, preloaded ExoPlayer: when the active track reaches the fade window
 * the standby starts at volume 0 and both players are faded with an equal-power curve, then
 * the old player is released and the standby becomes the active one.
 */
class PlaybackService : MediaSessionService() {

    interface Listener {
        fun onPlaybackStateChanged(state: String)
        fun onPlaybackEnded()
        fun onPlaybackFailed(message: String)
        fun onPositionTick(state: String, positionMs: Long, durationMs: Long, bufferedMs: Long)
        /** Called a few seconds before a crossfade window so the backend can resolve the next track. */
        fun onCrossfadePrep()
        /** Called when the standby track has become the audible active track (queue must advance). */
        fun onCrossfadeStarted(track: Track)
    }

    inner class LocalBinder : Binder() {
        fun service(): PlaybackService = this@PlaybackService
    }

    private val binder = LocalBinder()
    private val dspProcessors = CopyOnWriteArrayList<MobileDspProcessor>()
    private val playerProcessors = IdentityHashMap<ExoPlayer, MobileDspProcessor>()
    @Volatile
    private var latestSettings: AppSettings? = null
    @Volatile
    private var baseVolume: Float = 1f
    private var playerHandlesFocus = true

    private lateinit var player: ExoPlayer
    private var standbyPlayer: ExoPlayer? = null
    private var standbyTrack: Track? = null
    private var standbyStream: ResolvedStream? = null

    private var fadingPlayer: ExoPlayer? = null
    private var fadeInProgress = false
    private var fadeRunnable: Runnable? = null
    private var fadeStartMs = 0L
    private var fadeDurationMs = 1L
    private var prepRequestedMediaId: String? = null
    private var debugLog = false

    private var mediaSession: MediaSession? = null
    private val handler = Handler(Looper.getMainLooper())
    @Volatile
    var listener: Listener? = null
    var hasMedia: Boolean = false
        private set

    private val httpFactory: DefaultHttpDataSource.Factory by lazy {
        DefaultHttpDataSource.Factory()
            .setUserAgent(
                "Mozilla/5.0 (Linux; Android 14; Mobile) AppleWebKit/537.36 (KHTML, like Gecko) " +
                    "Chrome/126.0.0.0 Mobile Safari/537.36"
            )
            .setConnectTimeoutMs(15000)
            .setReadTimeoutMs(25000)
            .setAllowCrossProtocolRedirects(true)
    }

    val stateLabel: String
        get() = when {
            !hasMedia -> "idle"
            player.playbackState == Player.STATE_BUFFERING -> "buffering"
            player.playbackState == Player.STATE_ENDED -> "ended"
            player.isPlaying -> "playing"
            player.playWhenReady -> "buffering"
            else -> "paused"
        }

    private val ticker = object : Runnable {
        override fun run() {
            val l = listener
            val state = stateLabel
            if (l != null && hasMedia) {
                val dur = player.duration
                val durationMs = if (dur == C.TIME_UNSET || dur < 0) 0L else dur
                l.onPositionTick(
                    state,
                    maxOf(0L, player.currentPosition),
                    durationMs,
                    maxOf(0L, player.bufferedPosition)
                )
            }
            maybeCrossfadeTick()
            if (hasMedia && (player.playWhenReady || player.playbackState == Player.STATE_BUFFERING || player.isPlaying)) {
                val fast = (latestSettings?.crossfadeSeconds ?: 0) > 0
                handler.postDelayed(this, if (fast) 200L else 500L)
            }
        }
    }

    // ------------------------------------------------------------ player construction

    private fun playbackParams(speed: Float, preservePitch: Boolean): PlaybackParameters {
        val sp = speed.coerceIn(0.25f, 4.0f)
        val pitch = if (preservePitch) 1f else sp
        return PlaybackParameters(sp, pitch)
    }

    private fun dspApply(proc: MobileDspProcessor, settings: AppSettings) {
        proc.setDsp(
            settings.eqBands.toFloatArray(),
            settings.boostPercent,
            settings.reverbPercent,
            settings.normalizeVolume
        )
    }

    private fun createPlayer(handleAudioFocus: Boolean): ExoPlayer {
        val processor = MobileDspProcessor()
        processor.debugLog = debugLog
        latestSettings?.let { dspApply(processor, it) }
        dspProcessors.add(processor)

        // Custom AudioSink so the DSP chain (EQ, boost, reverb, auto-level) sits inside ExoPlayer's
        // PCM pipeline right before AudioTrack. Float output stays off so our processor always
        // receives 16-bit PCM and the Sonic speed/pitch processor is kept by the default chain.
        val renderersFactory = object : DefaultRenderersFactory(this) {
            override fun buildAudioSink(
                context: Context,
                enableFloatOutput: Boolean,
                enableAudioTrackPlaybackParams: Boolean
            ): AudioSink {
                return DefaultAudioSink.Builder(context)
                    .setEnableFloatOutput(false)
                    .setEnableAudioTrackPlaybackParams(enableAudioTrackPlaybackParams)
                    .setAudioProcessors(arrayOf(processor))
                    .build()
            }
        }
        val attrs = AudioAttributes.Builder()
            .setUsage(C.USAGE_MEDIA)
            .setContentType(C.AUDIO_CONTENT_TYPE_MUSIC)
            .build()
        val p = ExoPlayer.Builder(this)
            .setRenderersFactory(renderersFactory)
            .setAudioAttributes(attrs, handleAudioFocus)
            .setHandleAudioBecomingNoisy(true)
            .setWakeMode(C.WAKE_MODE_NETWORK)
            .build()
        latestSettings?.let { p.playbackParameters = playbackParams(it.playbackSpeed, it.preservePitch) }
        p.volume = if (hasMedia) baseVolume else 1f
        playerProcessors[p] = processor
        p.addListener(playerListener(p))
        return p
    }

    private fun releasePlayer(p: ExoPlayer) {
        try {
            p.stop()
            p.clearMediaItems()
        } catch (_: Exception) {
        }
        playerProcessors.remove(p)?.let { dspProcessors.remove(it) }
        try {
            p.release()
        } catch (_: Exception) {
        }
    }

    private fun playerListener(p: ExoPlayer): Player.Listener = object : Player.Listener {
        override fun onPlaybackStateChanged(playbackState: Int) {
            if (p !== player) return
            when (playbackState) {
                Player.STATE_BUFFERING -> {
                    listener?.onPlaybackStateChanged("buffering")
                    scheduleTicker(true)
                }
                Player.STATE_READY -> {
                    listener?.onPlaybackStateChanged(stateLabel)
                    scheduleTicker(true)
                }
                Player.STATE_ENDED -> {
                    handler.removeCallbacks(ticker)
                    listener?.onPlaybackEnded()
                }
                Player.STATE_IDLE -> {
                    handler.removeCallbacks(ticker)
                }
            }
        }

        override fun onIsPlayingChanged(isPlaying: Boolean) {
            if (p !== player) return
            if (player.playbackState == Player.STATE_READY || player.playbackState == Player.STATE_BUFFERING) {
                listener?.onPlaybackStateChanged(stateLabel)
            }
            scheduleTicker(isPlaying)
        }

        override fun onPlayerError(error: PlaybackException) {
            if (p !== player) return
            handler.removeCallbacks(ticker)
            val msg = error.errorCodeName + ": " + (error.message ?: "Playback error")
            listener?.onPlaybackFailed(msg)
        }
    }

    private fun sessionActivityIntent(): PendingIntent = PendingIntent.getActivity(
        this,
        0,
        Intent(this, MainActivity::class.java),
        PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
    )

    private fun rebuildMediaSession() {
        try {
            mediaSession?.release()
        } catch (_: Exception) {
        }
        mediaSession = MediaSession.Builder(this, player)
            .setSessionActivity(sessionActivityIntent())
            .build()
    }

    // ------------------------------------------------------------ lifecycle

    override fun onCreate() {
        super.onCreate()
        debugLog = (applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0
        player = createPlayer(handleAudioFocus = true)
        mediaSession = MediaSession.Builder(this, player)
            .setSessionActivity(sessionActivityIntent())
            .build()
    }

    override fun onGetSession(controllerInfo: MediaSession.ControllerInfo): MediaSession? = mediaSession

    private fun ensureForeground(track: Track) {
        try {
            val notif = NotificationCompat.Builder(this, AswainApp.CHANNEL_PLAYBACK)
                .setSmallIcon(R.drawable.ic_launcher_foreground)
                .setContentTitle(track.title.ifEmpty { "aswain" })
                .setContentText(track.artistName.ifEmpty { "aswain" })
                .setContentIntent(sessionActivityIntent())
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .setVisibility(NotificationCompat.VISIBILITY_PUBLIC)
                .setCategory(NotificationCompat.CATEGORY_TRANSPORT)
                .build()
            startForeground(AswainApp.NOTIFICATION_ID, notif)
        } catch (_: Exception) {
        }
    }

    private fun clearForeground() {
        try {
            stopForeground(STOP_FOREGROUND_REMOVE)
        } catch (_: Exception) {
        }
    }

    override fun onBind(intent: Intent?): IBinder? {
        if (intent?.action == ACTION_LOCAL_BIND) return binder
        return super.onBind(intent)
    }

    private fun scheduleTicker(immediate: Boolean) {
        handler.removeCallbacks(ticker)
        if (immediate) handler.post(ticker) else handler.postDelayed(ticker, 500)
    }

    private fun emitNow() {
        val l = listener ?: return
        if (!hasMedia) return
        val dur = player.duration
        val durationMs = if (dur == C.TIME_UNSET || dur < 0) 0L else dur
        l.onPositionTick(
            stateLabel,
            maxOf(0L, player.currentPosition),
            durationMs,
            maxOf(0L, player.bufferedPosition)
        )
    }

    // ------------------------------------------------------------ crossfade

    private fun releaseStandby() {
        standbyPlayer?.let { releasePlayer(it) }
        standbyPlayer = null
        standbyTrack = null
        standbyStream = null
    }

    private fun finishCrossfadeNow() {
        fadeRunnable?.let { handler.removeCallbacks(it) }
        fadeRunnable = null
        val wasFading = fadeInProgress
        fadeInProgress = false
        val old = fadingPlayer
        fadingPlayer = null
        if (old != null) releasePlayer(old)
        if (wasFading && ::player.isInitialized) player.volume = baseVolume
    }

    private fun cancelCrossfade() {
        releaseStandby()
        finishCrossfadeNow()
        prepRequestedMediaId = null
    }

    private fun maybeCrossfadeTick() {
        if (!hasMedia || fadeInProgress) return
        val s = latestSettings ?: return
        val cfMs = s.crossfadeSeconds * 1000L
        if (cfMs <= 0) return
        if (!player.isPlaying) return
        val dur = player.duration
        if (dur == C.TIME_UNSET || dur <= 0) return
        // Very short items cannot host a meaningful crossfade window.
        if (dur < cfMs * 2) return
        val pos = player.currentPosition
        val remaining = dur - pos
        if (remaining <= 0) return
        val mediaId = player.currentMediaItem?.mediaId ?: return

        if (standbyPlayer == null) {
            if (remaining <= cfMs + PREP_AHEAD_MS && prepRequestedMediaId != mediaId) {
                prepRequestedMediaId = mediaId
                listener?.onCrossfadePrep()
            }
            return
        }
        // Start the fade slightly before the window so it glides into the track boundary.
        if (remaining <= cfMs + 180L) {
            startCrossfade(s.crossfadeSeconds.coerceAtLeast(1))
        }
    }

    /** Backend resolved the next track: preload it silently on a standby player. */
    fun prepareCrossfade(stream: ResolvedStream, track: Track) {
        if (Looper.myLooper() != Looper.getMainLooper()) {
            handler.post { prepareCrossfade(stream, track) }
            return
        }
        if (!hasMedia || fadeInProgress) return
        releaseStandby()
        val next = createPlayer(handleAudioFocus = false)
        next.volume = 0f
        next.playWhenReady = false
        next.setMediaSource(buildSource(stream, track), 0L)
        next.prepare()
        standbyPlayer = next
        standbyTrack = track
        standbyStream = stream
        if (debugLog) android.util.Log.d("AswainDsp", "crossfade prepared track=${track.id}")
    }

    private fun startCrossfade(seconds: Int) {
        val old = player
        val next = standbyPlayer ?: return
        val track = standbyTrack ?: return
        standbyPlayer = null
        standbyTrack = null
        standbyStream = null
        prepRequestedMediaId = null

        fadeDurationMs = seconds.coerceIn(1, 8) * 1000L
        fadeStartMs = SystemClock.elapsedRealtime()
        fadingPlayer = old
        fadeInProgress = true

        // Switch the active player first so ticker, UI emissions and media session refer to the
        // incoming track while the outgoing one finishes its fade-out.
        player = next
        playerHandlesFocus = false
        player.volume = 0f
        player.playWhenReady = true
        player.play()
        hasMedia = true
        rebuildMediaSession()
        ensureForeground(track)
        listener?.onCrossfadeStarted(track)
        scheduleTicker(true)
        if (debugLog) android.util.Log.d("AswainDsp", "crossfade start track=${track.id} sec=$seconds")

        val runnable = object : Runnable {
            override fun run() {
                if (!fadeInProgress) return
                val elapsed = SystemClock.elapsedRealtime() - fadeStartMs
                val t = (elapsed.toFloat() / fadeDurationMs.toFloat()).coerceIn(0f, 1f)
                val gainIn = sin(t * (Math.PI / 2.0)).toFloat()
                val gainOut = cos(t * (Math.PI / 2.0)).toFloat()
                player.volume = (baseVolume * gainIn).coerceIn(0f, 1f)
                fadingPlayer?.volume = (baseVolume * gainOut).coerceIn(0f, 1f)
                if (t >= 1f) {
                    finishCrossfadeNow()
                } else {
                    handler.postDelayed(this, FADE_TICK_MS)
                }
            }
        }
        fadeRunnable = runnable
        handler.post(runnable)
    }

    // ------------------------------------------------------------ playback API

    private fun buildSource(stream: ResolvedStream, track: Track): MediaSource {
        val isHls = stream.protocol == "hls" || stream.mimeType.contains("mpegurl") ||
            stream.mimeType.contains("m3u8") || stream.url.contains(".m3u8")
        val metadata = MediaMetadata.Builder()
            .setTitle(track.title)
            .setArtist(track.artistName)
            .setArtworkUri(track.artworkUrl.takeIf { it.isNotEmpty() }?.toUri())
            .build()
        val item = MediaItem.Builder()
            .setMediaId(track.id.toString())
            .setUri(stream.url.toUri())
            .setMediaMetadata(metadata)
            .build()
        return if (isHls) {
            HlsMediaSource.Factory(httpFactory).setAllowChunklessPreparation(true).createMediaSource(item)
        } else {
            ProgressiveMediaSource.Factory(httpFactory).createMediaSource(item)
        }
    }

    /** Starts playback of a resolved stream. Must be called on the main thread. */
    fun play(stream: ResolvedStream, track: Track, startPositionMs: Long = 0L) {
        cancelCrossfade()
        val source = buildSource(stream, track)
        hasMedia = true
        ensureForeground(track)
        player.volume = baseVolume
        player.setMediaSource(source, startPositionMs.coerceAtLeast(0L))
        player.prepare()
        player.playWhenReady = true
        player.play()
        scheduleTicker(true)
    }

    fun pause() {
        if (fadeInProgress) finishCrossfadeNow()
        player.playWhenReady = false
        player.pause()
        handler.removeCallbacks(ticker)
        emitNow()
        listener?.onPlaybackStateChanged("paused")
    }

    fun resume() {
        if (!hasMedia) return
        if (player.playbackState == Player.STATE_ENDED) {
            player.seekTo(0)
        }
        player.playWhenReady = true
        player.play()
        scheduleTicker(true)
    }

    fun seekTo(ms: Long) {
        if (!hasMedia) return
        if (fadeInProgress) finishCrossfadeNow()
        player.seekTo(ms.coerceAtLeast(0L))
        scheduleTicker(true)
    }

    fun stopAndClear() {
        handler.removeCallbacks(ticker)
        cancelCrossfade()
        hasMedia = false
        clearForeground()
        player.stop()
        player.clearMediaItems()
        if (!playerHandlesFocus) {
            try {
                mediaSession?.release()
            } catch (_: Exception) {
            }
            mediaSession = null
            val old = player
            releasePlayer(old)
            player = createPlayer(handleAudioFocus = true)
            playerHandlesFocus = true
            rebuildMediaSession()
        }
        player.volume = baseVolume
    }

    fun setVolume(volume: Float) {
        val v = volume.coerceIn(0f, 1f)
        baseVolume = v
        if (!fadeInProgress) {
            player.volume = v
            standbyPlayer?.volume = 0f
        }
    }

    /**
     * Pushes every audio-processor setting to the DSP pipeline. Speed/pitch is applied by
     * ExoPlayer's Sonic processor: preservePitch=true keeps pitch constant, otherwise the track
     * speeds up and rises in pitch together (like the desktop vinyl/tempo mode).
     */
    fun applyDsp(settings: AppSettings) {
        latestSettings = settings
        for (proc in dspProcessors) dspApply(proc, settings)
        val params = playbackParams(settings.playbackSpeed, settings.preservePitch)
        if (debugLog) {
            android.util.Log.d(
                "AswainDsp",
                "params speed=${params.speed} pitch=${params.pitch} main=${Looper.myLooper() == Looper.getMainLooper()}"
            )
        }
        if (::player.isInitialized) player.playbackParameters = params
        standbyPlayer?.playbackParameters = params
        fadingPlayer?.playbackParameters = params
        if (settings.crossfadeSeconds <= 0) releaseStandby()
    }

    fun setPlayback(speed: Float, preservePitch: Boolean) {
        val params = playbackParams(speed, preservePitch)
        player.playbackParameters = params
        standbyPlayer?.playbackParameters = params
        fadingPlayer?.playbackParameters = params
    }

    fun setSpeed(speed: Float) {
        setPlayback(speed, true)
    }

    private val spectrumOut = FloatArray(MobileDspProcessor.SPECTRUM_BINS)

    /** Computes the current 64-band spectrum of the active player. Call from the main thread. */
    fun spectrumBars(): FloatArray? {
        if (!::player.isInitialized) return null
        val proc = playerProcessors[player] ?: return null
        proc.computeSpectrum(spectrumOut)
        return spectrumOut
    }

    val isPlaying: Boolean get() = hasMedia && player.isPlaying
    val playbackState: Int get() = player.playbackState
    val positionMs: Long get() = if (hasMedia) maxOf(0L, player.currentPosition) else 0L

    override fun onTaskRemoved(rootIntent: Intent?) {
        if (!player.playWhenReady || player.mediaItemCount == 0) {
            stopSelf()
        }
        // Keep playing in background when audio is active.
    }

    override fun onDestroy() {
        handler.removeCallbacks(ticker)
        fadeRunnable?.let { handler.removeCallbacks(it) }
        fadeRunnable = null
        fadeInProgress = false
        releaseStandby()
        fadingPlayer?.let { releasePlayer(it) }
        fadingPlayer = null
        listener = null
        clearForeground()
        try {
            mediaSession?.release()
        } catch (_: Exception) {
        }
        mediaSession = null
        if (::player.isInitialized) releasePlayer(player)
        dspProcessors.clear()
        playerProcessors.clear()
        super.onDestroy()
    }

    companion object {
        const val ACTION_LOCAL_BIND = "com.aswain.mobile.action.LOCAL_BIND"
        private const val PREP_AHEAD_MS = 4000L
        private const val FADE_TICK_MS = 40L
    }
}
