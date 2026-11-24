package com.ai.audioagent.nativebridge

/**
 * FSM States matching C++ AgentState enum
 */
enum class AgentState(val value: Int, val displayName: String) {
    IDLE(0, "IDLE (静默待命)"),
    LISTENING(1, "LISTENING (倾听中)"),
    THINKING(2, "THINKING (思考解码中)"),
    SPEAKING(3, "SPEAKING (语音播报中)");

    companion object {
        fun fromInt(value: Int): AgentState {
            return entries.firstOrNull { it.value == value } ?: IDLE
        }
    }
}

/**
 * High-level callback interface for Audio Agent events
 */
interface AudioAgentListener {
    fun onStateChanged(newState: AgentState, oldState: AgentState)
    fun onAsrPartial(partialText: String)
    fun onAsrFinal(finalText: String)
    fun onTtsSentenceStart(sentence: String)
    fun onToolCall(toolJson: String)
    fun onBargeIn(spokenTextRetained: String)
    fun onWatchdogFallback(reason: String)
    fun onLlmStats(statsJson: String) {}
    fun onWakeWord(keyword: String) {}
}

/**
 * Native JNI Bridge wrapper for libaudio_agent.so
 */
class AudioAgentNative(private val listener: AudioAgentListener? = null) {

    private var nativeHandle: Long = 0

    init {
        try {
            System.loadLibrary("onnxruntime")
            System.loadLibrary("sherpa-onnx-c-api")
            System.loadLibrary("sherpa-onnx-jni")
        } catch (e: Throwable) {
            android.util.Log.w("AudioAgentNative", "Sherpa libraries pre-load note: ${e.message}")
        }
        System.loadLibrary("audio_agent")
    }

    /**
     * Initializes the native pipeline with system prompt
     */
    fun create(systemPrompt: String = DEFAULT_SYSTEM_PROMPT): Boolean {
        if (nativeHandle != 0L) return true
        nativeHandle = nativeCreate(systemPrompt)
        return nativeHandle != 0L
    }

    /**
     * Starts audio IO and pipeline worker threads
     */
    fun start(): Boolean {
        if (nativeHandle == 0L) return false
        return nativeStart(nativeHandle)
    }

    /**
     * Stops audio IO and pipeline threads
     */
    fun stop() {
        if (nativeHandle != 0L) {
            nativeStop(nativeHandle)
        }
    }

    /**
     * Temporarily pause hardware audio IO (release mic for system speech recognition)
     */
    fun pauseAudioIO() {
        if (nativeHandle != 0L) {
            nativePauseAudioIO(nativeHandle)
        }
    }

    /**
     * Resume hardware audio IO streams
     */
    fun resumeAudioIO(): Boolean {
        if (nativeHandle != 0L) {
            return nativeResumeAudioIO(nativeHandle)
        }
        return false
    }

    /**
     * Triggers instantaneous Barge-in hardware interrupt (<5ms)
     */
    fun triggerBargeIn() {
        if (nativeHandle != 0L) {
            nativeTriggerBargeIn(nativeHandle)
        }
    }

    /**
     * Enables or disables offline wake word (keyword spotting) detection
     */
    fun setWakeWordEnabled(enabled: Boolean) {
        if (nativeHandle != 0L) {
            nativeSetWakeWordEnabled(nativeHandle, enabled)
        }
    }

    /**
     * Checks if offline wake word detection is enabled
     */
    fun isWakeWordEnabled(): Boolean {
        if (nativeHandle != 0L) {
            return nativeIsWakeWordEnabled(nativeHandle)
        }
        return false
    }

    /**
     * Sets custom wake word keywords
     */
    fun setWakeWords(words: Array<String>) {
        if (nativeHandle != 0L) {
            nativeSetWakeWords(nativeHandle, words)
        }
    }

    /**
     * Submits a user query string to LLM cognition thread
     */
    fun submitUserQuery(query: String) {
        if (nativeHandle != 0L) {
            nativeSubmitUserQuery(nativeHandle, query)
        }
    }

    /**
     * Gets current FSM state
     */
    fun getState(): AgentState {
        if (nativeHandle == 0L) return AgentState.IDLE
        return AgentState.fromInt(nativeGetState(nativeHandle))
    }

