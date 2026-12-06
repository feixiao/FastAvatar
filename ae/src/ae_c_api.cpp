#include "ae.h"
#include "Harness.hpp"
#include "AudioAgentPipeline.hpp"
#include "StreamingSentenceChunker.hpp"
#include "IntentArbiter.hpp"
#include "MnnLlmEngine.hpp"
#include "MockCloudLlmEngine.hpp"
#include "SherpaOnnxPerceptionEngine.hpp"
#include "platform/PosixFileSystem.hpp"
#include "platform/PosixHttpClient.hpp"
#include "CpuAffinity.hpp"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

using namespace avatar_harness;
using namespace audio_agent;

static char* DuplicateString(const std::string& str) {
    char* copy = static_cast<char*>(malloc(str.size() + 1));
    if (copy) {
        memcpy(copy, str.c_str(), str.size());
        copy[str.size()] = '\0';
    }
    return copy;
}

struct ae_engine_t {
    std::shared_ptr<Harness> harness;
    std::shared_ptr<AudioAgentPipeline> pipeline;
    ae_callbacks_t callbacks;
};

struct ae_chunker_t {
    std::unique_ptr<StreamingSentenceChunker> chunker;
    ae_sentence_cb on_sentence;
    ae_tool_cb on_tool;
    ae_action_cb on_action;
    void* user_data;
    void* action_user_data{nullptr};
};

// -------------------------------------------------------------
// 1. Unified Engine Lifecycle Implementation
// -------------------------------------------------------------

uint32_t ae_abi_version(void) {
    return 1;
}

