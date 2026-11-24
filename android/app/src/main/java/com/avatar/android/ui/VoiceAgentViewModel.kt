package com.avatar.android.ui
import android.content.Context
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import com.ai.audioagent.manager.AudioAgentManager
import com.ai.audioagent.manager.ModelManager
import com.ai.audioagent.nativebridge.AgentState
import com.ai.audioagent.nativebridge.AudioAgentListener
import com.avatar.android.core.audio.AudioPlaybackController
import com.avatar.android.core.audio.AudioPrivacyGuard
import com.avatar.android.core.audio.SpeechRecognitionHelper
import com.avatar.android.core.cloud.CloudClient
import com.avatar.android.core.config.AppSettings
import com.avatar.android.core.dispatcher.RouteTarget
import com.avatar.android.core.memory.MemoryItem
import com.avatar.android.core.memory.MemoryVault
import com.avatar.android.core.memory.PendingMemory
import com.avatar.android.core.state.SessionState
import com.avatar.android.core.state.SessionStateMachine
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch

data class MessageItem(
    val id: String,
    val sender: MessageSender,
    val text: String,
    val routeTarget: RouteTarget? = null,
    val latencyMs: Long? = null,
    val isInterrupted: Boolean = false,
    val timestamp: Long = System.currentTimeMillis()
)

enum class MessageSender {
    USER,
    ASSISTANT,
    SYSTEM
}

