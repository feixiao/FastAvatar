package com.avatar.android.core.audio

import android.util.Log

/**
 * JNI wrapper for standalone C++ TinyVoca-zh 24kHz synthesis engine.
 */
object TinyVocaNative {
    private const val TAG = "TinyVocaNative"

    @Volatile
    private var nativeLoaded = false

    fun ensureLoaded(): Boolean {
        if (nativeLoaded) return true
        return try {
            try {
                System.loadLibrary("onnxruntime")
            } catch (e: Throwable) {
                Log.w(TAG, "Pre-load onnxruntime notice: ${e.message}")
            }
            System.loadLibrary("audio_agent")
            nativeLoaded = true
            true
        } catch (e: Throwable) {
            Log.w(TAG, "Failed to load audio_agent library: ${e.message}")
            false
        }
    }

    val isAvailable: Boolean
        get() {
            if (!ensureLoaded()) return false
            return try {
                nativeIsReady()
            } catch (_: Throwable) {
                false
            }
        }

    fun init(modelDir: String): Boolean {
        if (!ensureLoaded()) return false
        return try {
            nativeInit(modelDir)
        } catch (e: Throwable) {
            Log.e(TAG, "nativeInit failed: ${e.message}")
            false
        }
    }

    fun synthesize(text: String, voiceName: String = "F1", speed: Float = 1.0f): FloatArray? {
        if (!ensureLoaded()) return null
        return try {
            nativeSynthesize(text, voiceName, speed)
        } catch (e: Throwable) {
            Log.e(TAG, "nativeSynthesize failed: ${e.message}")
            null
        }
    }

    fun release() {
        if (!ensureLoaded()) return
        try {
            nativeRelease()
        } catch (e: Throwable) {
            Log.w(TAG, "nativeRelease failed: ${e.message}")
        }
    }

    @JvmStatic
    private external fun nativeInit(modelDir: String): Boolean

    @JvmStatic
    private external fun nativeIsReady(): Boolean

    @JvmStatic
    private external fun nativeSynthesize(text: String, voiceName: String, speed: Float): FloatArray?

    @JvmStatic
    private external fun nativeRelease()
}
