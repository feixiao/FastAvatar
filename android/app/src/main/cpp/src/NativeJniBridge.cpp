#include "NativeJniBridge.hpp"
#include "AudioAgentPipeline.hpp"
#include "CpuAffinity.hpp"
#include "MnnLlmEngine.hpp"
#include "HttpLlmEngine.hpp"
#include "MockCloudLlmEngine.hpp"
#include "SherpaOnnxPerceptionEngine.hpp"
#include "SherpaOnnxTtsEngine.hpp"
#include "TinyVocaTtsEngine.hpp"
#include "IntentArbiter.hpp"
#include <android/log.h>

#define TAG "AudioAgentNative"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

namespace audio_agent {


/**
 * @brief JNI 桥接上下文：持有 JavaVM 指针、回调 GlobalRef 与流水线对象实例
 */
struct JniBridgeContext {
    JavaVM* jvm{nullptr};
    jobject listener_global_ref{nullptr};
    std::shared_ptr<AudioAgentPipeline> pipeline;
    std::shared_ptr<MnnLlmEngine> mnn_llm;
    std::shared_ptr<HttpLlmEngine> cloud_llm;
    std::shared_ptr<TinyVocaTtsEngine> tiny_voca_tts;
    std::shared_ptr<SherpaOnnxTtsEngine> sherpa_tts;
    std::shared_ptr<ISpeechSynthesisEngine> tts;
    jmethodID mid_on_llm_stats{nullptr};

    jmethodID mid_on_state_changed{nullptr};
    jmethodID mid_on_asr_partial{nullptr};
    jmethodID mid_on_asr_final{nullptr};
    jmethodID mid_on_tts_sentence_start{nullptr};
    jmethodID mid_on_tool_call{nullptr};
    jmethodID mid_on_barge_in{nullptr};
    jmethodID mid_on_watchdog_fallback{nullptr};
    jmethodID mid_on_wake_word{nullptr};

    /**
     * @brief 跨线程安全执行 JNI 回调辅助函数
     * 
     * 解决底层 C++ 工作线程（如 Perception/Cognition/Expression）无 JNIEnv 环境的问题：
     * 自动通过 JavaVM::AttachCurrentThread 挂载线程并在执行完后 Detach。
     */
    void CallVoidMethodWithEnv(std::function<void(JNIEnv*)> fn) {
        if (!jvm || !listener_global_ref) return;

        JNIEnv* env = nullptr;
        bool need_detach = false;
        jint res = jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
        if (res == JNI_EDETACHED) {
            if (jvm->AttachCurrentThread(&env, nullptr) == 0) {
                need_detach = true;
            }
        }

        if (env) {
            fn(env);
            if (env->ExceptionCheck()) {
                env->ExceptionDescribe();
                env->ExceptionClear();
            }
            if (need_detach) {
                jvm->DetachCurrentThread();
            }
        }
    }
};

} // namespace audio_agent

using namespace audio_agent;