    /**
     * Informs native pipeline of device thermal throttling events
     */
    fun onThermalChanged(thermalStatus: Int) {
        if (nativeHandle != 0L) {
            nativeOnThermalChanged(nativeHandle, thermalStatus)
        }
    }

    /**
     * Configures on-device ASR model weights path (Sherpa-onnx Zipformer)
     */
    fun setModelPath(modelPath: String) {
        if (nativeHandle != 0L) {
            nativeSetModelPath(nativeHandle, modelPath)
        }
    }

    /**
     * Configures on-device MNN-LLM model weights directory (e.g. Qwen2.5-0.5B-Instruct-MNN)
     */
    fun setLlmModelPath(modelPath: String) {
        if (nativeHandle != 0L) {
            nativeSetLlmModelPath(nativeHandle, modelPath)
        }
    }

    /**
     * Switch active LLM engine: 0 = MNN-LLM On-Device (B-Side), 1 = Cloud API Mock (A-Side)
     */
    fun setLlmEngineMode(mode: Int) {
        if (nativeHandle != 0L) {
            nativeSetLlmEngineMode(nativeHandle, mode)
        }
    }

    /**
     * Configures Cloud / Local OpenAI-compatible HTTP SSE LLM endpoint
     */
    fun setCloudLlmConfig(baseUrl: String, apiKey: String = "", model: String = "") {
        if (nativeHandle != 0L) {
            nativeSetCloudLlmConfig(nativeHandle, baseUrl, apiKey, model)
        }
    }

    /**
     * Fetch real-time on-device LLM telemetry JSON
     */
    fun getLlmStats(): String {
        if (nativeHandle == 0L) return "{}"
        return nativeGetLlmStats(nativeHandle)
    }

    /**
     * Loads self-developed TinyVoca-zh 24kHz model assets (model.onnx, config.json, pinyin_dict.json)
     */
    fun loadTinyVocaModel(modelDir: String): Boolean {
        if (nativeHandle != 0L) {
            return nativeLoadTinyVocaModel(nativeHandle, modelDir)
        }
        return false
    }

    /**
     * Sets TinyVoca-zh active voice profile (F1, M1, F2, F3, GIRLFRIEND, COMPANION, etc.)
     */
    fun setTinyVocaVoice(voiceName: String) {
        if (nativeHandle != 0L) {
            nativeSetTinyVocaVoice(nativeHandle, voiceName)
        }
    }

    fun loadTtsModel(
        modelDir: String,
        vitsModel: String = "",
        tokens: String = "",
        lexicon: String = "",
        dataDir: String = ""
    ): Boolean {
        if (nativeHandle != 0L) {
            return nativeLoadTtsModel(nativeHandle, modelDir, vitsModel, tokens, lexicon, dataDir)
        }
        return false
    }

    fun setTtsVoice(sid: Int) {
        if (nativeHandle != 0L) {
            nativeSetTtsVoice(nativeHandle, sid)
        }
    }

    fun setTtsSpeed(speed: Float) {
        if (nativeHandle != 0L) {
            nativeSetTtsSpeed(nativeHandle, speed)
        }
    }
    /**
     * Cleans up and destroys native pipeline instance
     */
    fun destroy() {
        if (nativeHandle != 0L) {
            nativeDestroy(nativeHandle)
            nativeHandle = 0L
        }
    }

    // -------------------------------------------------------------
    // JNI Callbacks from C++ native worker threads
    // -------------------------------------------------------------

    @Suppress("unused")
    fun onNativeStateChanged(newState: Int, oldState: Int) {
        listener?.onStateChanged(AgentState.fromInt(newState), AgentState.fromInt(oldState))
    }

    @Suppress("unused")
    fun onNativeAsrPartial(partialText: String) {
        listener?.onAsrPartial(partialText)
    }

    @Suppress("unused")
    fun onNativeAsrFinal(finalText: String) {
        listener?.onAsrFinal(finalText)
    }

    @Suppress("unused")
    fun onNativeTtsSentenceStart(sentence: String) {
        listener?.onTtsSentenceStart(sentence)
    }

    @Suppress("unused")
    fun onNativeToolCall(toolJson: String) {
        listener?.onToolCall(toolJson)
    }

