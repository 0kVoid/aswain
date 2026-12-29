package com.aswain.mobile

import androidx.media3.common.C
import androidx.media3.common.audio.AudioProcessor
import androidx.media3.common.audio.AudioProcessor.AudioFormat
import androidx.media3.common.audio.BaseAudioProcessor
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.log10
import kotlin.math.max
import kotlin.math.pow
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.math.sqrt
import kotlin.math.tanh

/**
 * Mobile port of the desktop AudioDsp chain: 10-band peaking EQ, boost with soft limiter,
 * Schroeder reverb, auto-level (normalize) and smoothed bypass. Runs inside ExoPlayer's audio
 * pipeline (see PlaybackService) and never allocates in the per-block hot path.
 *
 * Parameters are pushed from the main thread via [setDsp]; the audio thread picks them up at the
 * start of the next PCM block.
 */
class MobileDspProcessor : BaseAudioProcessor() {

    // ------------------------------------------------------------ shared parameters

    @Volatile private var version: Int = 0
    @Volatile private var targetBands: FloatArray = FloatArray(BANDS) { 0f }
    @Volatile private var targetBoostPercent: Int = 100
    @Volatile private var targetReverbPercent: Int = 0
    @Volatile private var targetNormalize: Boolean = false

    @Volatile var debugLog: Boolean = false

    fun setDsp(bandsDb: FloatArray, boostPercent: Int, reverbPercent: Int, normalize: Boolean) {
        val copy = FloatArray(BANDS)
        for (i in 0 until BANDS) {
            val v = if (i < bandsDb.size) bandsDb[i] else 0f
            copy[i] = if (v.isNaN()) 0f else v.coerceIn(-12f, 12f)
        }
        targetBands = copy
        targetBoostPercent = boostPercent.coerceIn(0, 600)
        targetReverbPercent = reverbPercent.coerceIn(0, 100)
        targetNormalize = normalize
        version += 1
    }

    // ------------------------------------------------------------ audio-thread state

    private var appliedVersion = -1
    private var sampleRate = 44100
    private var channelCount = 2
    private var encoding = C.ENCODING_PCM_16BIT

    private var boostScale = 1f
    private var reverbRatio = 0f
    private var normalizeEnabled = false
    private var eqActive = false

    // Biquad coefficients (shared by channels) and per-channel state.
    private val cB0 = DoubleArray(BANDS)
    private val cB1 = DoubleArray(BANDS)
    private val cB2 = DoubleArray(BANDS)
    private val cA1 = DoubleArray(BANDS)
    private val cA2 = DoubleArray(BANDS)
    private val bandActive = BooleanArray(BANDS)
    private val z1L = DoubleArray(BANDS)
    private val z2L = DoubleArray(BANDS)
    private val z1R = DoubleArray(BANDS)
    private val z2R = DoubleArray(BANDS)

    private var reverbBuffersReady = false
    private val combL = Array(NUM_COMBS) { FloatArray(0) }
    private val combR = Array(NUM_COMBS) { FloatArray(0) }
    private val combIdxL = IntArray(NUM_COMBS)
    private val combIdxR = IntArray(NUM_COMBS)
    private val combStoreL = FloatArray(NUM_COMBS)
    private val combStoreR = FloatArray(NUM_COMBS)
    private val allpassL = Array(NUM_ALLPASS) { FloatArray(0) }
    private val allpassR = Array(NUM_ALLPASS) { FloatArray(0) }
    private val allpassIdxL = IntArray(NUM_ALLPASS)
    private val allpassIdxR = IntArray(NUM_ALLPASS)
    private var preDelayL = FloatArray(0)
    private var preDelayR = FloatArray(0)
    private var preDelayIdx = 0

    private var smoothedGain = 1f
    private var smoothedWet = 0f
    private var wetLpL = 0f
    private var wetLpR = 0f
    private var normEnvSq = 0.04f
    private var smoothedNormGain = 1f