extern "C" {

/**
 * @brief JNI 导出：创建全双工 Agent 核心流水线实例并绑定上层 Java 回调
 */
JNIEXPORT jlong JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeCreate(
    JNIEnv* env,
    jobject thiz,
    jstring system_prompt
) {
    auto* ctx = new JniBridgeContext();
    env->GetJavaVM(&ctx->jvm);
    ctx->listener_global_ref = env->NewGlobalRef(thiz);

    // 缓存 Java 层回调 MethodID
    jclass cls = env->GetObjectClass(thiz);
    ctx->mid_on_state_changed = env->GetMethodID(cls, "onNativeStateChanged", "(II)V");
    ctx->mid_on_asr_partial = env->GetMethodID(cls, "onNativeAsrPartial", "(Ljava/lang/String;)V");
    ctx->mid_on_asr_final = env->GetMethodID(cls, "onNativeAsrFinal", "(Ljava/lang/String;)V");
    ctx->mid_on_tts_sentence_start = env->GetMethodID(cls, "onNativeTtsSentenceStart", "(Ljava/lang/String;)V");
    ctx->mid_on_tool_call = env->GetMethodID(cls, "onNativeToolCall", "(Ljava/lang/String;)V");
    ctx->mid_on_barge_in = env->GetMethodID(cls, "onNativeBargeIn", "(Ljava/lang/String;)V");
    ctx->mid_on_watchdog_fallback = env->GetMethodID(cls, "onNativeWatchdogFallback", "(Ljava/lang/String;)V");
    ctx->mid_on_llm_stats = env->GetMethodID(cls, "onNativeLlmStats", "(Ljava/lang/String;)V");
    ctx->mid_on_wake_word = env->GetMethodID(cls, "onNativeWakeWord", "(Ljava/lang/String;)V");

    std::string sys_prompt;
    if (system_prompt) {
        const char* sys_prompt_cstr = env->GetStringUTFChars(system_prompt, nullptr);
        if (sys_prompt_cstr) {
            sys_prompt = sys_prompt_cstr;
            env->ReleaseStringUTFChars(system_prompt, sys_prompt_cstr);
        }
    }

    auto perception = std::make_shared<SherpaOnnxPerceptionEngine>();
    ctx->mnn_llm = std::make_shared<MnnLlmEngine>();
    HttpLlmConfig http_config;
    http_config.base_url = "http://127.0.0.1:11434/v1";
    http_config.timeout_ms = 15000;
    http_config.fallback_to_rules = true;
    ctx->cloud_llm = std::make_shared<HttpLlmEngine>(nullptr, http_config);
    ctx->tiny_voca_tts = std::make_shared<TinyVocaTtsEngine>();
    ctx->tts = ctx->tiny_voca_tts; // 默认采用自研 24kHz TinyVoca-zh 纯端侧引擎
    auto tts = ctx->tts;
    // 预热 MNN-LLM 系统前缀缓存
    ctx->mnn_llm->WarmupPrefix(sys_prompt);

    PipelineObserver observer;
    observer.on_state_changed = [ctx](AgentState new_state, AgentState old_state) {
        ctx->CallVoidMethodWithEnv([ctx, new_state, old_state](JNIEnv* env) {
            if (ctx->mid_on_state_changed) {
                env->CallVoidMethod(
                    ctx->listener_global_ref,
                    ctx->mid_on_state_changed,
                    static_cast<jint>(new_state),
                    static_cast<jint>(old_state)
                );
            }
        });
    };

    observer.on_asr_partial = [ctx](const std::string& partial) {
        ctx->CallVoidMethodWithEnv([ctx, partial](JNIEnv* env) {
            if (ctx->mid_on_asr_partial) {
                jstring js = env->NewStringUTF(partial.c_str());
                env->CallVoidMethod(ctx->listener_global_ref, ctx->mid_on_asr_partial, js);
                env->DeleteLocalRef(js);
            }
        });
    };

    observer.on_asr_final = [ctx](const std::string& final_text) {
        ctx->CallVoidMethodWithEnv([ctx, final_text](JNIEnv* env) {
            if (ctx->mid_on_asr_final) {
                jstring js = env->NewStringUTF(final_text.c_str());
                env->CallVoidMethod(ctx->listener_global_ref, ctx->mid_on_asr_final, js);
                env->DeleteLocalRef(js);
            }
        });
    };

    observer.on_tts_sentence_start = [ctx](const std::string& sentence) {
        ctx->CallVoidMethodWithEnv([ctx, sentence](JNIEnv* env) {
            if (ctx->mid_on_tts_sentence_start) {
                jstring js = env->NewStringUTF(sentence.c_str());
                env->CallVoidMethod(ctx->listener_global_ref, ctx->mid_on_tts_sentence_start, js);
                env->DeleteLocalRef(js);
            }
        });
    };

    observer.on_tool_call = [ctx](const std::string& tool_json) {
        ctx->CallVoidMethodWithEnv([ctx, tool_json](JNIEnv* env) {
            if (ctx->mid_on_tool_call) {
                jstring js = env->NewStringUTF(tool_json.c_str());
                env->CallVoidMethod(ctx->listener_global_ref, ctx->mid_on_tool_call, js);
                env->DeleteLocalRef(js);
            }
        });
    };

    observer.on_barge_in = [ctx](const std::string& spoken_text) {
        ctx->CallVoidMethodWithEnv([ctx, spoken_text](JNIEnv* env) {
            if (ctx->mid_on_barge_in) {
                jstring js = env->NewStringUTF(spoken_text.c_str());
                env->CallVoidMethod(ctx->listener_global_ref, ctx->mid_on_barge_in, js);
                env->DeleteLocalRef(js);
            }
        });
    };

    observer.on_watchdog_fallback = [ctx](const std::string& reason) {
        ctx->CallVoidMethodWithEnv([ctx, reason](JNIEnv* env) {
            if (ctx->mid_on_watchdog_fallback) {
                jstring js = env->NewStringUTF(reason.c_str());
                env->CallVoidMethod(ctx->listener_global_ref, ctx->mid_on_watchdog_fallback, js);
                env->DeleteLocalRef(js);
            }
        });
    };

    observer.on_llm_stats = [ctx](const LlmStats& stats) {
        ctx->CallVoidMethodWithEnv([ctx, stats](JNIEnv* env) {
            if (ctx->mid_on_llm_stats) {
                char json_buf[512];
                snprintf(json_buf, sizeof(json_buf),
                         R"({"engine":"%s","ttft_ms":%lld,"prefill_ms":%lld,"tps":%.1f,"kv_tokens":%zu,"gen_tokens":%zu,"prefix_hit":%s})",
                         stats.engine_name.c_str(),
                         static_cast<long long>(stats.ttft_ms),
                         static_cast<long long>(stats.prefill_latency_ms),
                         stats.tokens_per_second,
                         stats.kv_cache_tokens,
                         stats.generated_tokens,
                         stats.is_prefix_hit ? "true" : "false");
                jstring js = env->NewStringUTF(json_buf);
                env->CallVoidMethod(ctx->listener_global_ref, ctx->mid_on_llm_stats, js);
                env->DeleteLocalRef(js);
            }
        });
    };

    observer.on_wake_word_detected = [ctx](const std::string& keyword) {
        ctx->CallVoidMethodWithEnv([ctx, keyword](JNIEnv* env) {
            if (ctx->mid_on_wake_word) {
                jstring js = env->NewStringUTF(keyword.c_str());
                env->CallVoidMethod(ctx->listener_global_ref, ctx->mid_on_wake_word, js);
                env->DeleteLocalRef(js);
            }
        });
    };

    ctx->pipeline = std::make_shared<AudioAgentPipeline>(perception, ctx->mnn_llm, tts, std::move(observer), sys_prompt);
    return reinterpret_cast<jlong>(ctx);
}

/**
 * @brief JNI 导出：启动全双工录音放音与推理线程
 */
JNIEXPORT jboolean JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeStart(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx || !ctx->pipeline) return JNI_FALSE;
    return ctx->pipeline->Start() ? JNI_TRUE : JNI_FALSE;
}

