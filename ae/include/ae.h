#ifndef AE_H
#define AE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
  #ifdef AE_BUILD_SHARED
    #define AE_API __declspec(dllexport)
  #else
    #define AE_API __declspec(dllimport)
  #endif
#else
  #define AE_API __attribute__((visibility("default")))
#endif

/**
 * @brief 状态机枚举
 */
typedef enum {
    AE_STATE_IDLE = 0,
    AE_STATE_LISTENING = 1,
    AE_STATE_THINKING = 2,
    AE_STATE_SPEAKING = 3
} ae_state_t;

/**
 * @brief 统一引擎启动配置
 */
typedef struct {
    const char* app_data_dir;         ///< 持久化数据目录路径 (~/.avatar/ 或 Android filesDir)
    const char* cloud_gateway_url;    ///< 云端慢环多轮流式网关地址
    const char* system_prompt;        ///< 伴侣核心系统提示词
    bool cloud_enabled;               ///< 是否允许云端大模型流式推理 (慢环)
    bool is_offline;                  ///< 是否强制纯端侧离线运行
} ae_config_t;

// 不透明句柄
typedef struct ae_engine_t ae_engine_t;
typedef struct ae_chunker_t ae_chunker_t;

// 回调函数契约
typedef void (*ae_state_cb)(ae_state_t new_state, ae_state_t old_state, void* user_data);
typedef void (*ae_sentence_cb)(const char* sentence, void* user_data);
typedef void (*ae_tool_cb)(const char* tool_json, void* user_data);
typedef void (*ae_barge_in_cb)(const char* spoken_so_far, void* user_data);
typedef void (*ae_persona_cb)(const char* persona_id, const char* persona_name, void* user_data);
typedef void (*ae_action_cb)(const char* action_name, const char* direction, float distance, void* user_data);

typedef struct {
    ae_state_cb on_state_changed;
    ae_sentence_cb on_sentence;
    ae_tool_cb on_tool_call;
    ae_barge_in_cb on_barge_in;
    ae_persona_cb on_persona_switched;
    ae_action_cb on_action_command;
    void* user_data;
} ae_callbacks_t;

// -------------------------------------------------------------
// 1. 统一 AI Audio Engine 生命周期管理
// -------------------------------------------------------------
AE_API uint32_t ae_abi_version(void);
AE_API ae_engine_t* ae_create(const ae_config_t* config, const ae_callbacks_t* callbacks);
AE_API bool ae_start(ae_engine_t* engine);
AE_API void ae_stop(ae_engine_t* engine);
AE_API void ae_destroy(ae_engine_t* engine);

// -------------------------------------------------------------
// 2. 意图调度、多轮对话与全双工打断 (Barge-in)
// -------------------------------------------------------------
AE_API void ae_submit_query(ae_engine_t* engine, const char* query);
AE_API void ae_trigger_barge_in(ae_engine_t* engine);
AE_API ae_state_t ae_get_state(const ae_engine_t* engine);
AE_API void ae_fail_cloud_turn(ae_engine_t* engine);

// -------------------------------------------------------------
// 3. 声学 PCM 音频流推拉 (16kHz 采音，24kHz 放音)
// -------------------------------------------------------------
AE_API size_t ae_push_mic_pcm(ae_engine_t* engine, const float* data, size_t count);
AE_API size_t ae_pull_speaker_pcm(ae_engine_t* engine, float* dest, size_t count);
AE_API size_t ae_speaker_available(const ae_engine_t* engine);
AE_API void ae_enable_hardware_audio(ae_engine_t* engine, bool enable);

// -------------------------------------------------------------
// 4. 统一长期记忆与画像持久化管理
// -------------------------------------------------------------
AE_API bool ae_save_memory(ae_engine_t* engine);
AE_API char* ae_get_all_facts_json(const ae_engine_t* engine);
AE_API char* ae_get_memory_prompt(const ae_engine_t* engine);

