package com.avatar.android.core.audio

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.util.Log
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancelChildren
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.launch
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Native 24kHz Speech Synthesizer based on self-developed TinyVoca-zh.
 * Plays 24kHz float PCM audio directly via AudioTrack and supports instant (<10ms) barge-in interruption.
 */
class TinyVocaSpeechSynthesizer(
    private val context: Context? = null,
    private val fallback: SpeechSynthesizer? = null
) : SpeechSynthesizer {

    companion object {
        private const val TAG = "TinyVocaSynthesizer"
        private const val SAMPLE_RATE = 24000
    }

    private val isInitialized = AtomicBoolean(false)
    private var isModelLoaded = false
    private var activeVoice: String = "F1"
    private var speechRate: Float = 1.0f
    private var pitch: Float = 1.0f

    private val synthScope = CoroutineScope(Dispatchers.Default + SupervisorJob())
    private var activePlaybackJob: Job? = null

    private var audioTrack: AudioTrack? = null
    private val isPlaying = AtomicBoolean(false)

    init {
        tryInit()
    }

    private fun tryInit() {
        if (isInitialized.compareAndSet(false, true)) {
            val assetPath = context?.let { TinyVocaAssetHelper.ensureAssetsExtracted(it) }
            if (assetPath != null && TinyVocaNative.ensureLoaded()) {
                isModelLoaded = TinyVocaNative.init(assetPath)
                if (isModelLoaded) {
                    initAudioTrack()
                    Log.i(TAG, "TinyVoca-zh 24kHz synthesizer successfully initialized.")
                } else {
                    Log.w(TAG, "TinyVocaNative.init failed, falling back.")
                }
            } else {
                Log.w(TAG, "TinyVoca assets not available or native lib failed to load.")
            }
        }
    }

    private fun initAudioTrack() {
        try {
            val minBufferSize = AudioTrack.getMinBufferSize(
                SAMPLE_RATE,
                AudioFormat.CHANNEL_OUT_MONO,
                AudioFormat.ENCODING_PCM_FLOAT
            )
            val bufferSize = (minBufferSize * 2).coerceAtLeast(SAMPLE_RATE / 2) // At least 500ms buffer

            audioTrack = AudioTrack.Builder()
                .setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_ASSISTANT)
                        .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                        .build()
                )
                .setAudioFormat(
                    AudioFormat.Builder()
                        .setEncoding(AudioFormat.ENCODING_PCM_FLOAT)
                        .setSampleRate(SAMPLE_RATE)
                        .setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                        .build()
                )
                .setBufferSizeInBytes(bufferSize)
                .setTransferMode(AudioTrack.MODE_STREAM)
                .build()
        } catch (e: Throwable) {
            Log.e(TAG, "Failed to create AudioTrack for TinyVoca: ${e.message}")
        }
    }

    override val isAvailable: Boolean
        get() = isModelLoaded || (fallback?.isAvailable == true)

    fun setVoice(voiceName: String) {
        activeVoice = voiceName
    }

    fun updatePersonaVoice(persona: String) {
        val voice = when (persona.lowercase()) {
            "pet", "whale" -> "F3"
            "jarvis", "m1", "male" -> "M1"
            "roaster" -> "ROASTER"
            "girlfriend", "sweet" -> "F1"
            else -> "F2" // companion
        }
        setVoice(voice)
    }

    override fun setSpeechRate(rate: Float) {
        speechRate = rate.coerceIn(0.5f, 2.5f)
        fallback?.setSpeechRate(rate)
    }

    override fun setPitch(pitch: Float) {
        this.pitch = pitch.coerceIn(0.5f, 2.0f)
        fallback?.setPitch(pitch)
    }

    override fun speak(
        turnId: String,
        text: String,
        onStart: (() -> Unit)?,
        onDone: (() -> Unit)?,
        onError: ((String) -> Unit)?
    ) {
        speakChunk(turnId, "chunk_0", text, isQueueAdd = false, onStart, onDone, onError)
    }

    override fun speakChunk(
        turnId: String,
        utteranceId: String,
        text: String,
        isQueueAdd: Boolean,
        onStart: (() -> Unit)?,
        onDone: (() -> Unit)?,
        onError: ((String) -> Unit)?
    ) {
        if (!isModelLoaded) {
            fallback?.speakChunk(turnId, utteranceId, text, isQueueAdd, onStart, onDone, onError)
            return
        }

        if (!isQueueAdd) {
            stop()
        }

        activePlaybackJob = synthScope.launch {
            try {
                val pcm = TinyVocaNative.synthesize(text, activeVoice, speechRate)
                if (pcm == null || pcm.isEmpty()) {
                    onDone?.invoke()
                    return@launch
                }

                val track = audioTrack ?: run {
                    onError?.invoke("AudioTrack not initialized")
                    return@launch
                }

                if (track.state != AudioTrack.STATE_INITIALIZED) {
                    initAudioTrack()
                }

                if (track.playState != AudioTrack.PLAYSTATE_PLAYING) {
                    track.play()
                }

                isPlaying.set(true)
                onStart?.invoke()

                // Stream PCM float samples into AudioTrack in 480-sample chunks (20ms)
                val chunkSize = 480
                var offset = 0
                while (offset < pcm.size && isPlaying.get()) {
                    val count = (pcm.size - offset).coerceAtMost(chunkSize)
                    track.write(pcm, offset, count, AudioTrack.WRITE_BLOCKING)
                    offset += count
                }

                if (isPlaying.get()) {
                    onDone?.invoke()
                }
            } catch (e: Exception) {
                Log.e(TAG, "Error synthesizing chunk with TinyVoca: ${e.message}")
                onError?.invoke(e.message ?: "Unknown synthesis error")
            }
        }
    }

    override fun stop() {
        isPlaying.set(false)
        activePlaybackJob?.cancel()
        activePlaybackJob = null
        synthScope.coroutineContext.cancelChildren()

        audioTrack?.let { track ->
            try {
                if (track.playState == AudioTrack.PLAYSTATE_PLAYING) {
                    track.pause()
                    track.flush()
                }
            } catch (e: Throwable) {
                Log.w(TAG, "AudioTrack stop/flush error: ${e.message}")
            }
        }

        fallback?.stop()
    }

    override fun release() {
        stop()
        audioTrack?.let { track ->
            try {
                track.release()
            } catch (_: Throwable) {}
        }
        audioTrack = null
        fallback?.release()
    }
}