ae_engine_t* ae_create(const ae_config_t* config, const ae_callbacks_t* callbacks) {
    auto* handle = new ae_engine_t();
    if (callbacks) {
        handle->callbacks = *callbacks;
    }

    std::string data_dir = (config && config->app_data_dir) ? config->app_data_dir : "";
    auto fs = std::make_shared<PosixFileSystem>(data_dir);
    auto http = std::make_shared<PosixHttpClient>();

    handle->harness = std::make_shared<Harness>(fs, http);
    handle->pipeline = handle->harness->GetPipeline();

    // 配置引擎内部观察者回调
    PipelineObserver obs;
    obs.on_state_changed = [handle](AgentState new_s, AgentState old_s) {
        if (handle->callbacks.on_state_changed) {
            handle->callbacks.on_state_changed(static_cast<ae_state_t>(new_s), static_cast<ae_state_t>(old_s), handle->callbacks.user_data);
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
    obs.on_action_command = [handle](const std::string& action_name, const std::string& direction, float distance) {
        if (handle->callbacks.on_action_command) {
            handle->callbacks.on_action_command(action_name.c_str(), direction.c_str(), distance, handle->callbacks.user_data);
        }
    };
    obs.on_action = [handle](const std::string& action_name, const std::string& /*raw_tag*/) {
        if (handle->callbacks.on_action_command) {
            handle->callbacks.on_action_command(action_name.c_str(), "", 0.0f, handle->callbacks.user_data);
        }
    };

    handle->harness->SetObserver(obs);

    HarnessConfig cfg;
    cfg.app_data_dir = data_dir;
    if (config) {
        if (config->system_prompt) cfg.system_prompt = config->system_prompt;
        if (config->cloud_gateway_url) cfg.cloud_config.endpoint_url = config->cloud_gateway_url;
        cfg.cloud_enabled = config->cloud_enabled;
        cfg.is_offline = config->is_offline;
    }

    handle->harness->Init(cfg);
    return handle;
}

bool ae_start(ae_engine_t* engine) {
    if (!engine || !engine->harness) return false;
    return engine->harness->Start();
}

void ae_stop(ae_engine_t* engine) {
    if (!engine || !engine->harness) return;
    engine->harness->Stop();
}

void ae_destroy(ae_engine_t* engine) {
    if (!engine) return;
    if (engine->harness) {
        engine->harness->Stop();
    }
    delete engine;
}

void ae_fail_cloud_turn(ae_engine_t* engine) {
    if (engine && engine->pipeline) {
        engine->pipeline->FailCloudTurn();
    }
}

// -------------------------------------------------------------
// 2. Query Submission & Barge-In
// -------------------------------------------------------------

void ae_submit_query(ae_engine_t* engine, const char* query) {
    if (!engine || !engine->harness || !query) return;
    engine->harness->SubmitQuery(query);
}

void ae_trigger_barge_in(ae_engine_t* engine) {
    if (!engine || !engine->harness) return;
    engine->harness->TriggerBargeIn();
}

ae_state_t ae_get_state(const ae_engine_t* engine) {
    if (!engine || !engine->pipeline) return AE_STATE_IDLE;
    return static_cast<ae_state_t>(engine->pipeline->GetState());
}

// -------------------------------------------------------------
// 3. Acoustic Audio IO Push/Pull
// -------------------------------------------------------------

size_t ae_push_mic_pcm(ae_engine_t* engine, const float* data, size_t count) {
    if (!engine || !engine->harness) return 0;
    return engine->harness->PushMicPcm(data, count);
}

size_t ae_pull_speaker_pcm(ae_engine_t* engine, float* dest, size_t count) {
    if (!engine || !engine->harness) return 0;
    return engine->harness->PullSpeakerPcm(dest, count);
}

size_t ae_speaker_available(const ae_engine_t* engine) {
    if (!engine || !engine->harness) return 0;
    return engine->harness->GetSpeakerAvailableSamples();
}

void ae_enable_hardware_audio(ae_engine_t* engine, bool enable) {
    if (!engine || !engine->pipeline) return;
    engine->pipeline->EnableHardwareAudio(enable);
}

// -------------------------------------------------------------
// 4. Memory Persistence
// -------------------------------------------------------------

bool ae_save_memory(ae_engine_t* engine) {
    if (!engine || !engine->harness) return false;
    return engine->harness->SaveMemory();
}

char* ae_get_all_facts_json(const ae_engine_t* engine) {
    if (!engine || !engine->harness) return DuplicateString("[]");
    auto store = engine->harness->GetMemoryStore();
    if (!store) return DuplicateString("[]");
    return DuplicateString(store->ToJson());
}

char* ae_get_memory_prompt(const ae_engine_t* engine) {
    if (!engine || !engine->harness) return DuplicateString("");
    auto store = engine->harness->GetMemoryStore();
    if (!store) return DuplicateString("");
    return DuplicateString(store->FormatMemoryPrompt());
}

// -------------------------------------------------------------
// 5. Intent Arbitration & Dispatch
// -------------------------------------------------------------

char* ae_arbitrate_intent(const char* query) {
    if (!query) return DuplicateString("{}");
    return DuplicateString(IntentArbiter::ResolveToolCall(query));
}

char* ae_dispatch_intent(const char* query) {
    if (!query) return DuplicateString(R"({"domain":"OPEN_ENDED","intent":"dialog.open_ended","matched":false})");
    return DuplicateString(IntentArbiter::ResolveDispatchJson(query));
}

char* ae_dispatch_intent_context(const char* query, const char* last_route, const char* last_domain) {
    if (!query) return DuplicateString(R"({"domain":"OPEN_ENDED","intent":"dialog.open_ended","matched":false})");
    return DuplicateString(IntentArbiter::ResolveDispatchJson(
        query,
        last_route ? last_route : "",
        last_domain ? last_domain : ""
    ));
}

void ae_free_string(char* str) {
    if (str) free(str);
}
char* ae_arbitrate_action(const char* query) {
    if (!query) return DuplicateString(R"({"action":"unknown","matched":false})");
    ActionCommand act = IntentArbiter::ArbitrateAction(query);
    if (act.type == ActionType::UNKNOWN) {
        return DuplicateString(R"({"action":"unknown","matched":false})");
    }
    std::string json = R"({"action":")" + std::string(act.action_name) +
                       R"(","direction":")" + std::string(act.motion.direction) +
                       R"(","distance":)" + std::to_string(act.motion.distance) +
                       R"(,"confidence":)" + std::to_string(act.confidence) +
                       R"(,"matched":true})";
    return DuplicateString(json);
}

char* ae_get_device_affinity_info(void) {
    auto big = audio_agent::DetectTopPerformanceCores(4);
    auto little = audio_agent::DetectEfficiencyCores(2);
    std::string s = R"({"big_cores":[)";
    for (size_t i = 0; i < big.size(); ++i) {
        s += std::to_string(big[i]);
        if (i + 1 < big.size()) s += ",";
    }
    s += R"(],"little_cores":[)";
    for (size_t i = 0; i < little.size(); ++i) {
        s += std::to_string(little[i]);
        if (i + 1 < little.size()) s += ",";
    }
    s += "]}";
    return DuplicateString(s);
}

// -------------------------------------------------------------
// 6. Streaming Sentence Chunker
// -------------------------------------------------------------

