package com.avatar.android.core

import com.avatar.android.core.audio.AudioPlaybackController
import com.avatar.android.core.audio.AudioPrivacyGuard
import com.avatar.android.core.audio.SpeechSynthesizer
import com.avatar.android.core.cloud.CloudClient
import com.avatar.android.core.config.AppSettings
import com.avatar.android.core.diagnostics.DiagnosticLogger
import com.avatar.android.core.dispatcher.FastDispatcher
import com.avatar.android.core.memory.MemoryVault
import com.avatar.android.core.state.SessionStateMachine
import com.avatar.android.ui.VoiceAgentViewModel
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.test.UnconfinedTestDispatcher
import kotlinx.coroutines.test.resetMain
import kotlinx.coroutines.test.setMain
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import java.io.File

@OptIn(ExperimentalCoroutinesApi::class)
class VoiceAgentViewModelTest {

    private val testDispatcher = UnconfinedTestDispatcher()
    private lateinit var tempDir: File
    private lateinit var stateMachine: SessionStateMachine
    private lateinit var memoryVault: MemoryVault
    private lateinit var playbackController: AudioPlaybackController
    private lateinit var cloudClient: CloudClient
    private lateinit var privacyGuard: AudioPrivacyGuard
    private lateinit var viewModel: VoiceAgentViewModel

    @Before
    fun setUp() {
        Dispatchers.setMain(testDispatcher)

        tempDir = File.createTempFile("avatar_vm_test", "_dir")
        tempDir.delete()
        tempDir.mkdirs()

        val memFile = File(tempDir, "memory.json")
        val diagFile = File(tempDir, "diagnostics.log")

        val dispatcher = FastDispatcher()
        memoryVault = MemoryVault(memFile, "test_device")
        val mockSynthesizer = object : SpeechSynthesizer {
            override val isAvailable: Boolean = true
            override fun speak(turnId: String, text: String, onStart: (() -> Unit)?, onDone: (() -> Unit)?, onError: ((String) -> Unit)?) {}
            override fun speakChunk(turnId: String, utteranceId: String, text: String, isQueueAdd: Boolean, onStart: (() -> Unit)?, onDone: (() -> Unit)?, onError: ((String) -> Unit)?) {}
            override fun stop() {}
            override fun setSpeechRate(rate: Float) {}
            override fun setPitch(pitch: Float) {}
            override fun release() {}
        }
        playbackController = AudioPlaybackController(synthesizer = mockSynthesizer)
        val diagnosticLogger = DiagnosticLogger(diagFile)
        cloudClient = CloudClient("http://localhost:8088", "user_1", "dev_1", "pixel_10")
        privacyGuard = AudioPrivacyGuard(null, playbackController)

        stateMachine = SessionStateMachine(
            dispatcher = dispatcher,
            memoryVault = memoryVault,
            cloudClient = cloudClient,
            playbackController = playbackController,
            diagnosticLogger = diagnosticLogger
        )

        viewModel = VoiceAgentViewModel(
            stateMachine = stateMachine,
            memoryVault = memoryVault,
            playbackController = playbackController,
            privacyGuard = privacyGuard,
            cloudClient = cloudClient,
            deviceId = "test_device",
            appSettings = null,
            speechRecognitionHelper = null,
            audioAgentManager = null
        )
    }

    @After
    fun tearDown() {
        Dispatchers.resetMain()
        tempDir.deleteRecursively()
    }

    @Test
    fun testDefaultEngineModeIsHybridCloud() {
        assertEquals(AppSettings.ENGINE_HYBRID_CLOUD, viewModel.engineMode.value)
        assertEquals(AppSettings.NATIVE_LLM_MNN_LOCAL, viewModel.nativeLlmMode.value)
    }

    @Test
    fun testUpdateSettingsEngineModeSwitching() {
        viewModel.updateSettings(
            serverUrl = "http://192.168.1.50:8088",
            isCloudConsented = true,
            autoTts = true,
            speechRate = 1.2f,
            activePersona = "pet",
            customLlmUrl = "http://192.168.1.50:11434/v1",
            customLlmKey = "sk-test",
            customLlmModel = "qwen2.5:7b",
            engineMode = AppSettings.ENGINE_NATIVE_C_EDGE,
            nativeLlmMode = AppSettings.NATIVE_LLM_HTTP_CLOUD
        )

        assertEquals(AppSettings.ENGINE_NATIVE_C_EDGE, viewModel.engineMode.value)
        assertEquals(AppSettings.NATIVE_LLM_HTTP_CLOUD, viewModel.nativeLlmMode.value)
        assertEquals("pet", viewModel.activePersona.value)
        assertEquals("http://192.168.1.50:8088", cloudClient.serverUrl)
    }

    @Test
    fun testUtteranceSubmissionInHybridMode() {
        viewModel.submitUtterance("你好，小助手")
        val messages = viewModel.messages.value
        assertTrue(messages.any { it.text == "你好，小助手" })
    }

    @Test
    fun testWakeWordDefaultAndToggle() {
        assertTrue(viewModel.isWakeWordEnabled.value)

        viewModel.setWakeWordEnabled(false)
        assertEquals(false, viewModel.isWakeWordEnabled.value)

        viewModel.setWakeWordEnabled(true)
        assertTrue(viewModel.isWakeWordEnabled.value)
    }

    @Test
    fun testWakeWordEventClearAndSettingsUpdate() {
        assertEquals(null, viewModel.wakeWordEvent.value)

        viewModel.updateSettings(
            serverUrl = "http://localhost:8088",
            isCloudConsented = true,
            autoTts = true,
            speechRate = 1.0f,
            activePersona = "companion",
            customLlmUrl = "",
            customLlmKey = "",
            customLlmModel = "",
            isWakeWordEnabled = false
        )
        assertEquals(false, viewModel.isWakeWordEnabled.value)

        viewModel.clearWakeWordEvent()
        assertEquals(null, viewModel.wakeWordEvent.value)
    }

    @Test
    fun testDualEngineSessionStateTransitions() {
        assertEquals(com.avatar.android.core.state.SessionState.STOPPED, viewModel.sessionState.value)
        assertEquals(false, viewModel.isPlaying.value)
        assertEquals(false, viewModel.isVoiceListening.value)

        viewModel.startSession(hasMicPermission = true)
        assertEquals(com.avatar.android.core.state.SessionState.LISTENING, viewModel.sessionState.value)

        viewModel.stopSession()
        assertEquals(com.avatar.android.core.state.SessionState.STOPPED, viewModel.sessionState.value)
        assertEquals(false, viewModel.isPlaying.value)
        assertEquals(false, viewModel.isVoiceListening.value)
    }
}