class VoiceAgentViewModel(
    val stateMachine: SessionStateMachine,
    val memoryVault: MemoryVault,
    val playbackController: AudioPlaybackController,
    val privacyGuard: AudioPrivacyGuard,
    val cloudClient: CloudClient,
    val deviceId: String,
    val appSettings: AppSettings? = null,
    val speechRecognitionHelper: SpeechRecognitionHelper? = null,
    val audioAgentManager: AudioAgentManager? = null
) : ViewModel() {

    private val _engineMode = MutableStateFlow(appSettings?.engineMode ?: AppSettings.ENGINE_HYBRID_CLOUD)
    val engineMode: StateFlow<String> = _engineMode.asStateFlow()

    private val _nativeSessionState = MutableStateFlow(SessionState.STOPPED)
    private val _sessionState = MutableStateFlow(
        if ((appSettings?.engineMode ?: AppSettings.ENGINE_HYBRID_CLOUD) == AppSettings.ENGINE_NATIVE_C_EDGE)
            _nativeSessionState.value
        else
            stateMachine.state.value
    )
    val sessionState: StateFlow<SessionState> = _sessionState.asStateFlow()

    private val _messages = MutableStateFlow<List<MessageItem>>(emptyList())
    val messages: StateFlow<List<MessageItem>> = _messages.asStateFlow()

    private val _isCloudConsented = MutableStateFlow(stateMachine.isCloudConsented)
    val isCloudConsented: StateFlow<Boolean> = _isCloudConsented.asStateFlow()

    private val _isOnline = MutableStateFlow(stateMachine.isOnline)
    val isOnline: StateFlow<Boolean> = _isOnline.asStateFlow()

    private val _pendingMemory = MutableStateFlow<PendingMemory?>(null)
    val pendingMemory: StateFlow<PendingMemory?> = _pendingMemory.asStateFlow()

    private val _memories = MutableStateFlow<List<MemoryItem>>(emptyList())
    val memories: StateFlow<List<MemoryItem>> = _memories.asStateFlow()


    private val _activePersona = MutableStateFlow(stateMachine.activePersona)
    val activePersona: StateFlow<String> = _activePersona.asStateFlow()

    val isAudioMuted: Boolean
        get() = cloudClient.isAudioMuted

    private val _isPlaying = MutableStateFlow(playbackController.isPlaying.value)
    val isPlaying: StateFlow<Boolean> = _isPlaying.asStateFlow()

    private val _isVoiceListening = MutableStateFlow(speechRecognitionHelper?.isListening?.value ?: false)
    val isVoiceListening: StateFlow<Boolean> = _isVoiceListening.asStateFlow()
    val partialSpeechText: StateFlow<String> =
        speechRecognitionHelper?.partialTranscript ?: MutableStateFlow("").asStateFlow()

    val speechVolume: StateFlow<Float> =
        speechRecognitionHelper?.speechVolume ?: MutableStateFlow(0f).asStateFlow()



    private val _nativeLlmMode = MutableStateFlow(appSettings?.nativeLlmMode ?: AppSettings.NATIVE_LLM_MNN_LOCAL)
    val nativeLlmMode: StateFlow<Int> = _nativeLlmMode.asStateFlow()

    private val _nativePartialTranscript = MutableStateFlow("")
    val nativePartialTranscript: StateFlow<String> = _nativePartialTranscript.asStateFlow()

    private val _nativeTelemetry = MutableStateFlow("")
    val nativeTelemetry: StateFlow<String> = _nativeTelemetry.asStateFlow()

    private val _isWakeWordEnabled = MutableStateFlow(appSettings?.isWakeWordEnabled ?: true)
    val isWakeWordEnabled: StateFlow<Boolean> = _isWakeWordEnabled.asStateFlow()

    private val _wakeWordEvent = MutableStateFlow<String?>(null)
    val wakeWordEvent: StateFlow<String?> = _wakeWordEvent.asStateFlow()

    val asrModelReady = MutableStateFlow(false)
    val llmModelReady = MutableStateFlow(false)
    val tinyVocaReady = MutableStateFlow(false)

    val isDownloadingAsr = MutableStateFlow(false)
    val asrDownloadProgress = MutableStateFlow(0)
    val asrDownloadStatus = MutableStateFlow("")

    val isDownloadingLlm = MutableStateFlow(false)
    val llmDownloadProgress = MutableStateFlow(0)
    val llmDownloadStatus = MutableStateFlow("")

    private val nativeAgentListener = object : AudioAgentListener {
        override fun onStateChanged(newState: AgentState, oldState: AgentState) {
            val mapped = when (newState) {
                AgentState.IDLE -> if (audioAgentManager?.isRunning == true) SessionState.LISTENING else SessionState.STOPPED
                AgentState.LISTENING -> SessionState.LISTENING
                AgentState.THINKING -> SessionState.LOCAL_PROCESSING
                AgentState.SPEAKING -> SessionState.SPEAKING
            }
            _nativeSessionState.value = mapped
            if (_engineMode.value == AppSettings.ENGINE_NATIVE_C_EDGE) {
                _sessionState.value = mapped
                _isPlaying.value = (mapped == SessionState.SPEAKING)
                _isVoiceListening.value = (mapped == SessionState.LISTENING && audioAgentManager?.isRunning == true)
            }
        }
        override fun onAsrPartial(partialText: String) {
            if (_engineMode.value == AppSettings.ENGINE_NATIVE_C_EDGE) {
                _nativePartialTranscript.value = partialText
            }
        }
        override fun onAsrFinal(finalText: String) {
            if (_engineMode.value == AppSettings.ENGINE_NATIVE_C_EDGE && finalText.isNotBlank()) {
                _nativePartialTranscript.value = ""
                val userMsg = MessageItem(
                    id = "native_user_${System.currentTimeMillis()}",
                    sender = MessageSender.USER,
                    text = finalText
                )
                _messages.value = _messages.value + userMsg
            }
        }
        override fun onTtsSentenceStart(sentence: String) {
            if (_engineMode.value == AppSettings.ENGINE_NATIVE_C_EDGE && sentence.isNotBlank()) {
                val assistantMsg = MessageItem(
                    id = "native_asst_${System.currentTimeMillis()}",
                    sender = MessageSender.ASSISTANT,
                    text = sentence
                )
                _messages.value = _messages.value + assistantMsg
            }
        }
        override fun onToolCall(toolJson: String) {
            val sysMsg = MessageItem(
                id = "native_tool_${System.currentTimeMillis()}",
                sender = MessageSender.SYSTEM,
                text = "🛠️ 执行车载系统工具: $toolJson"
            )
            _messages.value = _messages.value + sysMsg
        }
        override fun onBargeIn(spokenTextRetained: String) {
            if (_engineMode.value == AppSettings.ENGINE_NATIVE_C_EDGE) {
                _isPlaying.value = false
            }
            val msg = MessageItem(
                id = "native_barge_${System.currentTimeMillis()}",
                sender = MessageSender.SYSTEM,
                text = "⚡ C++ 原生全双工插话打断生效 (<5ms): $spokenTextRetained",
                isInterrupted = true
            )
            _messages.value = _messages.value + msg
        }
        override fun onWatchdogFallback(reason: String) {
            val msg = MessageItem(
                id = "native_fallback_${System.currentTimeMillis()}",
                sender = MessageSender.SYSTEM,
                text = "⚠️ Watchdog 降级兜底: $reason"
            )
            _messages.value = _messages.value + msg
        }
        override fun onLlmStats(statsJson: String) {
            _nativeTelemetry.value = statsJson
        }
        override fun onWakeWord(keyword: String) {
            _wakeWordEvent.value = keyword
            val msg = MessageItem(
                id = "wake_word_${System.currentTimeMillis()}",
                sender = MessageSender.SYSTEM,
                text = "🎙️ 离线唤醒词触发: \"$keyword\""
            )
            _messages.value = _messages.value + msg
        }
    }
    init {
        refreshMemories()

        viewModelScope.launch {
            stateMachine.state.collect { state ->
                if (_engineMode.value != AppSettings.ENGINE_NATIVE_C_EDGE) {
                    _sessionState.value = state
                }
            }
        }

        viewModelScope.launch {
            playbackController.isPlaying.collect { playing ->
                if (_engineMode.value != AppSettings.ENGINE_NATIVE_C_EDGE) {
                    _isPlaying.value = playing
                }
            }
        }

        speechRecognitionHelper?.let { helper ->
            viewModelScope.launch {
                helper.isListening.collect { listening ->
                    if (_engineMode.value != AppSettings.ENGINE_NATIVE_C_EDGE) {
                        _isVoiceListening.value = listening
                    }
                }
            }
        }

        viewModelScope.launch {
            stateMachine.turnResults.collect { turn ->
                val currentList = _messages.value
                val existingIndex = currentList.indexOfFirst { it.id == turn.turnId }
                if (existingIndex >= 0) {
                    // 打断回滚：更新已有回答为实际听到的截断文本并标记被打断
                    val updated = currentList.toMutableList()
                    val old = updated[existingIndex]
                    updated[existingIndex] = old.copy(
                        text = turn.responseText,
                        isInterrupted = turn.isInterrupted,
                        latencyMs = turn.latencyMs
                    )
                    _messages.value = updated
                } else {
                    val assistantMsg = MessageItem(
                        id = turn.turnId,
                        sender = MessageSender.ASSISTANT,
                        text = turn.responseText,
                        routeTarget = turn.routeTarget,
                        latencyMs = turn.latencyMs,
                        isInterrupted = turn.isInterrupted
                    )
                    _messages.value = currentList + assistantMsg
                }
                _pendingMemory.value = memoryVault.pendingMemory
                _activePersona.value = stateMachine.activePersona
                refreshMemories()
            }
        }

        if (audioAgentManager != null) {
            audioAgentManager.addListener(nativeAgentListener)
            if (_engineMode.value == AppSettings.ENGINE_NATIVE_C_EDGE) {
                audioAgentManager.setLlmEngineMode(_nativeLlmMode.value)
                appSettings?.let {
                    if (it.customLlmUrl.isNotBlank()) {
                        audioAgentManager.setCloudLlmConfig(it.customLlmUrl, it.customLlmKey, it.customLlmModel)
                    }
                }
            }
        }
    }

    fun startSession(hasMicPermission: Boolean) {
        if (_engineMode.value == AppSettings.ENGINE_NATIVE_C_EDGE) {
            val started = audioAgentManager?.initializeAndStart() ?: false
            if (started) {
                _nativeSessionState.value = SessionState.LISTENING
                _sessionState.value = SessionState.LISTENING
                _isVoiceListening.value = true
            }
        } else {
            stateMachine.startSession(hasMicPermission)
            _sessionState.value = stateMachine.state.value
            _isVoiceListening.value = speechRecognitionHelper?.isListening?.value ?: false
        }
    }

    fun stopSession() {
        if (_engineMode.value == AppSettings.ENGINE_NATIVE_C_EDGE) {
            audioAgentManager?.stop()
            _nativeSessionState.value = SessionState.STOPPED
            _sessionState.value = SessionState.STOPPED
            _isPlaying.value = false
            _isVoiceListening.value = false
        } else {
            stopVoiceInput()
            stateMachine.stopSession()
            _sessionState.value = SessionState.STOPPED
            _isPlaying.value = false
            _isVoiceListening.value = false
        }
    }

    fun submitUtterance(text: String) {
        if (text.isBlank()) return

        val userMsg = MessageItem(
            id = "user_${System.currentTimeMillis()}",
            sender = MessageSender.USER,
            text = text
        )
        _messages.value = _messages.value + userMsg

        if (_engineMode.value == AppSettings.ENGINE_NATIVE_C_EDGE) {
            if (audioAgentManager != null) {
                if (!audioAgentManager.isRunning) {
                    audioAgentManager.initializeAndStart()
                }
                audioAgentManager.submitUserQuery(text)
            }
            return
        }

        if (stateMachine.state.value == SessionState.STOPPED) {
            stateMachine.startSession(hasMicPermission = true)
        }
        stateMachine.submitUtterance(text)
    }

    fun startVoiceInput(hasMicPermission: Boolean, onRequestPermission: () -> Unit) {
        if (!hasMicPermission) {
            onRequestPermission()
            return
        }

        if (_engineMode.value == AppSettings.ENGINE_NATIVE_C_EDGE) {
            if (audioAgentManager != null) {
                if (!audioAgentManager.isRunning) {
                    startSession(true)
                } else {
                    audioAgentManager.resumeAudioIO()
                    _nativeSessionState.value = SessionState.LISTENING
                    _sessionState.value = SessionState.LISTENING
                    _isVoiceListening.value = true
                }
            }
            return
        }

        if (stateMachine.state.value == SessionState.STOPPED) {
            stateMachine.startSession(true)
        }

        // If assistant is currently speaking, barge-in first
        if (stateMachine.state.value == SessionState.SPEAKING || isPlaying.value) {
            bargeIn()
        }

        speechRecognitionHelper?.startListening()
    }

    fun stopVoiceInput() {
        if (_engineMode.value == AppSettings.ENGINE_NATIVE_C_EDGE) {
            audioAgentManager?.pauseAudioIO()
            _isVoiceListening.value = false
            return
        }
        speechRecognitionHelper?.stopListening()
    }

    fun petAvatar() {
        if (_engineMode.value == AppSettings.ENGINE_NATIVE_C_EDGE) {
            if (_nativeSessionState.value == SessionState.STOPPED) {
                startSession(hasMicPermission = true)
            }
            submitUtterance("摸摸头")
            return
        }
        if (stateMachine.state.value == SessionState.STOPPED) {
            stateMachine.startSession(hasMicPermission = true)
        }
        submitUtterance("摸摸头")
    }

    fun bargeIn() {
        if (_engineMode.value == AppSettings.ENGINE_NATIVE_C_EDGE && audioAgentManager != null) {
            audioAgentManager.triggerBargeIn()
            _isPlaying.value = false
            _nativeSessionState.value = SessionState.LISTENING
            _sessionState.value = SessionState.LISTENING
            _isVoiceListening.value = true
            val interruptMsg = MessageItem(
                id = "interrupt_${System.currentTimeMillis()}",
                sender = MessageSender.SYSTEM,
                text = "⚡ C++ 原生全双工插话打断生效 (<5ms)",
                isInterrupted = true
            )
            _messages.value = _messages.value + interruptMsg
            return
        }

        val latencyMs = stateMachine.interrupt(reason = "user_barge_in")
        _isPlaying.value = false
        val interruptMsg = MessageItem(
            id = "interrupt_${System.currentTimeMillis()}",
            sender = MessageSender.SYSTEM,
            text = "⚡ 全双工插话打断: 本地播报已闭音 (打断耗时: ${latencyMs}ms，音轨已重置锁定)",
            isInterrupted = true
        )
        _messages.value = _messages.value + interruptMsg
    }

    fun setCloudConsent(consented: Boolean) {
        _isCloudConsented.value = consented
        stateMachine.isCloudConsented = consented
        appSettings?.isCloudConsented = consented
    }

    fun setOnline(online: Boolean) {
        _isOnline.value = online
        stateMachine.isOnline = online
    }

    fun refreshModelStatus(context: Context) {
        asrModelReady.value = ModelManager.isModelReady(context)
        llmModelReady.value = ModelManager.isLlmModelReady(context)
        tinyVocaReady.value = ModelManager.isTinyVocaReady(context)
    }

    fun downloadAsrModel(context: Context) {
        if (isDownloadingAsr.value) return
        isDownloadingAsr.value = true
        asrDownloadProgress.value = 0
        asrDownloadStatus.value = "准备下载 Zipformer ASR..."
        viewModelScope.launch {
            ModelManager.downloadModels(
                context,
                onProgress = { pct, status ->
                    asrDownloadProgress.value = pct
                    asrDownloadStatus.value = status
                },
                onComplete = { success, msg ->
                    isDownloadingAsr.value = false
                    asrDownloadStatus.value = msg
                    refreshModelStatus(context)
                    if (success && audioAgentManager != null) {
                        audioAgentManager.setModelPath(ModelManager.getModelDir(context).absolutePath)
                    }
                }
            )
        }
    }

    fun deleteAsrModel(context: Context) {
        ModelManager.deleteModel(context)
        refreshModelStatus(context)
    }

    fun downloadLlmModel(context: Context) {
        if (isDownloadingLlm.value) return
        isDownloadingLlm.value = true
        llmDownloadProgress.value = 0
        llmDownloadStatus.value = "准备下载 MNN-LLM 大模型权重 (~554MB)..."
        viewModelScope.launch {
            ModelManager.downloadLlmModels(
                context,
                onProgress = { pct, status ->
                    llmDownloadProgress.value = pct
                    llmDownloadStatus.value = status
                },
                onComplete = { success, msg ->
                    isDownloadingLlm.value = false
                    llmDownloadStatus.value = msg
                    refreshModelStatus(context)
                    if (success && audioAgentManager != null) {
                        audioAgentManager.setLlmModelPath(ModelManager.getLlmModelDir(context).absolutePath)
                    }
                }
            )
        }
    }

    fun deleteLlmModel(context: Context) {
        ModelManager.deleteLlmModel(context)
        refreshModelStatus(context)
    }

    fun updateSettings(
        serverUrl: String,
        isCloudConsented: Boolean,
        autoTts: Boolean,
        speechRate: Float,
        activePersona: String,
        customLlmUrl: String,
        customLlmKey: String,
        customLlmModel: String,
        engineMode: String = _engineMode.value,
        nativeLlmMode: Int = _nativeLlmMode.value,
        isWakeWordEnabled: Boolean = _isWakeWordEnabled.value
    ) {
        appSettings?.let {
            it.serverUrl = serverUrl
            it.isCloudConsented = isCloudConsented
            it.isAutoTtsEnabled = autoTts
            it.speechRate = speechRate
            it.activePersona = activePersona
            it.customLlmUrl = customLlmUrl
            it.customLlmKey = customLlmKey
            it.customLlmModel = customLlmModel
            it.engineMode = engineMode
            it.nativeLlmMode = nativeLlmMode
            it.isWakeWordEnabled = isWakeWordEnabled
        }
        cloudClient.serverUrl = serverUrl
        setCloudConsent(isCloudConsented)

        stateMachine.activePersona = activePersona
        stateMachine.customLlmUrl = customLlmUrl
        stateMachine.customLlmKey = customLlmKey
        stateMachine.customLlmModel = customLlmModel
        _activePersona.value = activePersona

        val oldEngine = _engineMode.value
        _engineMode.value = engineMode
        _nativeLlmMode.value = nativeLlmMode

        _isWakeWordEnabled.value = isWakeWordEnabled
        playbackController.synthesizer?.setSpeechRate(speechRate)

        if (audioAgentManager != null) {
            audioAgentManager.setLlmEngineMode(nativeLlmMode)
            if (customLlmUrl.isNotBlank()) {
                audioAgentManager.setCloudLlmConfig(customLlmUrl, customLlmKey, customLlmModel)
            }

            audioAgentManager.setWakeWordEnabled(isWakeWordEnabled)
            if (engineMode == AppSettings.ENGINE_NATIVE_C_EDGE) {
                speechRecognitionHelper?.stopListening()
                stateMachine.stopSession()
                if (!audioAgentManager.isRunning) {
                    audioAgentManager.initializeAndStart()
                }
                _nativeSessionState.value = SessionState.LISTENING
                _sessionState.value = SessionState.LISTENING
                _isVoiceListening.value = true
                _isPlaying.value = false
            } else if (oldEngine == AppSettings.ENGINE_NATIVE_C_EDGE) {
                audioAgentManager.stop()
                stateMachine.startSession(true)
                _sessionState.value = stateMachine.state.value
                _isPlaying.value = playbackController.isPlaying.value
                _isVoiceListening.value = speechRecognitionHelper?.isListening?.value ?: false
            }
        } else {
            if (engineMode == AppSettings.ENGINE_NATIVE_C_EDGE) {
                _sessionState.value = _nativeSessionState.value
                _isPlaying.value = false
                _isVoiceListening.value = false
            } else {
                _sessionState.value = stateMachine.state.value
                _isPlaying.value = playbackController.isPlaying.value
                _isVoiceListening.value = speechRecognitionHelper?.isListening?.value ?: false
            }
        }
    }

    fun setWakeWordEnabled(enabled: Boolean) {
        _isWakeWordEnabled.value = enabled
        appSettings?.isWakeWordEnabled = enabled
        audioAgentManager?.setWakeWordEnabled(enabled)
    }

    fun clearWakeWordEvent() {
        _wakeWordEvent.value = null
    }

    override fun onCleared() {
        super.onCleared()
        audioAgentManager?.removeListener(nativeAgentListener)
    }

    fun confirmStagedMemory() {
        val saved = memoryVault.confirmPendingMemory()
        _pendingMemory.value = null
        if (saved != null) {
            val sysMsg = MessageItem(
                id = "mem_saved_${System.currentTimeMillis()}",
                sender = MessageSender.SYSTEM,
                text = "✅ 用户已确认: 记忆成功持久化到本设备私有存储 [${saved.content}]"
            )
            _messages.value = _messages.value + sysMsg
            refreshMemories()
        }
    }

    fun rejectStagedMemory() {
        memoryVault.rejectPendingMemory()
        _pendingMemory.value = null
        val sysMsg = MessageItem(
            id = "mem_reject_${System.currentTimeMillis()}",
            sender = MessageSender.SYSTEM,
            text = "❌ 用户已放弃该记忆保存"
        )
        _messages.value = _messages.value + sysMsg
    }

    fun deleteMemory(id: String) {
        memoryVault.delete(id)
        refreshMemories()
    }

    fun clearAllMemories() {
        memoryVault.clearAll()
        refreshMemories()
    }

    fun refreshMemories() {
        _memories.value = memoryVault.getAll()
    }

    fun clearMessages() {
        _messages.value = emptyList()
    }
}