    // Spectrum capture (mirrors the desktop AudioDsp constants and Goertzel analysis).
    private val spectrumRing = FloatArray(SPECTRUM_WINDOW_SIZE)
    @Volatile private var spectrumWritePos: Long = 0L
    private val spectrumHann = FloatArray(SPECTRUM_WINDOW_SIZE)
    private val spectrumCoeff = DoubleArray(SPECTRUM_BINS)
    private val spectrumSamples = FloatArray(SPECTRUM_WINDOW_SIZE)
    private val smoothedSpectrum = FloatArray(SPECTRUM_BINS)
    private var spectrumTablesRate = 0
    private var lastSpectrumWritePos: Long = 0L

    // ------------------------------------------------------------ AudioProcessor

    override fun onConfigure(inputAudioFormat: AudioFormat): AudioFormat {
        if (inputAudioFormat.encoding != C.ENCODING_PCM_16BIT && inputAudioFormat.encoding != C.ENCODING_PCM_FLOAT) {
            throw AudioProcessor.UnhandledAudioFormatException(inputAudioFormat)
        }
        sampleRate = inputAudioFormat.sampleRate
        channelCount = inputAudioFormat.channelCount
        encoding = inputAudioFormat.encoding
        ensureSpectrumTables()
        allocateReverbBuffers()
        appliedVersion = -1
        return inputAudioFormat
    }

    override fun onFlush() {
        resetFilterState()
        // Pick up parameters that may have changed while the player was idle.
        appliedVersion = -1
    }

    override fun onReset() {
        resetFilterState()
        appliedVersion = -1
        reverbBuffersReady = false
    }

    private fun resetFilterState() {
        for (i in 0 until BANDS) {
            z1L[i] = 0.0; z2L[i] = 0.0; z1R[i] = 0.0; z2R[i] = 0.0
        }
        clearReverbBuffers()
        smoothedGain = 1f
        smoothedWet = 0f
        wetLpL = 0f
        wetLpR = 0f
        normEnvSq = 0.04f
        smoothedNormGain = 1f
    }

    private fun allocateReverbBuffers() {
        val scale = sampleRate / REFERENCE_SAMPLE_RATE
        for (i in 0 until NUM_COMBS) {
            combL[i] = FloatArray(maxOf(1, (COMB_LENGTHS[i] * scale).roundToInt()))
            combR[i] = FloatArray(maxOf(1, ((COMB_LENGTHS[i] + STEREO_SPREAD) * scale).roundToInt()))
        }
        for (i in 0 until NUM_ALLPASS) {
            allpassL[i] = FloatArray(maxOf(1, (ALLPASS_LENGTHS[i] * scale).roundToInt()))
            allpassR[i] = FloatArray(maxOf(1, ((ALLPASS_LENGTHS[i] + STEREO_SPREAD) * scale).roundToInt()))
        }
        val preDelayLen = maxOf(1, (PRE_DELAY_FRAMES * scale).roundToInt())
        preDelayL = FloatArray(preDelayLen)
        preDelayR = FloatArray(preDelayLen)
        reverbBuffersReady = true
    }

    private fun clearReverbBuffers() {
        if (!reverbBuffersReady) return
        for (i in 0 until NUM_COMBS) {
            combL[i].fill(0f); combR[i].fill(0f)
            combIdxL[i] = 0; combIdxR[i] = 0
            combStoreL[i] = 0f; combStoreR[i] = 0f
        }
        for (i in 0 until NUM_ALLPASS) {
            allpassL[i].fill(0f); allpassR[i].fill(0f)
            allpassIdxL[i] = 0; allpassIdxR[i] = 0
        }
        preDelayL.fill(0f); preDelayR.fill(0f)
        preDelayIdx = 0
        wetLpL = 0f; wetLpR = 0f
    }

