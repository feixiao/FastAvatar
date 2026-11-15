#ifndef HARNESS_C_API_H
#define HARNESS_C_API_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
  #ifdef HARNESS_BUILD_SHARED
    #define HARNESS_API __declspec(dllexport)
  #else
    #define HARNESS_API __declspec(dllimport)
  #endif
#else
  #define HARNESS_API __attribute__((visibility("default")))
#endif

typedef struct harness_t harness_t;

typedef void (*harness_state_cb)(int new_state, int old_state, void* user_data);
typedef void (*harness_sentence_cb)(const char* sentence, void* user_data);
typedef void (*harness_tool_cb)(const char* tool_json, void* user_data);
typedef void (*harness_barge_in_cb)(const char* spoken_so_far, void* user_data);
typedef void (*harness_persona_cb)(const char* persona_id, const char* persona_name, void* user_data);

typedef struct {
    harness_state_cb on_state_changed;
    harness_sentence_cb on_sentence;
    harness_tool_cb on_tool_call;
    harness_barge_in_cb on_barge_in;
    harness_persona_cb on_persona_switched;
    void* user_data;
} harness_callbacks_t;

HARNESS_API harness_t* harness_create(
    const char* app_data_dir,
    const char* cloud_gateway_url,
    const char* system_prompt,
    const harness_callbacks_t* callbacks
);

HARNESS_API bool harness_start(harness_t* handle);
HARNESS_API void harness_stop(harness_t* handle);
HARNESS_API void harness_destroy(harness_t* handle);

HARNESS_API void harness_submit_query(harness_t* handle, const char* query);
HARNESS_API void harness_trigger_barge_in(harness_t* handle);

HARNESS_API size_t harness_push_mic_pcm(harness_t* handle, const float* data, size_t count);
HARNESS_API size_t harness_pull_speaker_pcm(harness_t* handle, float* dest, size_t count);
HARNESS_API size_t harness_speaker_available(const harness_t* handle);

HARNESS_API bool harness_save_memory(harness_t* handle);
HARNESS_API char* harness_get_all_facts_json(const harness_t* handle);
HARNESS_API char* harness_get_memory_prompt(const harness_t* handle);
HARNESS_API void harness_free_string(char* str);

#ifdef __cplusplus
}
#endif

#endif // HARNESS_C_API_H