ae_chunker_t* ae_chunker_create(ae_sentence_cb on_sentence, ae_tool_cb on_tool, void* user_data) {
    auto* handle = new ae_chunker_t();
    handle->on_sentence = on_sentence;
    handle->on_tool = on_tool;
    handle->user_data = user_data;

    SentenceChunkerCallbacks cbs;
    cbs.on_sentence_ready = [handle](const std::string& s) {
        if (handle->on_sentence) {
            handle->on_sentence(s.c_str(), handle->user_data);
        }
    };
    cbs.on_tool_call = [handle](const std::string& tool) {
        if (handle->on_tool) {
            handle->on_tool(tool.c_str(), handle->user_data);
        }
    };
    cbs.on_action_command = [handle](const std::string& action_name, const std::string& direction, float distance) {
        if (handle->on_action) {
            void* u = handle->action_user_data ? handle->action_user_data : handle->user_data;
            handle->on_action(action_name.c_str(), direction.c_str(), distance, u);
        }
    };
    cbs.on_action = [handle](const std::string& action_name, const std::string& /*raw_tag*/) {
        if (handle->on_action) {
            void* u = handle->action_user_data ? handle->action_user_data : handle->user_data;
            handle->on_action(action_name.c_str(), "", 0.0f, u);
        }
    };

    handle->chunker = std::make_unique<StreamingSentenceChunker>(std::move(cbs));
    return handle;
}

void ae_chunker_push(ae_chunker_t* chunker, const char* token, size_t len) {
    if (!chunker || !chunker->chunker || !token) return;
    chunker->chunker->Push(std::string(token, len));
}

void ae_chunker_flush(ae_chunker_t* chunker) {
    if (!chunker || !chunker->chunker) return;
    chunker->chunker->Flush();
}

void ae_chunker_reset(ae_chunker_t* chunker) {
    if (!chunker || !chunker->chunker) return;
    chunker->chunker->Reset();
}

void ae_chunker_destroy(ae_chunker_t* chunker) {
    if (!chunker) return;
    delete chunker;
}

void ae_chunker_set_action_cb(ae_chunker_t* chunker, ae_action_cb on_action, void* user_data) {
    if (!chunker) return;
    chunker->on_action = on_action;
    chunker->action_user_data = user_data;
}

// -------------------------------------------------------------
// 7. Dynamic Skill Engine
// -------------------------------------------------------------

size_t ae_load_skills(ae_engine_t* engine, const char* skills_dir) {
    if (!engine || !engine->harness || !skills_dir) return 0;
    auto registry = engine->harness->GetSkillRegistry();
    if (!registry) return 0;
    size_t count = registry->DiscoverAndLoad(skills_dir);
    if (engine->pipeline) {
        registry->SyncToPersonaManager(engine->pipeline->GetPersonaManager());
    }
    return count;
}

size_t ae_get_skill_count(const ae_engine_t* engine) {
    if (!engine || !engine->harness) return 0;
    auto registry = engine->harness->GetSkillRegistry();
    return registry ? registry->GetSkillCount() : 0;
}

bool ae_set_active_skill(ae_engine_t* engine, const char* skill_id) {
    if (!engine || !engine->pipeline || !skill_id) return false;
    return engine->pipeline->SetPersona(skill_id);
}

size_t ae_reload_skills(ae_engine_t* engine) {
    if (!engine || !engine->harness) return 0;
    auto registry = engine->harness->GetSkillRegistry();
    if (!registry) return 0;
    size_t count = registry->Reload();
    if (engine->pipeline) {
        registry->SyncToPersonaManager(engine->pipeline->GetPersonaManager());
    }
    return count;
}

// -------------------------------------------------------------
// 8. Character & Soul Engine
// -------------------------------------------------------------

size_t ae_load_characters(ae_engine_t* engine, const char* characters_dir) {
    if (!engine || !engine->harness || !characters_dir) return 0;
    auto registry = engine->harness->GetCharacterRegistry();
    if (!registry) return 0;
    size_t count = registry->DiscoverAndLoad(characters_dir);
    if (engine->pipeline) {
        registry->SyncToPersonaManager(engine->pipeline->GetPersonaManager());
    }
    return count;
}

size_t ae_get_character_count(const ae_engine_t* engine) {
    if (!engine || !engine->harness) return 0;
    auto registry = engine->harness->GetCharacterRegistry();
    return registry ? registry->GetCharacterCount() : 0;
}