    private fun applyPendingParams() {
        val bands = targetBands
        var active = false
        val sr = sampleRate.toDouble()
        for (i in 0 until BANDS) {
            val db = bands[i]
            val freq = BAND_FREQS[i]
            if (!db.isNaN() && abs(db) >= 0.05f && freq < sr * 0.45) {
                active = true
                bandActive[i] = true
                val a = 10.0.pow(db / 40.0)
                val w0 = 2.0 * Math.PI * freq / sr
                val cosW0 = cos(w0)
                val alpha = sin(w0) / (2.0 * EQ_Q)
                val a0 = 1.0 + alpha / a
                cB0[i] = (1.0 + alpha * a) / a0
                cB1[i] = (-2.0 * cosW0) / a0
                cB2[i] = (1.0 - alpha * a) / a0
                cA1[i] = (-2.0 * cosW0) / a0
                cA2[i] = (1.0 - alpha / a) / a0
            } else {
                bandActive[i] = false
            }
        }
        eqActive = active
        boostScale = targetBoostPercent / 100f
        reverbRatio = targetReverbPercent.coerceIn(0, 100) / 100f
        normalizeEnabled = targetNormalize
        appliedVersion = version
        if (debugLog) {
            android.util.Log.d(
                "AswainDsp",
                "apply eq=$active boost=${boostScale} reverb=${reverbRatio} norm=${normalizeEnabled} " +
                    "sr=$sampleRate ch=$channelCount enc=$encoding"
            )
        }
    }

