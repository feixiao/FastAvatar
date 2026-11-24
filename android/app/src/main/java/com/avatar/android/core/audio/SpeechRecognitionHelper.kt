package com.avatar.android.core.audio

import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.speech.RecognitionListener
import android.speech.RecognizerIntent
import android.speech.SpeechRecognizer
import android.util.Log
import com.ai.audioagent.manager.AudioAgentManager
import com.ai.audioagent.manager.ModelManager
import com.ai.audioagent.nativebridge.AgentState
import com.ai.audioagent.nativebridge.AudioAgentListener
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import java.util.Locale
class SpeechRecognitionHelper(
    private val context: Context?,
    private val onFinalResult: (String) -> Unit,
    private val audioAgentManager: AudioAgentManager? = null,
    private val onFallbackNotice: ((String) -> Unit)? = null,
    private val syncDispatch: Boolean = false
) {

    private val mainHandler by lazy {
        try {
            Handler(Looper.getMainLooper())
        } catch (_: Throwable) {
            null
        }
    }

    private fun postOnMain(action: () -> Unit) {
        val looper = try { Looper.getMainLooper() } catch (_: Throwable) { null }
        val myLooper = try { Looper.myLooper() } catch (_: Throwable) { null }
        if (syncDispatch || context == null || (looper != null && looper == myLooper) || mainHandler == null) {
            action()
        } else {
            mainHandler?.post(action)
        }
    }
    private var recognizer: SpeechRecognizer? = null
    private var useNativeFallback = false
    private val _isListening = MutableStateFlow(false)
    val isListening: StateFlow<Boolean> = _isListening.asStateFlow()

    private val _partialTranscript = MutableStateFlow("")
    val partialTranscript: StateFlow<String> = _partialTranscript.asStateFlow()

    private val _speechVolume = MutableStateFlow(0f)
    val speechVolume: StateFlow<Float> = _speechVolume.asStateFlow()


    val isSystemAvailable: Boolean
        get() = context?.let {
            try {
                SpeechRecognizer.isRecognitionAvailable(it)
            } catch (_: Throwable) {
                false
            }
        } ?: false

    val isNativeAvailable: Boolean
        get() = context?.let {
            try {
                ModelManager.isModelReady(it) && audioAgentManager != null
            } catch (_: Throwable) {
                false
            }
        } ?: false

    val isAvailable: Boolean
        get() = isSystemAvailable || isNativeAvailable

    private val nativeListener = object : AudioAgentListener {
        override fun onStateChanged(newState: AgentState, oldState: AgentState) {}
        override fun onAsrPartial(partialText: String) {
            if (useNativeFallback && _isListening.value) {
                _partialTranscript.value = partialText
            }
        }
        override fun onAsrFinal(finalText: String) {
            if (useNativeFallback && _isListening.value && finalText.isNotBlank()) {
                _partialTranscript.value = finalText
                _isListening.value = false
                onFinalResult(finalText)
                audioAgentManager?.pauseAudioIO()
            }
        }
        override fun onTtsSentenceStart(sentence: String) {}
        override fun onToolCall(toolJson: String) {}
        override fun onBargeIn(spokenTextRetained: String) {}
        override fun onWatchdogFallback(reason: String) {}
        override fun onLlmStats(statsJson: String) {}
    }

    init {
        audioAgentManager?.addListener(nativeListener)
        if (!isSystemAvailable) {
            useNativeFallback = true
        }
    }

    fun startListening() {
        postOnMain {
            try {
                if (useNativeFallback || !isSystemAvailable) {
                    startNativeFallbackListening()
                    return@postOnMain
                }

                if (recognizer == null && context != null) {
                    recognizer = SpeechRecognizer.createSpeechRecognizer(context)
                    setupListener()
                }

                val intent = Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH).apply {
                    putExtra(RecognizerIntent.EXTRA_LANGUAGE_MODEL, RecognizerIntent.LANGUAGE_MODEL_FREE_FORM)
                    putExtra(RecognizerIntent.EXTRA_LANGUAGE, Locale.CHINESE.toString())
                    putExtra(RecognizerIntent.EXTRA_LANGUAGE_PREFERENCE, "zh-CN")
                    putExtra(RecognizerIntent.EXTRA_PARTIAL_RESULTS, true)
                    putExtra(RecognizerIntent.EXTRA_MAX_RESULTS, 1)
                }

                recognizer?.startListening(intent)
                _isListening.value = true
                _partialTranscript.value = ""
            } catch (e: Exception) {
                Log.w(TAG, "SpeechRecognizer start failed, switching to native fallback: ${e.message}")
                useNativeFallback = true
                startNativeFallbackListening()
            }
        }
    }

    private fun startNativeFallbackListening() {
        if (audioAgentManager != null && context != null && ModelManager.isModelReady(context)) {
            if (!audioAgentManager.isRunning) {
                audioAgentManager.initializeAndStart()
            } else {
                audioAgentManager.resumeAudioIO()
            }
            _isListening.value = true
            _partialTranscript.value = ""
            onFallbackNotice?.invoke("已切换至端侧离线 Sherpa ASR 语音识别")
        } else {
            _isListening.value = false
            onFallbackNotice?.invoke("当前机型缺少系统语音服务，请前往伴侣设置下载端侧 ASR 离线模型 (~31MB)")
        }
    }

    fun stopListening() {
        postOnMain {
            if (useNativeFallback) {
                audioAgentManager?.pauseAudioIO()
                _isListening.value = false
                return@postOnMain
            }
            try {
                recognizer?.stopListening()
            } catch (_: Exception) {}
            _isListening.value = false
        }
    }

    fun cancel() {
        postOnMain {
            if (useNativeFallback) {
                audioAgentManager?.pauseAudioIO()
                _isListening.value = false
                _partialTranscript.value = ""
                _speechVolume.value = 0f
                return@postOnMain
            }
            try {
                recognizer?.cancel()
            } catch (_: Exception) {}
            _isListening.value = false
            _partialTranscript.value = ""
            _speechVolume.value = 0f
        }
    }

    fun destroy() {
        postOnMain {
            audioAgentManager?.removeListener(nativeListener)
            try {
                recognizer?.destroy()
            } catch (_: Exception) {}
            recognizer = null
            _isListening.value = false
        }
    }

    private fun setupListener() {
        recognizer?.setRecognitionListener(object : RecognitionListener {
            override fun onReadyForSpeech(params: Bundle?) {
                _isListening.value = true
            }

            override fun onBeginningOfSpeech() {
                _isListening.value = true
            }

            override fun onRmsChanged(rmsdB: Float) {
                // rmsdB ranges usually from -2 to 10 dB
                val normalized = ((rmsdB + 2f) / 12f).coerceIn(0f, 1f)
                _speechVolume.value = normalized
            }

            override fun onBufferReceived(buffer: ByteArray?) {}

            override fun onEndOfSpeech() {
                _isListening.value = false
                _speechVolume.value = 0f
            }

            override fun onError(error: Int) {
                _speechVolume.value = 0f
                if (!useNativeFallback && audioAgentManager != null &&
                    (error == SpeechRecognizer.ERROR_CLIENT ||
                     error == SpeechRecognizer.ERROR_RECOGNIZER_BUSY ||
                     error == SpeechRecognizer.ERROR_SERVER)
                ) {
                    Log.w(TAG, "SpeechRecognizer error $error, switching to native fallback")
                    useNativeFallback = true
                    startNativeFallbackListening()
                    return
                }
                _isListening.value = false
            }

            override fun onResults(results: Bundle?) {
                _isListening.value = false
                _speechVolume.value = 0f
                val matches = results?.getStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION)
                val text = matches?.firstOrNull()?.trim()
                if (!text.isNullOrEmpty()) {
                    _partialTranscript.value = text
                    onFinalResult(text)
                }
            }

            override fun onPartialResults(partialResults: Bundle?) {
                val matches = partialResults?.getStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION)
                val text = matches?.firstOrNull()?.trim()
                if (!text.isNullOrEmpty()) {
                    _partialTranscript.value = text
                }
            }

            override fun onEvent(eventType: Int, params: Bundle?) {}
        })
    }

    companion object {
        private const val TAG = "SpeechRecognitionHelper"
    }
}