// -------------------------------------------------------------
// 5. 零幻觉结构化意图仲裁与分流决策
// -------------------------------------------------------------
AE_API char* ae_arbitrate_intent(const char* query);
AE_API char* ae_dispatch_intent(const char* query);
AE_API char* ae_dispatch_intent_context(const char* query, const char* last_route, const char* last_domain);
AE_API void ae_free_string(char* str);
AE_API char* ae_arbitrate_action(const char* query);
AE_API char* ae_get_device_affinity_info(void);

// -------------------------------------------------------------
// 6. 流式微切句断句器组件
// -------------------------------------------------------------
AE_API ae_chunker_t* ae_chunker_create(ae_sentence_cb on_sentence, ae_tool_cb on_tool, void* user_data);
AE_API void ae_chunker_push(ae_chunker_t* chunker, const char* token, size_t len);
AE_API void ae_chunker_flush(ae_chunker_t* chunker);
AE_API void ae_chunker_reset(ae_chunker_t* chunker);
AE_API void ae_chunker_destroy(ae_chunker_t* chunker);
AE_API void ae_chunker_set_action_cb(ae_chunker_t* chunker, ae_action_cb on_action, void* user_data);

// -------------------------------------------------------------
// 7. 外部动态技能包扩展与管理 (Skill Engine)
// -------------------------------------------------------------
AE_API size_t ae_load_skills(ae_engine_t* engine, const char* skills_dir);
AE_API size_t ae_get_skill_count(const ae_engine_t* engine);
AE_API bool ae_set_active_skill(ae_engine_t* engine, const char* skill_id);
AE_API size_t ae_reload_skills(ae_engine_t* engine);

// -------------------------------------------------------------
// 8. 角色灵魂中枢与动态扩展管理 (Character & Soul Engine)
// -------------------------------------------------------------
AE_API size_t ae_load_characters(ae_engine_t* engine, const char* characters_dir);
AE_API size_t ae_get_character_count(const ae_engine_t* engine);
AE_API bool ae_set_active_character(ae_engine_t* engine, const char* character_id);
AE_API size_t ae_reload_characters(ae_engine_t* engine);
AE_API char* ae_assemble_prompt(ae_engine_t* engine, const char* query, bool is_edge_slm);

// =============================================================
// 向后兼容符号定义 (Backward Compatibility Aliases)
// =============================================================

typedef ae_engine_t audio_agent_pipeline_t;
typedef ae_chunker_t audio_agent_chunker_t;
typedef ae_state_t audio_agent_state_t;
#define AUDIO_AGENT_STATE_IDLE AE_STATE_IDLE
#define AUDIO_AGENT_STATE_LISTENING AE_STATE_LISTENING
#define AUDIO_AGENT_STATE_THINKING AE_STATE_THINKING
#define AUDIO_AGENT_STATE_SPEAKING AE_STATE_SPEAKING

typedef ae_sentence_cb audio_agent_sentence_cb;
typedef ae_tool_cb audio_agent_tool_cb;
typedef ae_state_cb audio_agent_state_cb;
typedef ae_barge_in_cb audio_agent_barge_in_cb;
typedef ae_persona_cb audio_agent_persona_cb;
typedef ae_action_cb audio_agent_action_cb;

typedef struct {
    ae_state_cb on_state_changed;
    ae_sentence_cb on_tts_sentence;
    ae_tool_cb on_tool_call;
    ae_barge_in_cb on_barge_in;
    ae_persona_cb on_persona_switched;
    ae_action_cb on_action_command;
    void* user_data;
} audio_agent_callbacks_t;