    override fun queueInput(inputBuffer: ByteBuffer) {
        val bytes = inputBuffer.remaining()
        if (bytes <= 0) return

        val ch = channelCount
        val isFloat = encoding == C.ENCODING_PCM_FLOAT
        val isShort = encoding == C.ENCODING_PCM_16BIT
        if ((ch != 1 && ch != 2) || (!isShort && !isFloat)) {
            val out = replaceOutputBuffer(bytes)
            out.put(inputBuffer)
            out.flip()
            return
        }

        if (appliedVersion != version) applyPendingParams()
        if (!reverbBuffersReady) allocateReverbBuffers()

        val frameBytes = ch * if (isFloat) 4 else 2
        val frames = bytes / frameBytes
        val out = replaceOutputBuffer(bytes)
        if (frames == 0) {
            out.put(inputBuffer)
            out.flip()
            return
        }
        if (inputBuffer.order() != ByteOrder.LITTLE_ENDIAN) inputBuffer.order(ByteOrder.LITTLE_ENDIAN)
        if (out.order() != ByteOrder.LITTLE_ENDIAN) out.order(ByteOrder.LITTLE_ENDIAN)

        // Fast bypass when every stage is neutral and all smoothers have settled.
        val neutral = !eqActive && reverbRatio <= 0.0001f && smoothedWet < 0.0005f &&
            !normalizeEnabled && abs(boostScale - 1f) < 0.0005f && abs(smoothedGain - 1f) < 0.0002f &&
            abs(smoothedNormGain - 1f) < 0.0005f
        if (neutral) {
            smoothedGain = 1f
            smoothedWet = 0f
            smoothNormGainReset()
            capturePcm(inputBuffer, frames, ch, isFloat)
            out.put(inputBuffer)
            out.flip()
            return
        }

        val rateScale = sampleRate / REFERENCE_SAMPLE_RATE
        val smoothCoeff = 0.0030f * rateScale
        val normAttack = 0.00022f * rateScale
        val normRelease = 0.000018f * rateScale
        val normSmooth = 0.00025f * rateScale

        val shapedRev = if (reverbRatio > 0.001f) reverbRatio.toDouble().pow(0.72).toFloat() else 0f
        val targetWet = shapedRev * 0.80f
        val combFeedback = 0.78f + 0.165f * reverbRatio
        val combDamp = 0.25f - 0.07f * reverbRatio
        val targetGain = boostScale
        val visScale = boostScale.coerceIn(0.40f, 2.0f)

        var gain = smoothedGain
        var wet = smoothedWet
        var envSq = normEnvSq
        var normGain = smoothedNormGain
        var lpL = wetLpL
        var lpR = wetLpR
        var preIdx = preDelayIdx
        var writePos = spectrumWritePos

        val stereo = ch == 2
        val preLen = preDelayL.size

        for (f in 0 until frames) {
            var fl: Float
            var fr: Float
            if (isFloat) {
                fl = inputBuffer.float
                fr = if (stereo) inputBuffer.float else fl
            } else {
                fl = inputBuffer.short / 32768f
                fr = if (stereo) inputBuffer.short / 32768f else fl
            }

            // --- 10-band peaking EQ (transposed direct form II) ---
            if (eqActive) {
                var l = fl.toDouble()
                var r = fr.toDouble()
                for (i in 0 until BANDS) {
                    if (!bandActive[i]) continue
                    val b0 = cB0[i]; val b1 = cB1[i]; val b2 = cB2[i]
                    val a1 = cA1[i]; val a2 = cA2[i]
                    val outL = b0 * l + z1L[i]
                    z1L[i] = b1 * l - a1 * outL + z2L[i]
                    z2L[i] = b2 * l - a2 * outL
                    l = outL
                    val outR = b0 * r + z1R[i]
                    z1R[i] = b1 * r - a1 * outR + z2R[i]
                    z2R[i] = b2 * r - a2 * outR
                    r = outR
                }
                fl = l.toFloat()
                fr = r.toFloat()
            }

            // --- Schroeder reverb ---
            wet += (targetWet - wet) * smoothCoeff
            if (wet > 0.0005f || targetWet > 0.0005f) {
                val inL = (0.76f * fl + 0.24f * fr) * 0.115f
                val inR = (0.76f * fr + 0.24f * fl) * 0.115f
                val delL = preDelayL[preIdx]
                val delR = preDelayR[preIdx]
                preDelayL[preIdx] = inL
                preDelayR[preIdx] = inR
                preIdx += 1
                if (preIdx >= preLen) preIdx = 0

                var wetL = 0f
                var wetR = 0f
                for (c in 0 until NUM_COMBS) {
                    // left comb
                    val bufL = combL[c]
                    var idxL = combIdxL[c]
                    val outL = bufL[idxL]
                    var storeL = outL * (1f - combDamp) + combStoreL[c] * combDamp
                    if (abs(storeL) < 1e-15f) storeL = 0f
                    var nextL = delL + storeL * combFeedback
                    if (abs(nextL) < 1e-15f) nextL = 0f
                    bufL[idxL] = nextL
                    idxL += 1
                    if (idxL >= bufL.size) idxL = 0
                    combIdxL[c] = idxL
                    combStoreL[c] = storeL
                    wetL += outL

                    // right comb
                    val bufR = combR[c]
                    var idxR = combIdxR[c]
                    val outR = bufR[idxR]
                    var storeR = outR * (1f - combDamp) + combStoreR[c] * combDamp
                    if (abs(storeR) < 1e-15f) storeR = 0f
                    var nextR = delR + storeR * combFeedback
                    if (abs(nextR) < 1e-15f) nextR = 0f
                    bufR[idxR] = nextR
                    idxR += 1
                    if (idxR >= bufR.size) idxR = 0
                    combIdxR[c] = idxR
                    combStoreR[c] = storeR
                    wetR += outR
                }
                for (a in 0 until NUM_ALLPASS) {
                    val bufL = allpassL[a]
                    var idxL = allpassIdxL[a]
                    val bufOutL = bufL[idxL]
                    var nextL = wetL + 0.5f * bufOutL
                    if (abs(nextL) < 1e-15f) nextL = 0f
                    bufL[idxL] = nextL
                    idxL += 1
                    if (idxL >= bufL.size) idxL = 0
                    allpassIdxL[a] = idxL
                    wetL = bufOutL - 0.5f * nextL

                    val bufR = allpassR[a]
                    var idxR = allpassIdxR[a]
                    val bufOutR = bufR[idxR]
                    var nextR = wetR + 0.5f * bufOutR
                    if (abs(nextR) < 1e-15f) nextR = 0f
                    bufR[idxR] = nextR
                    idxR += 1
                    if (idxR >= bufR.size) idxR = 0
                    allpassIdxR[a] = idxR
                    wetR = bufOutR - 0.5f * nextR
                }
                lpL += 0.045f * (wetL - lpL)
                lpR += 0.045f * (wetR - lpR)
                wetL -= 0.55f * lpL
                wetR -= 0.55f * lpR

                val dryKeep = 1.0f - 0.28f * wet
                fl = fl * dryKeep + wetL * wet
                fr = fr * dryKeep + wetR * wet
            }

            // --- auto-level (normalize) ---
            val power = 0.5f * (fl * fl + fr * fr)
            val envAlpha = if (power > envSq) normAttack else normRelease
            envSq += envAlpha * (power - envSq)
            val rms = sqrt(maxOf(0f, envSq))
            var desiredNorm = 1.0f
            if (normalizeEnabled && rms > 0.006f) {
                desiredNorm = (0.20f / rms).coerceIn(0.45f, 2.15f)
            }
            normGain += (desiredNorm - normGain) * normSmooth
            fl *= normGain
            fr *= normGain

            val monoVis = softLimit(0.5f * (fl + fr) * visScale)
            spectrumRing[(writePos++).toInt() and SPECTRUM_WINDOW_MASK] = monoVis

            // --- boost + soft limiter ---
            gain += (targetGain - gain) * smoothCoeff
            fl = softLimit(fl * gain)
            fr = softLimit(fr * gain)

            if (isFloat) {
                out.putFloat(fl)
                if (stereo) out.putFloat(fr)
            } else {
                val sL = (fl * 32767f).roundToInt().coerceIn(-32768, 32767).toShort()
                out.putShort(sL)
                if (stereo) {
                    val sR = (fr * 32767f).roundToInt().coerceIn(-32768, 32767).toShort()
                    out.putShort(sR)
                }
            }
        }

        // Pass through any trailing partial frame untouched.
        while (inputBuffer.hasRemaining()) out.put(inputBuffer.get())
        out.flip()

        spectrumWritePos = writePos
        smoothedGain = gain
        smoothedWet = wet
        normEnvSq = envSq
        smoothedNormGain = normGain
        wetLpL = lpL
        wetLpR = lpR
        preDelayIdx = preIdx
    }

