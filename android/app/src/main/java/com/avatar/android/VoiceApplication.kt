package com.avatar.android

import android.app.Application
import com.avatar.android.core.audio.AudioFocusHelper
import com.avatar.android.core.audio.AudioFocusListener
import com.avatar.android.core.audio.AudioPlaybackController
import com.avatar.android.core.audio.AudioPrivacyGuard
import com.avatar.android.core.audio.AudioPrivacyListener
import com.avatar.android.core.audio.AndroidSpeechSynthesizer
import com.avatar.android.core.audio.TinyVocaSpeechSynthesizer
import com.avatar.android.core.audio.SpeechSynthesizer
import com.avatar.android.core.cloud.CloudClient
import com.avatar.android.core.config.AppSettings
import com.avatar.android.core.diagnostics.DiagnosticLogger
import com.avatar.android.core.dispatcher.FastDispatcher
import com.avatar.android.core.memory.MemoryVault
import com.avatar.android.core.state.SessionStateMachine
import java.io.File
import com.ai.audioagent.nativebridge.AgentState
import com.ai.audioagent.nativebridge.AudioAgentListener
import com.avatar.android.core.state.SessionState
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import java.util.UUID

class VoiceApplication : Application() {

    lateinit var appSettings: AppSettings
        private set
    lateinit var dispatcher: FastDispatcher
        private set
    lateinit var memoryVault: MemoryVault
        private set
    lateinit var cloudClient: CloudClient
        private set
    lateinit var speechSynthesizer: SpeechSynthesizer
        private set
    lateinit var playbackController: AudioPlaybackController
        private set
    lateinit var privacyGuard: AudioPrivacyGuard
        private set
    lateinit var audioFocusHelper: AudioFocusHelper
        private set
    lateinit var diagnosticLogger: DiagnosticLogger
        private set
    lateinit var stateMachine: SessionStateMachine
        private set

    private val appScope = CoroutineScope(Dispatchers.Main + SupervisorJob())
    private val _activeSessionState = MutableStateFlow(SessionState.STOPPED)
    val activeSessionState: StateFlow<SessionState> = _activeSessionState.asStateFlow()

    val deviceId: String by lazy {
        val prefs = getSharedPreferences("avatar_prefs", MODE_PRIVATE)
        var id = prefs.getString("device_id", null)
        if (id == null) {
            id = "pixel10_${UUID.randomUUID().toString().take(8)}"
            prefs.edit().putString("device_id", id).apply()
        }
        id
    }

    override fun onCreate() {
        super.onCreate()

        appSettings = AppSettings(this)

        dispatcher = FastDispatcher()

        val memoryFile = File(filesDir, "local_memory.json")
        memoryVault = MemoryVault(memoryFile, deviceId)

        val diagFile = File(filesDir, "diagnostics.log")
        diagnosticLogger = DiagnosticLogger(diagFile)

        val fallbackSynthesizer = AndroidSpeechSynthesizer(this)
        speechSynthesizer = TinyVocaSpeechSynthesizer(this, fallback = fallbackSynthesizer)
        speechSynthesizer.setSpeechRate(appSettings.speechRate)

        playbackController = AudioPlaybackController(
            synthesizer = if (appSettings.isAutoTtsEnabled) speechSynthesizer else null
        )
        privacyGuard = AudioPrivacyGuard(this, playbackController)

        cloudClient = CloudClient(
            serverUrl = appSettings.serverUrl,
            userId = "user_pixel",
            deviceId = deviceId,
            clientType = "pixel_10"
        )

        stateMachine = SessionStateMachine(
            dispatcher = dispatcher,
            memoryVault = memoryVault,
            cloudClient = cloudClient,
            playbackController = playbackController,
            diagnosticLogger = diagnosticLogger
        ).apply {
            isCloudConsented = appSettings.isCloudConsented
            activePersona = appSettings.activePersona
            customLlmUrl = appSettings.customLlmUrl
            customLlmKey = appSettings.customLlmKey
            customLlmModel = appSettings.customLlmModel
        }

        val audioAgentManager = com.ai.audioagent.manager.AudioAgentManager.getInstance(this)
        if (appSettings.engineMode == AppSettings.ENGINE_NATIVE_C_EDGE) {
            audioAgentManager.setLlmEngineMode(appSettings.nativeLlmMode)
            if (appSettings.customLlmUrl.isNotBlank()) {
                audioAgentManager.setCloudLlmConfig(
                    appSettings.customLlmUrl,
                    appSettings.customLlmKey,
                    appSettings.customLlmModel
                )
            }
        }

        appScope.launch {
            stateMachine.state.collect { state ->
                if (appSettings.engineMode != AppSettings.ENGINE_NATIVE_C_EDGE) {
                    _activeSessionState.value = state
                }
            }
        }

        audioAgentManager.addListener(object : AudioAgentListener {
            override fun onStateChanged(newState: AgentState, oldState: AgentState) {
                if (appSettings.engineMode == AppSettings.ENGINE_NATIVE_C_EDGE) {
                    _activeSessionState.value = when (newState) {
                        AgentState.IDLE -> if (audioAgentManager.isRunning) SessionState.LISTENING else SessionState.STOPPED
                        AgentState.LISTENING -> SessionState.LISTENING
                        AgentState.THINKING -> SessionState.LOCAL_PROCESSING
                        AgentState.SPEAKING -> SessionState.SPEAKING
                    }
                }
            }
            override fun onAsrPartial(partialText: String) {}
            override fun onAsrFinal(finalText: String) {}
            override fun onTtsSentenceStart(sentence: String) {}
            override fun onToolCall(toolJson: String) {}
            override fun onBargeIn(spokenTextRetained: String) {}
            override fun onWatchdogFallback(reason: String) {}
        })
        syncActiveEngineState()

        audioFocusHelper = AudioFocusHelper(this, object : AudioFocusListener {
            override fun onAudioFocusLost(isTransient: Boolean) {
                stateMachine.pauseSession(reason = if (isTransient) "audio_focus_loss_transient" else "audio_focus_loss")
            }

            override fun onAudioFocusGained() {
                // Focus regained
            }
        })

        privacyGuard.addListener(object : AudioPrivacyListener {
            override fun onAudioRouteBecameNoisy() {
                stateMachine.pauseSession(reason = "audio_becoming_noisy")
            }

            override fun onAudioDevicesChanged(isPrivateOutputConnected: Boolean) {
                // Route changed
            }
        })
    }

    fun syncActiveEngineState() {
        if (appSettings.engineMode == AppSettings.ENGINE_NATIVE_C_EDGE) {
            val audioAgent = com.ai.audioagent.manager.AudioAgentManager.getInstance(this)
            _activeSessionState.value = if (audioAgent.isRunning) {
                SessionState.LISTENING
            } else {
                SessionState.STOPPED
            }
        } else {
            _activeSessionState.value = stateMachine.state.value
        }
    }
}
