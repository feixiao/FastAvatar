#pragma once

#include "LockFreeRingBuffer.hpp"
#include "EngineInterfaces.hpp"
#include "StreamingSentenceChunker.hpp"
#include "WatchdogAndRepetition.hpp"
#include "ThreeTierMemory.hpp"
#include "FullDuplexAudioIO.hpp"
#include "CpuAffinity.hpp"
#include "IntentArbiter.hpp"
#include "CompanionPersona.hpp"

#include <atomic>
#include <string>
#include <vector>
#include <queue>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <memory>
#include <functional>

namespace audio_agent {

/**
 * Pipeline Event Observers for UI / JNI
 */
struct PipelineObserver {
    std::function<void(AgentState new_state, AgentState old_state)> on_state_changed;
    std::function<void(const std::string& partial_text)> on_asr_partial;
    std::function<void(const std::string& final_text)> on_asr_final;
    std::function<void(const std::string& sentence)> on_tts_sentence_start;
    std::function<void(const std::string& tool_json)> on_tool_call;
    std::function<void(const std::string& spoken_interrupted)> on_barge_in;
    std::function<void(const std::string& fallback_reason)> on_watchdog_fallback;
    std::function<void(const LlmStats& stats)> on_llm_stats;
    std::function<void(const std::string& persona_id, const std::string& persona_name)> on_persona_switched;
    std::function<void(const std::string& user_query, const std::string& assistant_response, bool was_interrupted)> on_turn_completed;
    // affect_start: perceived at turn start (query dequeued / cloud turn started); affect_end: at completion or barge-in.
    std::function<void(const std::string& user_query, const std::string& assistant_response, bool was_interrupted, const AffectiveState& affect_start, const AffectiveState& affect_end)> on_turn_completed_affective;
    std::function<void(const std::string& action_name, const std::string& raw_tag)> on_action;
    std::function<void(const std::string& action_name, const std::string& direction, float distance)> on_action_command;
    std::function<void(const std::string& keyword)> on_wake_word_detected;
    std::function<void(const AcousticLatencyMetrics& metrics)> on_latency_metrics;
};

/**
 * AudioAgentPipeline:
 * Complete ISO C++17 Full-Duplex Audio Agent Orchestration Engine.
 * Implements:
 * - Thread pinning: Perception on Little Cores; Cognition & Expression on Big Cores.
 * - Hardware DSP VoiceCommunication AEC audio IO with lock-free SPSC buffers.
 * - FSM transitions: IDLE <-> LISTENING <-> THINKING <-> SPEAKING.
 * - Barge-in interrupt in under 5ms (atomic abort, ring buffer clear, TTS queue purge).
 * - KV Cache rollback matching actually heard speech.
 * - 3s TTFT Watchdog and 12-byte N-gram repetition loop breaker.
 * - Three-tier conversation memory.
 */
class AudioAgentPipeline {
public:
    AudioAgentPipeline(
        std::shared_ptr<ISpeechPerceptionEngine> perception_engine,
        std::shared_ptr<ILlmEngine> llm_engine,
        std::shared_ptr<ISpeechSynthesisEngine> tts_engine,
        PipelineObserver observer = {},
        std::string system_prompt = ""
    );

    ~AudioAgentPipeline();

    // Start all pipeline threads and audio IO streams
    bool Start();

    // Stop all pipeline threads and audio IO streams
    void Stop();

    // Temporarily pause audio IO streams (e.g. to release microphone for system SpeechRecognizer)
    void PauseAudioIO();

    // Resume audio IO streams
    bool ResumeAudioIO();

    // Trigger Barge-in interrupt (called by VAD thread or manual button)
    void TriggerBargeIn();

    // Directly submit text query (e.g. from ASR or UI test input)
    void SubmitUserQuery(std::string user_query);

    // Submit text query with ephemeral Layer-3 TurnEnvelope (keeps Layer 0/1 static system prefix KV-cache stable)
    void SubmitUserQueryWithEnvelope(std::string user_query, std::string turn_envelope);

    // Estimate BPE token count from UTF-8 text for accurate KV Cache rollback (replaces raw byte count)
    static size_t EstimateTokenCount(const std::string& utf8_text);

    // Directly push mic audio data (e.g. from Oboe or simulated file)
    size_t PushMicAudio(const float* data, size_t count);

