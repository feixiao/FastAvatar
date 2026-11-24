#pragma once

#include <jni.h>

#ifdef __cplusplus
extern "C" {
#endif

// JNI function prototypes for package com.ai.audioagent.nativebridge.AudioAgentNative

JNIEXPORT jlong JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeCreate(
    JNIEnv* env,
    jobject thiz,
    jstring system_prompt
);

JNIEXPORT jboolean JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeStart(
    JNIEnv* env,
    jobject thiz,
    jlong handle
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeStop(
    JNIEnv* env,
    jobject thiz,
    jlong handle
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativePauseAudioIO(
    JNIEnv* env,
    jobject thiz,
    jlong handle
);

JNIEXPORT jboolean JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeResumeAudioIO(
    JNIEnv* env,
    jobject thiz,
    jlong handle
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeTriggerBargeIn(
    JNIEnv* env,
    jobject thiz,
    jlong handle
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSubmitUserQuery(
    JNIEnv* env,
    jobject thiz,
    jlong handle,
    jstring query
);

JNIEXPORT jint JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeGetState(
    JNIEnv* env,
    jobject thiz,
    jlong handle
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeOnThermalChanged(
    JNIEnv* env,
    jobject thiz,
    jlong handle,
    jint thermal_status
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetModelPath(
    JNIEnv* env,
    jobject thiz,
    jlong handle,
    jstring model_path
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetLlmModelPath(
    JNIEnv* env,
    jobject thiz,
    jlong handle,
    jstring model_path
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetLlmEngineMode(
    JNIEnv* env,
    jobject thiz,
    jlong handle,
    jint mode
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetCloudLlmConfig(
    JNIEnv* env,
    jobject thiz,
    jlong handle,
    jstring base_url,
    jstring api_key,
    jstring model
);

JNIEXPORT jstring JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeGetLlmStats(
    JNIEnv* env,
    jobject thiz,
    jlong handle
);

JNIEXPORT jintArray JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeGetTopPerformanceCores(
    JNIEnv* env,
    jclass clazz,
    jint top_n
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeDestroy(
    JNIEnv* env,
    jobject thiz,
    jlong handle
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetWakeWordEnabled(
    JNIEnv* env,
    jobject thiz,
    jlong handle,
    jboolean enabled
);

JNIEXPORT jboolean JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeIsWakeWordEnabled(
    JNIEnv* env,
    jobject thiz,
    jlong handle
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetWakeWords(
    JNIEnv* env,
    jobject thiz,
    jlong handle,
    jobjectArray words_array
);

JNIEXPORT jboolean JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeLoadTtsModel(
    JNIEnv* env,
    jobject thiz,
    jlong handle,
    jstring model_dir,
    jstring vits_model,
    jstring tokens,
    jstring lexicon,
    jstring data_dir
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetTtsVoice(
    JNIEnv* env,
    jobject thiz,
    jlong handle,
    jint sid
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetTtsSpeed(
    JNIEnv* env,
    jobject thiz,
    jlong handle,
    jfloat speed
);

JNIEXPORT jboolean JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeLoadTinyVocaModel(
    JNIEnv* env,
    jobject thiz,
    jlong handle,
    jstring model_dir
);

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetTinyVocaVoice(
    JNIEnv* env,
    jobject thiz,
    jlong handle,
    jstring voice_name
);

// Standalone TinyVoca API for com.avatar.android.core.audio.TinyVocaNative
JNIEXPORT jboolean JNICALL
Java_com_avatar_android_core_audio_TinyVocaNative_nativeInit(
    JNIEnv* env,
    jclass clazz,
    jstring model_dir
);

JNIEXPORT jboolean JNICALL
Java_com_avatar_android_core_audio_TinyVocaNative_nativeIsReady(
    JNIEnv* env,
    jclass clazz
);

JNIEXPORT jfloatArray JNICALL
Java_com_avatar_android_core_audio_TinyVocaNative_nativeSynthesize(
    JNIEnv* env,
    jclass clazz,
    jstring text,
    jstring voice_name,
    jfloat speed
);

JNIEXPORT void JNICALL
Java_com_avatar_android_core_audio_TinyVocaNative_nativeRelease(
    JNIEnv* env,
    jclass clazz
);

#ifdef __cplusplus
}
#endif