/**
 * @brief JNI 导出：停止全双工流水线
 */
JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeStop(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (ctx && ctx->pipeline) {
        ctx->pipeline->Stop();
    }
}

/**
 * @brief JNI 导出：挂起底层硬件音频 IO
 */
JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativePauseAudioIO(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (ctx && ctx->pipeline) {
        ctx->pipeline->PauseAudioIO();
    }
}

/**
 * @brief JNI 导出：恢复底层硬件音频 IO
 */
JNIEXPORT jboolean JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeResumeAudioIO(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx || !ctx->pipeline) return JNI_FALSE;
    return ctx->pipeline->ResumeAudioIO() ? JNI_TRUE : JNI_FALSE;
}

/**
 * @brief JNI 导出：外部手动触发打断（如点击界面打断按钮）
 */
JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeTriggerBargeIn(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (ctx && ctx->pipeline) {
        ctx->pipeline->TriggerBargeIn();
    }
}

/**
 * @brief JNI 导出：外部手动提交文本提问
 */
JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSubmitUserQuery(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jstring query
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx || !ctx->pipeline || !query) return;

    std::string query_cpp;
    const char* q_str = env->GetStringUTFChars(query, nullptr);
    if (q_str) {
        query_cpp = q_str;
        env->ReleaseStringUTFChars(query, q_str);
    }

    ctx->pipeline->SubmitUserQuery(query_cpp);
}