    // Read speaker audio data
    size_t PullSpeakerAudio(float* dest, size_t count);
    // Get count of speaker samples currently ready for playback
    size_t GetSpeakerAvailableSamples() const;
    // Enable or disable native hardware device audio (AudioQueue/Oboe)
    void EnableHardwareAudio(bool enable = true) {
        if (audio_io_) {
            audio_io_->EnableHardwareStreams(enable);
        }
    }
    bool IsHardwareAecActive() const {
        return audio_io_ && audio_io_->IsHardwareAecActive();
    }
    bool LoadVadModel(const std::string& vad_model_path, float threshold = 0.5f) {
        return perception_engine_ && perception_engine_->LoadVadModel(vad_model_path, threshold);
    }
    bool IsNeuralVadLoaded() const {
        return perception_engine_ && perception_engine_->IsNeuralVadLoaded();
    }
    // Consecutive speech frames required during THINKING/SPEAKING before triggering barge-in (default 3 = 96ms at 32ms/frame)
    void SetBargeInConfirmFrames(int frames) {
        barge_in_confirm_frames_.store(frames < 1 ? 1 : frames, std::memory_order_release);
    }
    int GetBargeInConfirmFrames() const {
        return barge_in_confirm_frames_.load(std::memory_order_acquire);
    }
    AcousticLatencyMetrics GetLastLatencyMetrics() const {
        std::lock_guard<std::mutex> lock(latency_mtx_);
        return last_latency_;
    }


    // Cloud Cognitive Stream Turn (Slow Loop B)
    void StartCloudTurn(const std::string& user_query);
    void PushCloudToken(const std::string& token);
    void FinishCloudTurn();
    // User/host abort: handled as barge-in (turn reported with was_interrupted=true).
    void AbortCloudTurn();
    // Transport failure (SSE error / stream returned false): tears down the cloud turn without barge-in
    // semantics; already-queued sentences keep playing and no turn-completed event is emitted.
    void FailCloudTurn();

    // Voice Companion Persona Management
    CompanionPersonaManager& GetPersonaManager() { return persona_mgr_; }
    bool SetPersona(const std::string& persona_id);
    std::string GetCurrentPersonaId() const;
    std::string GetCurrentPersonaName() const;

    // Check if pipeline is in aborted state
    bool IsBargeInAborted() const {
        return abort_flag_.load(std::memory_order_acquire);
    }

    // Set thermal throttling state: adjust tokens & threads if phone heats up (Section 6.3)
    void OnThermalStatusChanged(int thermal_status);

    // Set on-device ASR model path (e.g. Sherpa-onnx Zipformer)
    void SetModelPath(const std::string& path);

    // Dynamically switch LLM engine (e.g. MNN-LLM Local vs Cloud Mock)
    void SetLlmEngine(std::shared_ptr<ILlmEngine> llm_engine);

    // Get latest LLM telemetry stats
    LlmStats GetLlmStats() const;

    AgentState GetState() const {
        return state_.load(std::memory_order_acquire);
    }

    std::string GetStateString() const {
        return AgentStateToString(GetState());
    }
    void SetSystemPrompt(const std::string& system_prompt) {
        memory_.SetSystemPrompt(system_prompt);
    }

    // Wake Word (Keyword Spotting) Management
    void SetWakeWordEnabled(bool enabled);
    bool IsWakeWordEnabled() const;
    void SetWakeWords(const std::vector<std::string>& words);
    std::vector<std::string> GetWakeWords() const;
    bool MatchesWakeWord(const std::string& text, std::string* out_matched = nullptr) const;


    ThreeTierMemory& GetMemory() { return memory_; }
    const ThreeTierMemory& GetMemory() const { return memory_; }
    const std::string& GetSpokenTextAccumulator() const { return spoken_text_accumulator_; }

    void InjectFacts(const std::vector<MemoryFact>& facts) {
        memory_.InjectFacts(facts);
    }
    void AddFact(const std::string& fact) {
        memory_.AddFact(fact);
    }
    std::vector<std::string> GetAllFacts() const {
        return memory_.GetAllFacts();
    }
    void ClearFacts() {
        memory_.ClearFacts();
    }
    bool RemoveFact(const std::string& fact) {
        return memory_.RemoveFact(fact);
    }
    // Directly speak a sentence without LLM inference (e.g. for LOCAL_MEMORY feedback or explicit actions)
    void SpeakDirect(const std::string& sentence, const std::string& user_query = "");
    std::vector<DialogueTurn> GetActiveTurns() const {
        return memory_.GetActiveTurns();
    }
    AffectiveState GetLastAffectiveState() const {
        if (perception_engine_) {
            return perception_engine_->GetLastAffectiveState();
        }
        return AffectiveState{};
    }
    std::string FormatPromptContext(const std::string& current_query) const {
        return memory_.FormatPromptContext(current_query);
    }
    void SetOnFactAdded(std::function<void(const MemoryFact&)> cb) {
        memory_.SetOnFactAdded(std::move(cb));
    }