bool ae_set_active_character(ae_engine_t* engine, const char* character_id) {
    if (!engine || !engine->pipeline || !character_id) return false;
    return engine->pipeline->SetPersona(character_id);
}

size_t ae_reload_characters(ae_engine_t* engine) {
    if (!engine || !engine->harness) return 0;
    auto registry = engine->harness->GetCharacterRegistry();
    if (!registry) return 0;
    size_t count = registry->Reload();
    if (engine->pipeline) {
        registry->SyncToPersonaManager(engine->pipeline->GetPersonaManager());
    }
    return count;
}

char* ae_assemble_prompt(ae_engine_t* engine, const char* query, bool is_edge_slm) {
    if (!engine || !engine->harness || !query) return DuplicateString("");
    return DuplicateString(engine->harness->AssembleCombinedPrompt(query, is_edge_slm));
}

// =============================================================
// Backward Compatibility Implementation
// =============================================================

audio_agent_pipeline_t* audio_agent_pipeline_create(const char* system_prompt, const audio_agent_callbacks_t* callbacks) {
    ae_config_t cfg{};
    cfg.system_prompt = system_prompt;
    ae_callbacks_t ae_cbs{};
    if (callbacks) {
        ae_cbs.on_state_changed = callbacks->on_state_changed;
        ae_cbs.on_sentence = callbacks->on_tts_sentence;
        ae_cbs.on_tool_call = callbacks->on_tool_call;
        ae_cbs.on_barge_in = callbacks->on_barge_in;
        ae_cbs.on_persona_switched = callbacks->on_persona_switched;
        ae_cbs.on_action_command = callbacks->on_action_command;
        ae_cbs.user_data = callbacks->user_data;
    }
    return ae_create(&cfg, &ae_cbs);
}

bool audio_agent_pipeline_start(audio_agent_pipeline_t* handle) { return ae_start(handle); }
void audio_agent_pipeline_stop(audio_agent_pipeline_t* handle) { ae_stop(handle); }
void audio_agent_pipeline_destroy(audio_agent_pipeline_t* handle) { ae_destroy(handle); }
void audio_agent_pipeline_submit_query(audio_agent_pipeline_t* handle, const char* query) { ae_submit_query(handle, query); }
void audio_agent_pipeline_trigger_barge_in(audio_agent_pipeline_t* handle) { ae_trigger_barge_in(handle); }
audio_agent_state_t audio_agent_pipeline_get_state(const audio_agent_pipeline_t* handle) { return ae_get_state(handle); }
size_t audio_agent_pipeline_push_mic_pcm(audio_agent_pipeline_t* handle, const float* data, size_t count) { return ae_push_mic_pcm(handle, data, count); }
size_t audio_agent_pipeline_pull_speaker_pcm(audio_agent_pipeline_t* handle, float* dest, size_t count) { return ae_pull_speaker_pcm(handle, dest, count); }
size_t audio_agent_pipeline_speaker_available(const audio_agent_pipeline_t* handle) { return ae_speaker_available(handle); }
void audio_agent_pipeline_enable_hardware_audio(audio_agent_pipeline_t* handle, bool enable) { ae_enable_hardware_audio(handle, enable); }

void audio_agent_pipeline_start_cloud_turn(audio_agent_pipeline_t* handle, const char* query) {
    if (handle && handle->pipeline && query) {
        handle->pipeline->StartCloudTurn(query);
    }
}
void audio_agent_pipeline_push_cloud_token(audio_agent_pipeline_t* handle, const char* token, size_t len) {
    if (handle && handle->pipeline && token) {
        handle->pipeline->PushCloudToken(std::string(token, len));
    }
}
void audio_agent_pipeline_finish_cloud_turn(audio_agent_pipeline_t* handle) {
    if (handle && handle->pipeline) {
        handle->pipeline->FinishCloudTurn();
    }
}
void audio_agent_pipeline_abort_cloud_turn(audio_agent_pipeline_t* handle) {
    if (handle && handle->pipeline) {
        handle->pipeline->AbortCloudTurn();
    }
}
void audio_agent_pipeline_fail_cloud_turn(audio_agent_pipeline_t* handle) {
    ae_fail_cloud_turn(handle);
}