/**
 * @brief JNI 导出：获取当前 Agent 状态枚举
 */
JNIEXPORT jint JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeGetState(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx || !ctx->pipeline) return -1;
    return static_cast<jint>(ctx->pipeline->GetState());
}

/**
 * @brief JNI 导出：同步系统温控状态至本地推理引擎
 */
JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeOnThermalChanged(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle,
    jint thermal_status
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (ctx && ctx->pipeline) {
        ctx->pipeline->OnThermalStatusChanged(thermal_status);
    }
}

/**
 * @brief JNI 导出：动态加载 ASR 感知模型权重目录
 */
JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetModelPath(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jstring model_path
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx || !ctx->pipeline) return;

    std::string path_cpp;
    if (model_path) {
        const char* p_str = env->GetStringUTFChars(model_path, nullptr);
        if (p_str) {
            path_cpp = p_str;
            env->ReleaseStringUTFChars(model_path, p_str);
        }
    }
    ctx->pipeline->SetModelPath(path_cpp);
}

/**
 * @brief JNI 导出：动态加载 MNN-LLM 大模型权重目录（如 Qwen2.5-0.5B）
 */
JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetLlmModelPath(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jstring model_path
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx || !ctx->mnn_llm) return;

    std::string path_cpp;
    if (model_path) {
        const char* p_str = env->GetStringUTFChars(model_path, nullptr);
        if (p_str) {
            path_cpp = p_str;
            env->ReleaseStringUTFChars(model_path, p_str);
        }
    }
    ctx->mnn_llm->LoadModel(path_cpp);
}

/**
 * @brief JNI 导出：在云端 Mock 引擎（A-Side）与端侧 MNN 本地引擎（B-Side）间动态切换
 */
JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetLlmEngineMode(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle,
    jint mode
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx || !ctx->pipeline) return;

    if (mode == 1 && ctx->cloud_llm) {
        ctx->pipeline->SetLlmEngine(ctx->cloud_llm);
        LOGI("Switched active LLM Engine to: Cloud-API HttpLlmEngine (A-Side)");
    } else if (ctx->mnn_llm) {
        ctx->pipeline->SetLlmEngine(ctx->mnn_llm);
        LOGI("Switched active LLM Engine to: MNN-LLM On-Device (B-Side)");
    }
}

/**
 * @brief JNI 导出：动态配置云端/私网外部大模型 HTTP SSE 端点与认证凭据
 */
JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetCloudLlmConfig(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jstring base_url,
    jstring api_key,
    jstring model
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx) return;

    std::string url_str, key_str, model_str;
    if (base_url) {
        const char* c = env->GetStringUTFChars(base_url, nullptr);
        if (c) { url_str = c; env->ReleaseStringUTFChars(base_url, c); }
    }
    if (api_key) {
        const char* c = env->GetStringUTFChars(api_key, nullptr);
        if (c) { key_str = c; env->ReleaseStringUTFChars(api_key, c); }
    }
    if (model) {
        const char* c = env->GetStringUTFChars(model, nullptr);
        if (c) { model_str = c; env->ReleaseStringUTFChars(model, c); }
    }

    HttpLlmConfig cfg;
    cfg.base_url = url_str.empty() ? "http://127.0.0.1:11434/v1" : url_str;
    cfg.api_key = key_str;
    cfg.model = model_str;
    cfg.timeout_ms = 15000;
    cfg.fallback_to_rules = true;

    auto persona_mgr = ctx->pipeline ? &ctx->pipeline->GetPersonaManager() : nullptr;
    ctx->cloud_llm = std::make_shared<HttpLlmEngine>(nullptr, cfg, persona_mgr);
    LOGI("Configured Cloud HttpLlmEngine: url=%s, model=%s", cfg.base_url.c_str(), cfg.model.c_str());
}

/**
 * @brief JNI 导出：获取 LLM 实时性能遥测数据（TTFT、Prefill耗时、解码速度 TPS、KV Cache Token 数）
 */
JNIEXPORT jstring JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeGetLlmStats(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx || !ctx->pipeline) return env->NewStringUTF("{}");

    auto stats = ctx->pipeline->GetLlmStats();
    char json_buf[512];
    snprintf(json_buf, sizeof(json_buf),
             R"({"engine":"%s","ttft_ms":%lld,"prefill_ms":%lld,"tps":%.1f,"kv_tokens":%zu,"gen_tokens":%zu,"prefix_hit":%s})",
             stats.engine_name.c_str(),
             static_cast<long long>(stats.ttft_ms),
             static_cast<long long>(stats.prefill_latency_ms),
             stats.tokens_per_second,
             stats.kv_cache_tokens,
             stats.generated_tokens,
             stats.is_prefix_hit ? "true" : "false");
    return env->NewStringUTF(json_buf);
}

/**
 * @brief JNI 导出：探测当前设备物理高性能核心编号列表
 */
JNIEXPORT jintArray JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeGetTopPerformanceCores(
    JNIEnv* env,
    jclass /*clazz*/,
    jint top_n
) {
    auto cores = DetectTopPerformanceCores(top_n > 0 ? top_n : 4);
    jintArray result = env->NewIntArray(static_cast<jsize>(cores.size()));
    if (!cores.empty()) {
        env->SetIntArrayRegion(result, 0, static_cast<jsize>(cores.size()), reinterpret_cast<const jint*>(cores.data()));
    }
    return result;
}

/**
 * @brief JNI 导出：调用 C++ IntentArbiter + TinyIntentClassifier 进行统一多域指令分流与上下文复杂度分类
 */
JNIEXPORT jstring JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeDispatchIntentContext(
    JNIEnv* env,
    jclass /*clazz*/,
    jstring j_query,
    jstring j_last_route,
    jstring j_last_domain
) {
    if (!j_query) return env->NewStringUTF("");
    const char* c_query = env->GetStringUTFChars(j_query, nullptr);
    const char* c_route = j_last_route ? env->GetStringUTFChars(j_last_route, nullptr) : "";
    const char* c_domain = j_last_domain ? env->GetStringUTFChars(j_last_domain, nullptr) : "";

    std::string result = IntentArbiter::ResolveDispatchJson(
        c_query ? c_query : "",
        c_route ? c_route : "",
        c_domain ? c_domain : ""
    );

    env->ReleaseStringUTFChars(j_query, c_query);
    if (j_last_route) env->ReleaseStringUTFChars(j_last_route, c_route);
    if (j_last_domain) env->ReleaseStringUTFChars(j_last_domain, c_domain);

    return env->NewStringUTF(result.c_str());
}

/**
 * @brief JNI 导出：销毁流水线实例并释放 GlobalRef 与上下文指针
 */
JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeDestroy(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (ctx) {
        if (ctx->pipeline) {
            ctx->pipeline->Stop();
        }
        if (ctx->listener_global_ref) {
            env->DeleteGlobalRef(ctx->listener_global_ref);
        }
        delete ctx;
    }
}

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetWakeWordEnabled(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle,
    jboolean enabled
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (ctx && ctx->pipeline) {
        ctx->pipeline->SetWakeWordEnabled(enabled == JNI_TRUE);
    }
}

JNIEXPORT jboolean JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeIsWakeWordEnabled(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (ctx && ctx->pipeline) {
        return ctx->pipeline->IsWakeWordEnabled() ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetWakeWords(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jobjectArray words_array
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx || !ctx->pipeline || !words_array) return;

    jsize len = env->GetArrayLength(words_array);
    std::vector<std::string> words;
    words.reserve(len);
    for (jsize i = 0; i < len; ++i) {
        auto* jstr = static_cast<jstring>(env->GetObjectArrayElement(words_array, i));
        if (jstr) {
            const char* str = env->GetStringUTFChars(jstr, nullptr);
            if (str) {
                words.emplace_back(str);
                env->ReleaseStringUTFChars(jstr, str);
            }
            env->DeleteLocalRef(jstr);
        }
    }
    ctx->pipeline->SetWakeWords(words);
}

JNIEXPORT jboolean JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeLoadTtsModel(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jstring model_dir,
    jstring vits_model,
    jstring tokens,
    jstring lexicon,
    jstring data_dir
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx) return JNI_FALSE;

    std::string s_dir = model_dir ? env->GetStringUTFChars(model_dir, nullptr) : "";
    std::string s_vits = vits_model ? env->GetStringUTFChars(vits_model, nullptr) : "";

    // 若未传入独立 vits 权重或 tiny_voca_tts 处于激活态，优先以 TinyVoca 格式加载
    if (ctx->tiny_voca_tts && (s_vits.empty() || s_vits == "model.onnx")) {
        bool ok = ctx->tiny_voca_tts->LoadModel(s_dir);
        if (ok) return JNI_TRUE;
    }

    if (!ctx->sherpa_tts) {
        ctx->sherpa_tts = std::make_shared<SherpaOnnxTtsEngine>();
    }
    std::string s_tok = tokens ? env->GetStringUTFChars(tokens, nullptr) : "";
    std::string s_lex = lexicon ? env->GetStringUTFChars(lexicon, nullptr) : "";
    std::string s_data = data_dir ? env->GetStringUTFChars(data_dir, nullptr) : "";

    bool success = ctx->sherpa_tts->LoadModel(s_dir, s_vits, s_tok, s_lex, s_data);
    if (success) {
        ctx->tts = ctx->sherpa_tts;
    }
    return success ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeLoadTinyVocaModel(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jstring model_dir
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx) return JNI_FALSE;
    if (!ctx->tiny_voca_tts) {
        ctx->tiny_voca_tts = std::make_shared<TinyVocaTtsEngine>();
    }
    std::string s_dir = model_dir ? env->GetStringUTFChars(model_dir, nullptr) : "";
    bool ok = ctx->tiny_voca_tts->LoadModel(s_dir);
    if (ok) {
        ctx->tts = ctx->tiny_voca_tts;
    }
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetTinyVocaVoice(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jstring voice_name
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (ctx && ctx->tiny_voca_tts && voice_name) {
        const char* v = env->GetStringUTFChars(voice_name, nullptr);
        if (v) {
            ctx->tiny_voca_tts->SetVoice(v);
            env->ReleaseStringUTFChars(voice_name, v);
        }
    }
}

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetTtsVoice(
    JNIEnv* env,
    jobject /*thiz*/,
    jlong handle,
    jint sid
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx) return;
    if (ctx->tiny_voca_tts) {
        const char* voices[] = {"F1", "M1", "F2", "F3"};
        int idx = (sid >= 0 && sid < 4) ? sid : 0;
        ctx->tiny_voca_tts->SetVoice(voices[idx]);
    }
    if (ctx->sherpa_tts) {
        ctx->sherpa_tts->SetSpeakerId(sid);
    }
}

