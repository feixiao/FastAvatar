#include "harness_c_api.h"
#include "Harness.hpp"
#include "platform/PosixFileSystem.hpp"
#include "platform/MockHttpClient.hpp"

#include <cstdlib>
#include <cstring>
#include <memory>

using namespace avatar_harness;

struct harness_t {
    std::shared_ptr<Harness> harness;
    harness_callbacks_t callbacks;
};

static char* DuplicateString(const std::string& str) {
    char* copy = static_cast<char*>(malloc(str.size() + 1));
    if (copy) {
        memcpy(copy, str.c_str(), str.size());
        copy[str.size()] = '\0';
    }
    return copy;
}

harness_t* harness_create(
    const char* app_data_dir,
    const char* cloud_gateway_url,
    const char* system_prompt,
    const harness_callbacks_t* callbacks
) {
    auto* handle = new harness_t();
    if (callbacks) {
        handle->callbacks = *callbacks;
    }

    std::string data_dir = app_data_dir ? app_data_dir : "";
    auto fs = std::make_shared<PosixFileSystem>(data_dir);
    auto http = std::make_shared<MockHttpClient>();

    handle->harness = std::make_shared<Harness>(fs, http);

    audio_agent::PipelineObserver obs;
    obs.on_state_changed = [handle](audio_agent::AgentState new_s, audio_agent::AgentState old_s) {
        if (handle->callbacks.on_state_changed) {
            handle->callbacks.on_state_changed(static_cast<int>(new_s), static_cast<int>(old_s), handle->callbacks.user_data);
        }
    };
    obs.on_tts_sentence_start = [handle](const std::string& sentence) {
        if (handle->callbacks.on_sentence) {
            handle->callbacks.on_sentence(sentence.c_str(), handle->callbacks.user_data);
        }
    };
    obs.on_tool_call = [handle](const std::string& tool_json) {
        if (handle->callbacks.on_tool_call) {
            handle->callbacks.on_tool_call(tool_json.c_str(), handle->callbacks.user_data);
        }
    };
    obs.on_barge_in = [handle](const std::string& spoken_so_far) {
        if (handle->callbacks.on_barge_in) {
            handle->callbacks.on_barge_in(spoken_so_far.c_str(), handle->callbacks.user_data);
        }
    };
    obs.on_persona_switched = [handle](const std::string& id, const std::string& name) {
        if (handle->callbacks.on_persona_switched) {
            handle->callbacks.on_persona_switched(id.c_str(), name.c_str(), handle->callbacks.user_data);
        }
    };

    handle->harness->SetObserver(obs);

    HarnessConfig cfg;
    cfg.app_data_dir = data_dir;
    if (system_prompt) cfg.system_prompt = system_prompt;
    if (cloud_gateway_url) cfg.cloud_config.endpoint_url = cloud_gateway_url;

    handle->harness->Init(cfg);
    return handle;
}

bool harness_start(harness_t* handle) {
    if (!handle || !handle->harness) return false;
    return handle->harness->Start();
}

void harness_stop(harness_t* handle) {
    if (!handle || !handle->harness) return;
    handle->harness->Stop();
}

void harness_destroy(harness_t* handle) {
    if (!handle) return;
    if (handle->harness) {
        handle->harness->Stop();
    }
    delete handle;
}

void harness_submit_query(harness_t* handle, const char* query) {
    if (!handle || !handle->harness || !query) return;
    handle->harness->SubmitQuery(query);
}

void harness_trigger_barge_in(harness_t* handle) {
    if (!handle || !handle->harness) return;
    handle->harness->TriggerBargeIn();
}

size_t harness_push_mic_pcm(harness_t* handle, const float* data, size_t count) {
    if (!handle || !handle->harness) return 0;
    return handle->harness->PushMicPcm(data, count);
}

size_t harness_pull_speaker_pcm(harness_t* handle, float* dest, size_t count) {
    if (!handle || !handle->harness) return 0;
    return handle->harness->PullSpeakerPcm(dest, count);
}

size_t harness_speaker_available(const harness_t* handle) {
    if (!handle || !handle->harness) return 0;
    return handle->harness->GetSpeakerAvailableSamples();
}

bool harness_save_memory(harness_t* handle) {
    if (!handle || !handle->harness) return false;
    return handle->harness->SaveMemory();
}

char* harness_get_all_facts_json(const harness_t* handle) {
    if (!handle || !handle->harness) return DuplicateString("[]");
    auto store = handle->harness->GetMemoryStore();
    if (!store) return DuplicateString("[]");
    return DuplicateString(store->ToJson());
}

char* harness_get_memory_prompt(const harness_t* handle) {
    if (!handle || !handle->harness) return DuplicateString("");
    auto store = handle->harness->GetMemoryStore();
    if (!store) return DuplicateString("");
    return DuplicateString(store->FormatMemoryPrompt());
}

void harness_free_string(char* str) {
    if (str) free(str);
}