    void SetObserver(PipelineObserver observer) {
        observer_ = std::move(observer);
    }

private:
    void SetState(AgentState new_state);

    // Background Thread 1: Perception (Oboe Input -> Mic RingBuffer -> VAD + Streaming ASR)
    void PerceptionWorkerLoop();

    // Background Thread 2: Cognition (User Query Queue -> Prompt Context -> MNN-LLM -> Chunker)
    void CognitionWorkerLoop();

    // Background Thread 3: Expression (TTS Queue -> Kokoro/Piper TTS -> Spk RingBuffer -> Oboe Output)
    void ExpressionWorkerLoop();

    // Background Thread 4: Idle Monitor (Checks memory L2 summarization when idle > 10s)
    void IdleMonitorWorkerLoop();

    // Handles sentence emission from Chunker
    void EnqueueTtsSentence(std::string sentence, bool force = false);

    // Handles async tool call dispatch from Chunker
    void DispatchAsyncToolCall(const std::string& tool_json);

    // Engines
    std::shared_ptr<ISpeechPerceptionEngine> perception_engine_;
    std::shared_ptr<ILlmEngine> llm_engine_;
    std::shared_ptr<ISpeechSynthesisEngine> tts_engine_;
    PipelineObserver observer_;

    // RingBuffers (10 seconds audio headroom)
    std::shared_ptr<LockFreeSPSCRingBuffer<float>> mic_ring_buffer_;
    std::shared_ptr<LockFreeSPSCRingBuffer<float>> spk_ring_buffer_;

    // Audio IO Layer
    std::unique_ptr<FullDuplexAudioIO> audio_io_;

    // State & Interruption
    std::atomic<AgentState> state_{AgentState::IDLE};
    std::atomic<bool> abort_flag_{false};
    std::atomic<bool> is_running_{false};

    // TTFT Watchdog & Repetition Protection
    TTFTWatchdog watchdog_;

    // Three-Tier Memory
    ThreeTierMemory memory_;

    struct QueuedQuery {
        std::string query;
        std::string turn_envelope;
        bool cache_friendly{false};
    };

    // Query Queue for Cognition Thread
    std::mutex query_mtx_;
    std::condition_variable query_cv_;
    std::queue<QueuedQuery> query_queue_;

    // TTS Queue for Expression Thread
    std::mutex tts_mtx_;
    std::condition_variable tts_cv_;
    std::queue<std::string> tts_queue_;

    // KV Cache Rollback & Spoken Audio Tracker
    std::mutex spoken_mtx_;
    std::string spoken_text_accumulator_;
    std::string current_user_query_;
    AffectiveState turn_start_affect_;

    // Worker Threads
    std::thread perception_thread_;
    std::thread cognition_thread_;
    std::thread expression_thread_;
    std::thread idle_monitor_thread_;
    // Companion Persona & Cloud Turn State
    CompanionPersonaManager persona_mgr_;
    std::mutex cloud_turn_mtx_;
    std::unique_ptr<StreamingSentenceChunker> cloud_chunker_;
    std::string cloud_assistant_response_;


    // Barge-in debounce & End-to-End Acoustic Latency Telemetry
    std::atomic<int> barge_in_confirm_frames_{3};
    mutable std::mutex latency_mtx_;
    AcousticLatencyMetrics last_latency_;
    std::chrono::steady_clock::time_point turn_submit_tp_{};
    std::chrono::steady_clock::time_point barge_in_onset_tp_{};
    bool turn_timing_active_{false};
    bool first_token_recorded_{false};
    bool first_audio_recorded_{false};
    bool barge_in_onset_active_{false};
    // Wake Word State
    std::atomic<bool> wake_word_enabled_{false};
    mutable std::mutex wake_words_mtx_;
    std::vector<std::string> wake_words_{"你好avatar", "你好小助手", "小精灵", "avatar", "你好阿凡达"};
};

} // namespace audio_agent