    private fun capturePcm(inputBuffer: ByteBuffer, frames: Int, ch: Int, isFloat: Boolean) {
        val savedPos = inputBuffer.position()
        val stereo = ch == 2
        var writePos = spectrumWritePos
        for (f in 0 until frames) {
            val l: Float
            val r: Float
            if (isFloat) {
                l = inputBuffer.float
                r = if (stereo) inputBuffer.float else l
            } else {
                l = inputBuffer.short / 32768f
                r = if (stereo) inputBuffer.short / 32768f else l
            }
            spectrumRing[(writePos++).toInt() and SPECTRUM_WINDOW_MASK] = 0.5f * (l + r)
        }
        spectrumWritePos = writePos
        inputBuffer.position(savedPos)
    }

    private fun ensureSpectrumTables() {
        if (spectrumTablesRate == sampleRate) return
        for (i in 0 until SPECTRUM_WINDOW_SIZE) {
            spectrumHann[i] = (0.5 - 0.5 * cos((2.0 * Math.PI * i.toDouble()) / (SPECTRUM_WINDOW_SIZE - 1).toDouble())).toFloat()
        }
        val freqRatio = SPECTRUM_MAX_FREQ / SPECTRUM_MIN_FREQ
        val sr = sampleRate.toDouble()
        for (b in 0 until SPECTRUM_BINS) {
            val freq = SPECTRUM_MIN_FREQ * freqRatio.pow(b.toDouble() / (SPECTRUM_BINS - 1).toDouble())
            spectrumCoeff[b] = 2.0 * cos(2.0 * Math.PI * freq / sr)
        }
        spectrumTablesRate = sampleRate
    }

