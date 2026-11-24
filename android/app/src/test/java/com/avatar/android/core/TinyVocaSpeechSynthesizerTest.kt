package com.avatar.android.core

import com.avatar.android.core.audio.SpeechSynthesizer
import com.avatar.android.core.audio.TinyVocaSpeechSynthesizer
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import java.io.File

class TinyVocaSpeechSynthesizerTest {

    private var mockSpokenText: String = ""
    private var mockStopped: Boolean = false
    private var mockSpeechRate: Float = 1.0f

    private val mockFallback = object : SpeechSynthesizer {
        override val isAvailable: Boolean = true

        override fun speak(
            turnId: String,
            text: String,
            onStart: (() -> Unit)?,
            onDone: (() -> Unit)?,
            onError: ((String) -> Unit)?
        ) {
            mockSpokenText = text
            onStart?.invoke()
            onDone?.invoke()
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
            mockSpokenText += text
            onStart?.invoke()
            onDone?.invoke()
        }

        override fun stop() {
            mockStopped = true
        }

        override fun setSpeechRate(rate: Float) {
            mockSpeechRate = rate
        }

        override fun setPitch(pitch: Float) {}

        override fun release() {}
    }

    @Test
    fun testFallbackDelegationWhenNativeNotLoaded() {
        val synth = TinyVocaSpeechSynthesizer(
            context = null,
            fallback = mockFallback
        )

        assertTrue(synth.isAvailable)

        synth.speak("turn1", "测试语音回落", onStart = {}, onDone = {}, onError = {})
        assertEquals("测试语音回落", mockSpokenText)

        synth.setSpeechRate(1.25f)
        assertEquals(1.25f, mockSpeechRate, 0.01f)

        synth.stop()
        assertTrue(mockStopped)
    }

    @Test
    fun testPersonaVoiceMapping() {
        val synth = TinyVocaSpeechSynthesizer(
            context = null,
            fallback = mockFallback
        )

        // Verify updatePersonaVoice executes without error across all supported personas
        synth.updatePersonaVoice("companion")
        synth.updatePersonaVoice("pet")
        synth.updatePersonaVoice("jarvis")
        synth.updatePersonaVoice("roaster")
        synth.updatePersonaVoice("girlfriend")
        synth.updatePersonaVoice("whale")
    }
}