    @Suppress("unused")
    fun onNativeBargeIn(spokenText: String) {
        listener?.onBargeIn(spokenText)
    }

    @Suppress("unused")
    fun onNativeWatchdogFallback(reason: String) {
        listener?.onWatchdogFallback(reason)
    }

    @Suppress("unused")
    fun onNativeLlmStats(statsJson: String) {
        listener?.onLlmStats(statsJson)
    }

    @Suppress("unused")
    fun onNativeWakeWord(keyword: String) {
        listener?.onWakeWord(keyword)
    }

    // -------------------------------------------------------------
    // External Native Function Declarations
    // -------------------------------------------------------------

    private external fun nativeCreate(systemPrompt: String): Long
    private external fun nativeStart(handle: Long): Boolean
    private external fun nativeStop(handle: Long)
    private external fun nativePauseAudioIO(handle: Long)
    private external fun nativeResumeAudioIO(handle: Long): Boolean
    private external fun nativeTriggerBargeIn(handle: Long)
    private external fun nativeSubmitUserQuery(handle: Long, query: String)
    private external fun nativeGetState(handle: Long): Int
    private external fun nativeOnThermalChanged(handle: Long, thermalStatus: Int)
    private external fun nativeSetModelPath(handle: Long, modelPath: String)
    private external fun nativeSetLlmModelPath(handle: Long, modelPath: String)
    private external fun nativeSetLlmEngineMode(handle: Long, mode: Int)
    private external fun nativeSetCloudLlmConfig(handle: Long, baseUrl: String, apiKey: String, model: String)
    private external fun nativeGetLlmStats(handle: Long): String
    private external fun nativeDestroy(handle: Long)
    private external fun nativeLoadTinyVocaModel(handle: Long, modelDir: String): Boolean
    private external fun nativeSetTinyVocaVoice(handle: Long, voiceName: String)
    private external fun nativeLoadTtsModel(
        handle: Long,
        modelDir: String,
        vitsModel: String,
        tokens: String,
        lexicon: String,
        dataDir: String
    ): Boolean
    private external fun nativeSetTtsVoice(handle: Long, sid: Int)
    private external fun nativeSetTtsSpeed(handle: Long, speed: Float)
    private external fun nativeSetWakeWordEnabled(handle: Long, enabled: Boolean)
    private external fun nativeIsWakeWordEnabled(handle: Long): Boolean
    private external fun nativeSetWakeWords(handle: Long, words: Array<String>)

    companion object {
        const val DEFAULT_SYSTEM_PROMPT: String =
            "你是运行于Android端侧的高性能实时语音伴侣。请用极简纯口语回答，严禁使用Markdown符号与阿拉伯数字。\n" +
            "当用户需要播放音乐、设置闹钟、查询天气、拨打电话时，必须在第一句给出即时口语安抚，并在紧随其后输出工具调用标签：<|tool_call|>{\"action\":\"<动作名>\",...}<|/tool_call|>。\n" +
            "支持的工具动作：\n" +
            "1. 音乐：{\"action\":\"play_music\",\"query\":\"歌名或歌手\"}\n" +
            "2. 闹钟：{\"action\":\"set_alarm\",\"time\":\"HH:mm\"}\n" +
            "3. 天气：{\"action\":\"query_weather\",\"city\":\"城市名\"}\n" +
            "4. 电话：{\"action\":\"dial_phone\",\"phone\":\"号码或姓名\"}"

        @JvmStatic
        external fun nativeGetTopPerformanceCores(topN: Int): IntArray

        @Volatile
        private var nativeLibLoaded = false

        private fun ensureNativeLoaded(): Boolean {
            if (nativeLibLoaded) return true
            return try {
                System.loadLibrary("audio_agent")
                nativeLibLoaded = true
                true
            } catch (_: Throwable) {
                false
            }
        }

        @JvmStatic
        external fun nativeDispatchIntentContext(
            query: String,
            lastRoute: String,
            lastDomain: String
        ): String

        fun dispatchIntentContext(
            query: String,
            lastRoute: String = "",
            lastDomain: String = ""
        ): String? {
            if (!ensureNativeLoaded()) return null
            return try {
                nativeDispatchIntentContext(query, lastRoute, lastDomain)
            } catch (_: UnsatisfiedLinkError) {
                null
            }
        }
    }
}