    /** Computes 64 log-spaced spectrum bars (0..1) from the captured output PCM. Safe to call from the UI thread. */
    fun computeSpectrum(outBars: FloatArray) {
        ensureSpectrumTables()
        val pos = spectrumWritePos
        if (pos == lastSpectrumWritePos) {
            for (b in 0 until SPECTRUM_BINS) {
                var v = smoothedSpectrum[b] * 0.68f
                if (v < 0.004f) v = 0f
                smoothedSpectrum[b] = v
                if (b < outBars.size) outBars[b] = v
            }
            return
        }
        lastSpectrumWritePos = pos
        val start = pos - SPECTRUM_WINDOW_SIZE
        for (i in 0 until SPECTRUM_WINDOW_SIZE) {
            val raw = spectrumRing[((start + i).toInt()) and SPECTRUM_WINDOW_MASK]
            spectrumSamples[i] = raw * spectrumHann[i]
        }
        for (b in 0 until SPECTRUM_BINS) {
            val coeff = spectrumCoeff[b]
            var s1 = 0.0
            var s2 = 0.0
            for (n in 0 until SPECTRUM_WINDOW_SIZE) {
                val s0 = spectrumSamples[n].toDouble() + coeff * s1 - s2
                s2 = s1
                s1 = s0
            }
            val power = max(0.0, s1 * s1 + s2 * s2 - coeff * s1 * s2)
            val mag = sqrt(power) / (SPECTRUM_WINDOW_SIZE * 0.25)
            val db = 20.0 * log10(mag + 1e-6)
            val norm = ((db + 54.0) / 50.0).coerceIn(0.0, 1.0)
            val target = norm.pow(0.90).toFloat()
            val cur = smoothedSpectrum[b]
            val rate = if (target > cur) 0.68f else 0.36f
            val next = cur + rate * (target - cur)
            smoothedSpectrum[b] = next
            if (b < outBars.size) outBars[b] = next
        }
    }

    private fun smoothNormGainReset() {
        normEnvSq = 0.04f
        smoothedNormGain = 1f
        wetLpL = 0f
        wetLpR = 0f
    }

    private fun softLimit(x: Float): Float {
        val ax = abs(x)
        if (ax <= 0.85f) return x
        val sign = if (x >= 0f) 1f else -1f
        val excess = ax - 0.85f
        return sign * (0.85f + 0.14f * tanh(excess / 0.35f))
    }

    companion object {
        private const val BANDS = 10
        private const val REFERENCE_SAMPLE_RATE = 44100f
        private const val EQ_Q = 1.414

        const val SPECTRUM_BINS = 64
        const val SPECTRUM_WINDOW_SIZE = 1024
        private const val SPECTRUM_WINDOW_MASK = SPECTRUM_WINDOW_SIZE - 1
        private const val SPECTRUM_MIN_FREQ = 20.0
        private const val SPECTRUM_MAX_FREQ = 15500.0
        private val BAND_FREQS = doubleArrayOf(31.25, 62.5, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0)

        private const val NUM_COMBS = 8
        private const val NUM_ALLPASS = 4
        private const val PRE_DELAY_FRAMES = 960
        private const val STEREO_SPREAD = 23
        private val COMB_LENGTHS = intArrayOf(1557, 1617, 1491, 1422, 1277, 1356, 1188, 1116)
        private val ALLPASS_LENGTHS = intArrayOf(556, 441, 341, 225)
    }
}