bool audio_agent_pipeline_set_persona(audio_agent_pipeline_t* handle, const char* persona_id) {
    if (!handle || !handle->pipeline || !persona_id) return false;
    return handle->pipeline->SetPersona(persona_id);
}
char* audio_agent_pipeline_get_persona(const audio_agent_pipeline_t* handle) {
    if (!handle || !handle->pipeline) return DuplicateString("companion");
    return DuplicateString(handle->pipeline->GetCurrentPersonaId());
}
char* audio_agent_pipeline_get_persona_name(const audio_agent_pipeline_t* handle) {
    if (!handle || !handle->pipeline) return DuplicateString("贴心闺蜜");
    return DuplicateString(handle->pipeline->GetCurrentPersonaName());
}
char* audio_agent_pipeline_get_time_greeting(void) {
    return DuplicateString(CompanionPersonaManager::GetTimeOfDayContext());
}

char* audio_agent_arbitrate_intent(const char* query) { return ae_arbitrate_intent(query); }
char* audio_agent_dispatch_intent(const char* query) { return ae_dispatch_intent(query); }
char* audio_agent_dispatch_intent_context(const char* query, const char* last_route, const char* last_domain) {
    return ae_dispatch_intent_context(query, last_route, last_domain);
}
void audio_agent_free_string(char* str) { ae_free_string(str); }

audio_agent_chunker_t* audio_agent_chunker_create(ae_sentence_cb on_sentence, ae_tool_cb on_tool, void* user_data) {
    return ae_chunker_create(on_sentence, on_tool, user_data);
}
void audio_agent_chunker_push(audio_agent_chunker_t* chunker, const char* token, size_t len) {
    ae_chunker_push(chunker, token, len);
}
void audio_agent_chunker_flush(audio_agent_chunker_t* chunker) { ae_chunker_flush(chunker); }
void audio_agent_chunker_reset(audio_agent_chunker_t* chunker) { ae_chunker_reset(chunker); }
void audio_agent_chunker_destroy(audio_agent_chunker_t* chunker) { ae_chunker_destroy(chunker); }

// Harness 旧符号兼容
harness_t* harness_create(const char* app_data_dir, const char* cloud_gateway_url, const char* system_prompt, const harness_callbacks_t* callbacks) {
    ae_config_t cfg{};
    cfg.app_data_dir = app_data_dir;
    cfg.cloud_gateway_url = cloud_gateway_url;
    cfg.system_prompt = system_prompt;
    return ae_create(&cfg, callbacks);
}
bool harness_start(harness_t* handle) { return ae_start(handle); }
void harness_stop(harness_t* handle) { ae_stop(handle); }
void harness_destroy(harness_t* handle) { ae_destroy(handle); }
void harness_submit_query(harness_t* handle, const char* query) { ae_submit_query(handle, query); }
void harness_trigger_barge_in(harness_t* handle) { ae_trigger_barge_in(handle); }
size_t harness_push_mic_pcm(harness_t* handle, const float* data, size_t count) { return ae_push_mic_pcm(handle, data, count); }
size_t harness_pull_speaker_pcm(harness_t* handle, float* dest, size_t count) { return ae_pull_speaker_pcm(handle, dest, count); }
size_t harness_speaker_available(const harness_t* handle) { return ae_speaker_available(handle); }
bool harness_save_memory(harness_t* handle) { return ae_save_memory(handle); }
char* harness_get_all_facts_json(const harness_t* handle) { return ae_get_all_facts_json(handle); }
char* harness_get_memory_prompt(const harness_t* handle) { return ae_get_memory_prompt(handle); }
size_t harness_load_skills(harness_t* handle, const char* skills_dir) { return ae_load_skills(handle, skills_dir); }
size_t harness_get_skill_count(const harness_t* handle) { return ae_get_skill_count(handle); }
bool harness_set_active_skill(harness_t* handle, const char* skill_id) { return ae_set_active_skill(handle, skill_id); }
size_t harness_reload_skills(harness_t* handle) { return ae_reload_skills(handle); }
size_t harness_load_characters(harness_t* handle, const char* characters_dir) { return ae_load_characters(handle, characters_dir); }
size_t harness_get_character_count(const harness_t* handle) { return ae_get_character_count(handle); }
bool harness_set_active_character(harness_t* handle, const char* character_id) { return ae_set_active_character(handle, character_id); }
size_t harness_reload_characters(harness_t* handle) { return ae_reload_characters(handle); }
char* harness_assemble_prompt(harness_t* handle, const char* query, bool is_edge_slm) { return ae_assemble_prompt(handle, query, is_edge_slm); }
void harness_free_string(char* str) { ae_free_string(str); }
