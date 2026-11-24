package com.avatar.android.core

import com.avatar.android.core.audio.SpeechRecognitionHelper
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class SpeechRecognitionHelperTest {

    @Test
    fun testFallbackDetectionWhenSystemSpeechUnavailable() {
        var noticeReceived = ""

        val helper = SpeechRecognitionHelper(
            context = null,
            onFinalResult = {},
            audioAgentManager = null,
            onFallbackNotice = { notice ->
                noticeReceived = notice
            }
        )

        // Without context / in pure JVM unit test environment, system speech recognizer is unavailable
        assertFalse(helper.isSystemAvailable)
        assertFalse(helper.isNativeAvailable)
        assertFalse(helper.isAvailable)

        // Attempting to listen without ASR model notifies user gracefully without crash
        helper.startListening()
        assertFalse(helper.isListening.value)
        assertTrue(noticeReceived.contains("当前机型缺少系统语音服务") || noticeReceived.contains("下载端侧 ASR"))
    }
}