JNIEXPORT void JNICALL
Java_com_ai_audioagent_nativebridge_AudioAgentNative_nativeSetTtsSpeed(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jlong handle,
    jfloat speed
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(handle);
    if (!ctx) return;
    if (ctx->tiny_voca_tts) {
        ctx->tiny_voca_tts->SetSpeed(speed);
    }
    if (ctx->sherpa_tts) {
        ctx->sherpa_tts->SetSpeed(speed);
    }
}

// -------------------------------------------------------------
// Standalone TinyVoca API for com.avatar.android.core.audio.TinyVocaNative
// -------------------------------------------------------------
static std::mutex g_standalone_tts_mtx;
static std::shared_ptr<TinyVocaTtsEngine> g_standalone_tts;

JNIEXPORT jboolean JNICALL
Java_com_avatar_android_core_audio_TinyVocaNative_nativeInit(
    JNIEnv* env,
    jclass /*clazz*/,
    jstring model_dir
) {
    std::lock_guard<std::mutex> lock(g_standalone_tts_mtx);
    if (!g_standalone_tts) {
        g_standalone_tts = std::make_shared<TinyVocaTtsEngine>();
    }
    std::string s_dir;
    if (model_dir) {
        const char* c_dir = env->GetStringUTFChars(model_dir, nullptr);
        if (c_dir) {
            s_dir = c_dir;
            env->ReleaseStringUTFChars(model_dir, c_dir);
        }
    }
    return g_standalone_tts->LoadModel(s_dir) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_avatar_android_core_audio_TinyVocaNative_nativeIsReady(
    JNIEnv* /*env*/,
    jclass /*clazz*/
) {
    std::lock_guard<std::mutex> lock(g_standalone_tts_mtx);
    return (g_standalone_tts && g_standalone_tts->IsModelLoaded()) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jfloatArray JNICALL
Java_com_avatar_android_core_audio_TinyVocaNative_nativeSynthesize(
    JNIEnv* env,
    jclass /*clazz*/,
    jstring text,
    jstring voice_name,
    jfloat speed
) {
    std::lock_guard<std::mutex> lock(g_standalone_tts_mtx);
    if (!g_standalone_tts || !g_standalone_tts->IsModelLoaded() || !text) {
        return nullptr;
    }

    const char* c_text = env->GetStringUTFChars(text, nullptr);
    if (!c_text) return nullptr;
    std::string s_text = c_text;
    env->ReleaseStringUTFChars(text, c_text);

    if (voice_name) {
        const char* c_v = env->GetStringUTFChars(voice_name, nullptr);
        if (c_v) {
            g_standalone_tts->SetVoice(c_v);
            env->ReleaseStringUTFChars(voice_name, c_v);
        }
    }
    if (speed > 0.1f) {
        g_standalone_tts->SetSpeed(speed);
    }

    std::vector<float> pcm_samples;
    bool ok = g_standalone_tts->Synthesize(s_text, pcm_samples);
    if (!ok || pcm_samples.empty()) {
        return nullptr;
    }

    jfloatArray result = env->NewFloatArray(static_cast<jsize>(pcm_samples.size()));
    if (result) {
        env->SetFloatArrayRegion(result, 0, static_cast<jsize>(pcm_samples.size()), pcm_samples.data());
    }
    return result;
}

JNIEXPORT void JNICALL
Java_com_avatar_android_core_audio_TinyVocaNative_nativeRelease(
    JNIEnv* /*env*/,
    jclass /*clazz*/
) {
    std::lock_guard<std::mutex> lock(g_standalone_tts_mtx);
    if (g_standalone_tts) {
        g_standalone_tts->UnloadModel();
        g_standalone_tts.reset();
    }
}

} // extern "C"