AE_API audio_agent_pipeline_t* audio_agent_pipeline_create(const char* system_prompt, const audio_agent_callbacks_t* callbacks);
AE_API bool audio_agent_pipeline_start(audio_agent_pipeline_t* handle);
AE_API void audio_agent_pipeline_stop(audio_agent_pipeline_t* handle);
AE_API void audio_agent_pipeline_destroy(audio_agent_pipeline_t* handle);
AE_API void audio_agent_pipeline_submit_query(audio_agent_pipeline_t* handle, const char* query);
AE_API void audio_agent_pipeline_trigger_barge_in(audio_agent_pipeline_t* handle);
AE_API audio_agent_state_t audio_agent_pipeline_get_state(const audio_agent_pipeline_t* handle);
AE_API size_t audio_agent_pipeline_push_mic_pcm(audio_agent_pipeline_t* handle, const float* data, size_t count);
AE_API size_t audio_agent_pipeline_pull_speaker_pcm(audio_agent_pipeline_t* handle, float* dest, size_t count);
AE_API size_t audio_agent_pipeline_speaker_available(const audio_agent_pipeline_t* handle);
AE_API void audio_agent_pipeline_enable_hardware_audio(audio_agent_pipeline_t* handle, bool enable);
AE_API void audio_agent_pipeline_start_cloud_turn(audio_agent_pipeline_t* handle, const char* query);
AE_API void audio_agent_pipeline_push_cloud_token(audio_agent_pipeline_t* handle, const char* token, size_t len);
AE_API void audio_agent_pipeline_finish_cloud_turn(audio_agent_pipeline_t* handle);
AE_API void audio_agent_pipeline_abort_cloud_turn(audio_agent_pipeline_t* handle);
AE_API void audio_agent_pipeline_fail_cloud_turn(audio_agent_pipeline_t* handle);
AE_API bool audio_agent_pipeline_set_persona(audio_agent_pipeline_t* handle, const char* persona_id);
AE_API char* audio_agent_pipeline_get_persona(const audio_agent_pipeline_t* handle);
AE_API char* audio_agent_pipeline_get_persona_name(const audio_agent_pipeline_t* handle);
AE_API char* audio_agent_pipeline_get_time_greeting(void);

AE_API char* audio_agent_arbitrate_intent(const char* query);
AE_API char* audio_agent_dispatch_intent(const char* query);
AE_API char* audio_agent_dispatch_intent_context(const char* query, const char* last_route, const char* last_domain);
AE_API void audio_agent_free_string(char* str);

AE_API audio_agent_chunker_t* audio_agent_chunker_create(ae_sentence_cb on_sentence, ae_tool_cb on_tool, void* user_data);
AE_API void audio_agent_chunker_push(audio_agent_chunker_t* chunker, const char* token, size_t len);
AE_API void audio_agent_chunker_flush(audio_agent_chunker_t* chunker);
AE_API void audio_agent_chunker_reset(audio_agent_chunker_t* chunker);
AE_API void audio_agent_chunker_destroy(audio_agent_chunker_t* chunker);

// Harness 旧符号兼容
typedef ae_engine_t harness_t;
typedef ae_callbacks_t harness_callbacks_t;
AE_API harness_t* harness_create(const char* app_data_dir, const char* cloud_gateway_url, const char* system_prompt, const harness_callbacks_t* callbacks);
AE_API bool harness_start(harness_t* handle);
AE_API void harness_stop(harness_t* handle);
AE_API void harness_destroy(harness_t* handle);
AE_API void harness_submit_query(harness_t* handle, const char* query);
AE_API void harness_trigger_barge_in(harness_t* handle);
AE_API size_t harness_push_mic_pcm(harness_t* handle, const float* data, size_t count);
AE_API size_t harness_pull_speaker_pcm(harness_t* handle, float* dest, size_t count);
AE_API size_t harness_speaker_available(const harness_t* handle);
AE_API bool harness_save_memory(harness_t* handle);
AE_API char* harness_get_all_facts_json(const harness_t* handle);
AE_API char* harness_get_memory_prompt(const harness_t* handle);
AE_API size_t harness_load_skills(harness_t* handle, const char* skills_dir);
AE_API size_t harness_get_skill_count(const harness_t* handle);
AE_API bool harness_set_active_skill(harness_t* handle, const char* skill_id);
AE_API size_t harness_reload_skills(harness_t* handle);
AE_API size_t harness_load_characters(harness_t* handle, const char* characters_dir);
AE_API size_t harness_get_character_count(const harness_t* handle);
AE_API bool harness_set_active_character(harness_t* handle, const char* character_id);
AE_API size_t harness_reload_characters(harness_t* handle);
AE_API char* harness_assemble_prompt(harness_t* handle, const char* query, bool is_edge_slm);
AE_API void harness_free_string(char* str);

#ifdef __cplusplus
}
#endif

#endif // AE_H
