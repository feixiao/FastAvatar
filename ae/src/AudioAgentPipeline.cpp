#include "AudioAgentPipeline.hpp"
#include <iostream>
#include <chrono>

namespace audio_agent {

/**
 * @brief 获取当前系统毫秒级时间戳
 */
static int64_t GetCurrentTimeMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();
}

static std::string NormalizeTextForKws(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(input[i]);
        if (std::isspace(c)) {
            continue;
        }
        if (c == ',' || c == '.' || c == '!' || c == '?' || c == ':' || c == ';' ||
            c == '-' || c == '_' || c == '"' || c == '\'' || c == '(' || c == ')' ||
            c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '\\' ||
            c == '~' || c == '`' || c == '@' || c == '#' || c == '$' || c == '%' ||
            c == '^' || c == '&' || c == '*' || c == '+' || c == '=') {
            continue;
        }
        if (c >= 0x80) {
            if (i + 2 < input.size()) {
                unsigned char c1 = c;
                unsigned char c2 = static_cast<unsigned char>(input[i + 1]);
                unsigned char c3 = static_cast<unsigned char>(input[i + 2]);
                if ((c1 == 0xef && c2 == 0xbc && (c3 == 0x8c || c3 == 0x81 || c3 == 0x9f || c3 == 0x9a || c3 == 0x9b || c3 == 0x88 || c3 == 0x89)) ||
                    (c1 == 0xe3 && c2 == 0x80 && (c3 == 0x82 || c3 == 0x81 || c3 == 0x8a || c3 == 0x8b)) ||
                    (c1 == 0xe2 && c2 == 0x80 && (c3 == 0x9c || c3 == 0x9d || c3 == 0x98 || c3 == 0x99))) {
                    i += 2;
                    continue;
                }
            }
            out.push_back(input[i]);
        } else {
            out.push_back(static_cast<char>(std::tolower(c)));
        }
    }
    return out;
}

/**
 * @brief 构造函数：初始化三大引擎（感知、认知、表达）与全双工底层音频 IO
 * 
 * 环形缓冲区分配策略：
 * - 麦克风环形缓冲区（mic_ring_buffer_）：分配 10 秒容量（16kHz * 10 = 160000 Float），保障极端锁屏或高负载下录音不丢帧；
 * - 扬声器环形缓冲区（spk_ring_buffer_）：分配 10 秒容量（24kHz * 10 = 240000 Float），支撑大段流式 TTS 合成缓冲。
 */
AudioAgentPipeline::AudioAgentPipeline(
    std::shared_ptr<ISpeechPerceptionEngine> perception_engine,
    std::shared_ptr<ILlmEngine> llm_engine,
    std::shared_ptr<ISpeechSynthesisEngine> tts_engine,
    PipelineObserver observer,
    std::string system_prompt
) : perception_engine_(std::move(perception_engine)),
    llm_engine_(std::move(llm_engine)),
    tts_engine_(std::move(tts_engine)),
    observer_(std::move(observer)) {
    if (!system_prompt.empty()) {
        PersonaSlot custom_slot{"custom", "自定义", system_prompt, "zh-CN-XiaoxiaoNeural", 1.0f, "好的，已加载自定义设定。", {}};
        persona_mgr_.RegisterSlot(custom_slot);
        persona_mgr_.SetActiveSlot("custom");
        memory_.SetSystemPrompt(system_prompt);
    } else {
        memory_.SetSystemPrompt(persona_mgr_.AssembleSystemPrompt());
    }
    // 为录音与放音分配 10 秒深度的无锁环形缓冲区
    mic_ring_buffer_ = std::make_shared<LockFreeSPSCRingBuffer<float>>(DEFAULT_MIC_SAMPLE_RATE * 10);
    spk_ring_buffer_ = std::make_shared<LockFreeSPSCRingBuffer<float>>(DEFAULT_SPK_SAMPLE_RATE * 10);

    // 实例化底层 Oboe 全双工音频控制器
    audio_io_ = std::make_unique<FullDuplexAudioIO>(
        mic_ring_buffer_,
        spk_ring_buffer_,
        DEFAULT_MIC_SAMPLE_RATE,
        DEFAULT_SPK_SAMPLE_RATE
    );
}

AudioAgentPipeline::~AudioAgentPipeline() {
    Stop();
}

/**
 * @brief 启动全双工 AI Agent 流水线
 * 
 * 启动时序：
 * 1. 预热大模型前缀缓存（Warmup Prefix KV Cache）；
 * 2. 启动 Oboe 硬件音频流；
 * 3. 并行拉起 4 个专属后台工作线程：
 *    - PerceptionWorkerLoop（感知线程，能效小核）
 *    - CognitionWorkerLoop（认知线程，性能大核）
 *    - ExpressionWorkerLoop（表达线程，性能大核）
 *    - IdleMonitorWorkerLoop（闲置监控线程，能效小核）
 */
bool AudioAgentPipeline::Start() {
    if (is_running_.load(std::memory_order_acquire)) {
        return true;
    }

    is_running_.store(true, std::memory_order_release);
    abort_flag_.store(false, std::memory_order_release);
    state_.store(AgentState::IDLE, std::memory_order_release);

    // 1. 预热系统提示词前缀 KV Cache
    if (llm_engine_) {
        llm_engine_->WarmupPrefix(memory_.GetSystemPrompt());
    }

    // 2. 启动底层 Oboe 录音与放音流
    if (audio_io_) {
        audio_io_->StartStreams();
    }

    // 3. 启动后台流水线工作线程池
    perception_thread_ = std::thread(&AudioAgentPipeline::PerceptionWorkerLoop, this);
    cognition_thread_ = std::thread(&AudioAgentPipeline::CognitionWorkerLoop, this);
    expression_thread_ = std::thread(&AudioAgentPipeline::ExpressionWorkerLoop, this);
    idle_monitor_thread_ = std::thread(&AudioAgentPipeline::IdleMonitorWorkerLoop, this);

    return true;
}

/**
 * @brief 停止流水线并优雅回收所有线程与资源
 */
void AudioAgentPipeline::Stop() {
    if (!is_running_.load(std::memory_order_acquire)) return;

    is_running_.store(false, std::memory_order_release);
    abort_flag_.store(true, std::memory_order_release);

    watchdog_.Stop();

    // 唤醒所有等待中的条件变量，防止线程挂起死锁
    query_cv_.notify_all();
    tts_cv_.notify_all();

    if (audio_io_) {
        audio_io_->StopStreams();
    }

    if (perception_thread_.joinable()) {
        try { perception_thread_.join(); } catch (...) {}
    }
    if (cognition_thread_.joinable()) {
        try { cognition_thread_.join(); } catch (...) {}
    }
    if (expression_thread_.joinable()) {
        try { expression_thread_.join(); } catch (...) {}
    }
    if (idle_monitor_thread_.joinable()) {
        try { idle_monitor_thread_.join(); } catch (...) {}
    }
}

/**
 * @brief 临时挂起底层音频硬件流（例如兼容系统外部录音与语音识别应用）
 */
void AudioAgentPipeline::PauseAudioIO() {
    if (audio_io_) {
        audio_io_->StopStreams();
    }
    if (spk_ring_buffer_) {
        spk_ring_buffer_->clear();
    }
    if (mic_ring_buffer_) {
        mic_ring_buffer_->clear();
    }
}

/**
 * @brief 恢复底层音频硬件流
 */
bool AudioAgentPipeline::ResumeAudioIO() {
    if (!is_running_.load(std::memory_order_acquire)) return false;
    if (audio_io_) {
        bool ok = audio_io_->StartStreams();
        if (ok) {
            if (perception_engine_) {
                perception_engine_->Reset();
            }
            AgentState cur = state_.load(std::memory_order_acquire);
            if (cur == AgentState::SPEAKING || cur == AgentState::LISTENING) {
                SetState(AgentState::IDLE);
            }
        }
        return ok;
    }
    return false;
}

/**
 * @brief 原子切换状态机状态并通知上层观察者（UI 动效波形与状态球）
 */
void AudioAgentPipeline::SetState(AgentState new_state) {
    AgentState old_state = state_.exchange(new_state, std::memory_order_acq_rel);
    if (old_state != new_state && observer_.on_state_changed) {
        observer_.on_state_changed(new_state, old_state);
    }
}

void AudioAgentPipeline::SetWakeWordEnabled(bool enabled) {
    wake_word_enabled_.store(enabled, std::memory_order_release);
}

bool AudioAgentPipeline::IsWakeWordEnabled() const {
    return wake_word_enabled_.load(std::memory_order_acquire);
}

void AudioAgentPipeline::SetWakeWords(const std::vector<std::string>& words) {
    std::lock_guard<std::mutex> lock(wake_words_mtx_);
    wake_words_ = words;
}

std::vector<std::string> AudioAgentPipeline::GetWakeWords() const {
    std::lock_guard<std::mutex> lock(wake_words_mtx_);
    return wake_words_;
}

bool AudioAgentPipeline::MatchesWakeWord(const std::string& text, std::string* out_matched) const {
    if (text.empty()) {
        return false;
    }
    std::string norm_text = NormalizeTextForKws(text);
    if (norm_text.empty()) {
        return false;
    }

    std::lock_guard<std::mutex> lock(wake_words_mtx_);
    for (const auto& kw : wake_words_) {
        std::string norm_kw = NormalizeTextForKws(kw);
        if (norm_kw.empty()) continue;
        if (norm_text.find(norm_kw) != std::string::npos) {
            if (out_matched) {
                *out_matched = kw;
            }
            return true;
        }
    }
    return false;
}

/**
 * @brief 全双工核心打断控制逻辑（Barge-in Handler）
 * 
 * 5 步闪电响应机制（<5ms 极速闭环）：
 * 1. 升起原子打断标志（abort_flag_ = true）：通知正在运行的 LLM 流式输出与 TTS 合成循环立即退出；
 * 2. 瞬间清空待播报 TTS 文本队列；
 * 3. 瞬间清空扬声器环形缓冲区（spk_ring_buffer_->clear()）：硬件声卡立刻由于读不到数据而执行 zero-fill，喇叭瞬间静音；
 * 4. KV 缓存与对话记忆回滚：截断未播报内容，模型仅记住已发音的文字，防止产生幻觉；
 * 5. 状态机立即置为 LISTENING，开始聚焦收听用户的插话内容。
 */
void AudioAgentPipeline::TriggerBargeIn() {
    AgentState cur = state_.load(std::memory_order_acquire);
    if (cur == AgentState::THINKING || cur == AgentState::SPEAKING) {
        if (perception_engine_) {
            perception_engine_->NotifyBargeIn();
        }

        // 第 1 步：标记原子打断信号
        abort_flag_.store(true, std::memory_order_release);

        // 第 2 步：原子交换并丢弃未播报的文本队列
        {
            std::lock_guard<std::mutex> lock(tts_mtx_);
            std::queue<std::string> empty;
            std::swap(tts_queue_, empty);
        }

        // 第 3 步：清空底层扬声器环形缓冲区，扬声器在 5ms 内彻底静音
        if (spk_ring_buffer_) {
            spk_ring_buffer_->clear();
        }
        if (audio_io_) {
            audio_io_->ClearSpeakerReference();
        }
        {
            auto mute_done_tp = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> llock(latency_mtx_);
            if (barge_in_onset_active_) {
                last_latency_.barge_in_onset_to_mute_ms =
                    std::chrono::duration<double, std::milli>(mute_done_tp - barge_in_onset_tp_).count();
                barge_in_onset_active_ = false;
            } else {
                last_latency_.barge_in_onset_to_mute_ms = 0.0;
            }
            last_latency_.neural_vad_active = IsNeuralVadLoaded();
            last_latency_.hardware_aec_active = IsHardwareAecActive();
        }
        std::string spoken_so_far;
        AffectiveState start_aff;
        {
            std::lock_guard<std::mutex> lock(spoken_mtx_);
            spoken_so_far = spoken_text_accumulator_;
            start_aff = turn_start_affect_;
        }
        memory_.RollbackLastAssistantTurn(spoken_so_far);

        if (llm_engine_) {
            size_t tokens_to_keep = EstimateTokenCount(spoken_so_far);
            llm_engine_->RollbackTokens(tokens_to_keep);
        }
        if (observer_.on_barge_in) {
            observer_.on_barge_in(spoken_so_far);
        }

        if (observer_.on_turn_completed && !current_user_query_.empty()) {
            observer_.on_turn_completed(current_user_query_, spoken_so_far, true);
        }
        if (observer_.on_turn_completed_affective && !current_user_query_.empty()) {
            AffectiveState end_aff = perception_engine_ ? perception_engine_->GetLastAffectiveState() : AffectiveState{};
            observer_.on_turn_completed_affective(current_user_query_, spoken_so_far, true, start_aff, end_aff);
        }

        // 第 5 步：状态切换回倾听中
        SetState(AgentState::LISTENING);
    }
}

/**
 * @brief 基于 UTF-8 码点与英文词片估算 BPE Token 数（修复直接传字节数导致中文 KV 回滚偏大 3x 的缺陷）
 */
size_t AudioAgentPipeline::EstimateTokenCount(const std::string& utf8_text) {
    size_t tokens = 0;
    size_t ascii_word_len = 0;
    auto flush_ascii_word = [&]() {
        if (ascii_word_len > 0) {
            tokens += (ascii_word_len + 5) / 6; // common 1-6 char English words = 1 BPE token
            ascii_word_len = 0;
        }
    };

    size_t i = 0;
    const size_t n = utf8_text.size();
    while (i < n) {
        unsigned char c = static_cast<unsigned char>(utf8_text[i]);
        if (c < 0x80) {
            if (std::isalnum(c)) {
                ascii_word_len++;
            } else {
                flush_ascii_word();
                if (!std::isspace(c)) {
                    tokens += 1;
                }
            }
            i += 1;
        } else if ((c & 0xE0) == 0xC0) {
            flush_ascii_word();
            tokens += 1;
            i += (i + 2 <= n) ? 2 : 1;
        } else if ((c & 0xF0) == 0xE0) {
            // 3-byte UTF-8 (CJK ideographs & full-width punctuation): ~1 token per character
            flush_ascii_word();
            tokens += 1;
            i += (i + 3 <= n) ? 3 : 1;
        } else if ((c & 0xF8) == 0xF0) {
            // 4-byte UTF-8 (emoji / supplementary planes): ~2 tokens
            flush_ascii_word();
            tokens += 2;
            i += (i + 4 <= n) ? 4 : 1;
        } else {
            // Stray continuation byte
            flush_ascii_word();
            i += 1;
        }
    }
    flush_ascii_word();
    return tokens;
}

/**
 * @brief 投递一条已完成识别的用户提问至认知处理队列
 */
void AudioAgentPipeline::SubmitUserQuery(std::string user_query) {
    if (user_query.empty()) return;
    {
        std::lock_guard<std::mutex> llock(latency_mtx_);
        if (!turn_timing_active_) {
            turn_submit_tp_ = std::chrono::steady_clock::now();
            turn_timing_active_ = true;
            first_token_recorded_ = false;
            first_audio_recorded_ = false;
        }
    }
    // 1. 口语伴侣人格切换即时拦截 (<0.1ms)
    std::string confirmation;
    PersonaSlot new_slot;
    if (persona_mgr_.TryInterceptPersonaSwitch(user_query, confirmation, new_slot)) {
        memory_.SetSystemPrompt(persona_mgr_.AssembleSystemPrompt());
        memory_.AddTurn(user_query, confirmation);
        SpeakDirect(confirmation, user_query);
        if (observer_.on_persona_switched) {
            observer_.on_persona_switched(new_slot.id, new_slot.name);
        }
        return;
    }

    // 2. 槽位缺失严谨追问 (Zero Hallucination)
    auto arb = IntentArbiter::Arbitrate(user_query);
    if (arb.status == ArbiterStatus::SLOT_MISSING) {
        std::string clarification = "好的，请问具体是什么时间呢？";
        if (arb.missing_slot == "phone_number") {
            clarification = "请问您要拨打给哪位联系人或哪个电话号码呢？";
        }
        memory_.AddTurn(user_query, clarification);
        SpeakDirect(clarification, user_query);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(query_mtx_);
        query_queue_.push(QueuedQuery{std::move(user_query), "", false});
    }
    query_cv_.notify_one();
}

void AudioAgentPipeline::SubmitUserQueryWithEnvelope(std::string user_query, std::string turn_envelope) {
    if (user_query.empty()) return;
    {
        std::lock_guard<std::mutex> llock(latency_mtx_);
        if (!turn_timing_active_) {
            turn_submit_tp_ = std::chrono::steady_clock::now();
            turn_timing_active_ = true;
            first_token_recorded_ = false;
            first_audio_recorded_ = false;
        }
    }
    std::string confirmation;
    PersonaSlot new_slot;
    if (persona_mgr_.TryInterceptPersonaSwitch(user_query, confirmation, new_slot)) {
        memory_.SetSystemPrompt(persona_mgr_.AssembleSystemPrompt());
        memory_.AddTurn(user_query, confirmation);
        SpeakDirect(confirmation, user_query);
        if (observer_.on_persona_switched) {
            observer_.on_persona_switched(new_slot.id, new_slot.name);
        }
        return;
    }
    auto arb = IntentArbiter::Arbitrate(user_query);
    if (arb.status == ArbiterStatus::SLOT_MISSING) {
        std::string clarification = "好的，请问具体是什么时间呢？";
        if (arb.missing_slot == "phone_number") {
            clarification = "请问您要拨打给哪位联系人或哪个电话号码呢？";
        }
        memory_.AddTurn(user_query, clarification);
        SpeakDirect(clarification, user_query);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(query_mtx_);
        query_queue_.push(QueuedQuery{std::move(user_query), std::move(turn_envelope), true});
    }
    query_cv_.notify_one();
}
size_t AudioAgentPipeline::GetSpeakerAvailableSamples() const {
    if (!spk_ring_buffer_) return 0;
    return spk_ring_buffer_->available_read();
}

void AudioAgentPipeline::StartCloudTurn(const std::string& user_query) {
    std::lock_guard<std::mutex> lock(cloud_turn_mtx_);
    {
        std::lock_guard<std::mutex> tlock(tts_mtx_);
        std::queue<std::string> empty;
        std::swap(tts_queue_, empty);
    }
    abort_flag_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> llock(latency_mtx_);
        turn_submit_tp_ = std::chrono::steady_clock::now();
        turn_timing_active_ = true;
        first_token_recorded_ = false;
        first_audio_recorded_ = false;
    }
    {
        std::lock_guard<std::mutex> lk(spoken_mtx_);
        spoken_text_accumulator_.clear();
        current_user_query_ = user_query;
        turn_start_affect_ = GetLastAffectiveState();
    }
    cloud_assistant_response_.clear();
    SetState(AgentState::THINKING);
    SentenceChunkerCallbacks callbacks;
    callbacks.on_sentence_ready = [this](const std::string& sentence) {
        watchdog_.Feed(); // 首句生成成功，喂狗！
        cloud_assistant_response_ += sentence;
        EnqueueTtsSentence(sentence);
    };
    callbacks.on_tool_call = [this](const std::string& tool_json) {
        DispatchAsyncToolCall(tool_json);
    };
    callbacks.on_action = [this](const std::string& action_name, const std::string& raw_tag) {
        if (observer_.on_action) {
            observer_.on_action(action_name, raw_tag);
        }
    };
    callbacks.on_action_command = [this](const std::string& action_name, const std::string& direction, float distance) {
        if (observer_.on_action_command) {
            observer_.on_action_command(action_name, direction, distance);
        }
    };
    callbacks.is_aborted = [this]() {
        return IsBargeInAborted();
    };
    callbacks.on_repetition_detected = [this]() {
        abort_flag_.store(true, std::memory_order_release);
        if (observer_.on_watchdog_fallback) {
            observer_.on_watchdog_fallback("N-gram Repetition Loop");
        }
        EnqueueTtsSentence(TTFTWatchdog::GetFallbackResponsePrompt(), /*force=*/true);
    };

    cloud_chunker_ = std::make_unique<StreamingSentenceChunker>(std::move(callbacks));

    watchdog_.Start(3000, [this]() {
        abort_flag_.store(true, std::memory_order_release);
        if (observer_.on_watchdog_fallback) {
            observer_.on_watchdog_fallback("TTFT 3s Timeout");
        }
        EnqueueTtsSentence(TTFTWatchdog::GetFallbackResponsePrompt(), /*force=*/true);
    });
}

void AudioAgentPipeline::PushCloudToken(const std::string& token) {
    std::lock_guard<std::mutex> lock(cloud_turn_mtx_);
    if (IsBargeInAborted() || !cloud_chunker_) return;
    if (!token.empty()) {
        std::lock_guard<std::mutex> llock(latency_mtx_);
        if (turn_timing_active_ && !first_token_recorded_) {
            first_token_recorded_ = true;
            last_latency_.asr_endpoint_to_first_token_ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - turn_submit_tp_).count();
        }
    }
    cloud_chunker_->Push(token);
}

void AudioAgentPipeline::FinishCloudTurn() {
    std::lock_guard<std::mutex> lock(cloud_turn_mtx_);
    if (!cloud_chunker_) return;
    cloud_chunker_->Flush();
    watchdog_.Stop();

    if (!cloud_assistant_response_.empty() && !current_user_query_.empty()) {
        memory_.AddTurn(current_user_query_, cloud_assistant_response_);
        if (observer_.on_turn_completed) {
            observer_.on_turn_completed(current_user_query_, cloud_assistant_response_, false);
        }
        if (observer_.on_turn_completed_affective) {
            AffectiveState start_aff;
            {
                std::lock_guard<std::mutex> lk(spoken_mtx_);
                start_aff = turn_start_affect_;
            }
            AffectiveState end_aff = GetLastAffectiveState();
            observer_.on_turn_completed_affective(current_user_query_, cloud_assistant_response_, false, start_aff, end_aff);
        }
    }
    cloud_chunker_.reset();
}

void AudioAgentPipeline::AbortCloudTurn() {
    TriggerBargeIn();
    std::lock_guard<std::mutex> lock(cloud_turn_mtx_);
    if (cloud_chunker_) {
        cloud_chunker_->Reset();
        cloud_chunker_.reset();
    }
    watchdog_.Stop();
}

void AudioAgentPipeline::FailCloudTurn() {
    std::lock_guard<std::mutex> lock(cloud_turn_mtx_);
    if (!cloud_chunker_) return; // 已结束或已被打断
    watchdog_.Stop();
    // 丢弃未成句的残余 token；已入队的完整句子继续播报
    cloud_chunker_->Reset();
    cloud_chunker_.reset();

    // 历史只记录实际送出的内容；不上报 on_turn_completed，避免把网络故障记为技能负反馈
    if (!cloud_assistant_response_.empty() && !current_user_query_.empty()) {
        memory_.AddTurn(current_user_query_, cloud_assistant_response_);
    }

    if (state_.load(std::memory_order_acquire) == AgentState::THINKING) {
        bool tts_idle;
        {
            std::lock_guard<std::mutex> lk(tts_mtx_);
            tts_idle = tts_queue_.empty();
        }
        if (tts_idle) {
            SetState(AgentState::LISTENING);
        }
    }
}

bool AudioAgentPipeline::SetPersona(const std::string& persona_id) {
    if (persona_mgr_.SetActiveSlot(persona_id)) {
        memory_.SetSystemPrompt(persona_mgr_.AssembleSystemPrompt());
        PersonaSlot slot = persona_mgr_.GetActiveSlot();
        EnqueueTtsSentence(slot.confirmation_msg);
        if (observer_.on_persona_switched) {
            observer_.on_persona_switched(slot.id, slot.name);
        }
        return true;
    }
    return false;
}

std::string AudioAgentPipeline::GetCurrentPersonaId() const {
    return persona_mgr_.GetActiveSlot().id;
}

std::string AudioAgentPipeline::GetCurrentPersonaName() const {
    return persona_mgr_.GetActiveSlot().name;
}

size_t AudioAgentPipeline::PushMicAudio(const float* data, size_t count) {
    if (!mic_ring_buffer_) return 0;
    return mic_ring_buffer_->write(data, count);
}

size_t AudioAgentPipeline::PullSpeakerAudio(float* dest, size_t count) {
    if (!spk_ring_buffer_) return 0;
    return spk_ring_buffer_->read(dest, count);
}

void AudioAgentPipeline::OnThermalStatusChanged(int thermal_status) {
    if (thermal_status >= 2) {
        std::cerr << "[Thermal] Status changed to " << thermal_status << ", adjusting power profile.\n";
    }
}

void AudioAgentPipeline::SetModelPath(const std::string& path) {
    if (perception_engine_) {
        perception_engine_->SetModelPath(path);
    }
}

void AudioAgentPipeline::SetLlmEngine(std::shared_ptr<ILlmEngine> llm_engine) {
    std::lock_guard<std::mutex> lock(query_mtx_);
    llm_engine_ = std::move(llm_engine);
}

LlmStats AudioAgentPipeline::GetLlmStats() const {
    if (llm_engine_) {
        return llm_engine_->GetLatestStats();
    }
    return {};
}

/**
 * @brief 感知处理循环（运行于独立线程，绑定能效小核）
 * 
 * 职责：
 * 1. 以 160 采样点（10ms）为基准步长从麦克风无锁缓冲区抽取音频；
 * 2. 驱动 VAD 语音活动检测：
 *    - 若在 THINKING/SPEAKING 阶段检测到人声 -> 立即触发 TriggerBargeIn() 打断；
 *    - 若在 IDLE 阶段检测到人声 -> 迁入 LISTENING；
 * 3. 驱动 ASR 语音识别引擎产出实时中间字（Partial）与句尾端点（Endpoint）。
 */
void AudioAgentPipeline::PerceptionWorkerLoop() {
    // 感知线程功耗极低（<150mW），严格绑定至小核运行
    BindThreadToLittleCores(2);

    std::vector<float> frame(VAD_FRAME_SIZE_SAMPLES, 0.0f);
    int consecutive_barge_in_frames = 0;

    while (is_running_.load(std::memory_order_acquire)) {
        if (!mic_ring_buffer_ || !perception_engine_) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        size_t read_frames = mic_ring_buffer_->read(frame.data(), VAD_FRAME_SIZE_SAMPLES);
        if (read_frames < static_cast<size_t>(VAD_FRAME_SIZE_SAMPLES)) {
            // 数据未就绪，让出时间片休眠 5ms
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }

        // 注入实时扬声器播放参考能量，驱动双讲回声残留抑制
        if (audio_io_) {
            perception_engine_->SetSpeakerReferenceRms(audio_io_->GetRecentSpeakerRms());
        }

        auto vad_t0 = std::chrono::steady_clock::now();
        bool voice_active = perception_engine_->AcceptAudioChunk(frame.data(), VAD_FRAME_SIZE_SAMPLES);
        auto vad_t1 = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> llock(latency_mtx_);
            last_latency_.vad_frame_us = std::chrono::duration<double, std::micro>(vad_t1 - vad_t0).count();
            last_latency_.neural_vad_active = IsNeuralVadLoaded();
            last_latency_.hardware_aec_active = IsHardwareAecActive();
        }

        AgentState cur_state = state_.load(std::memory_order_acquire);

        if (voice_active) {
            if (cur_state == AgentState::THINKING || cur_state == AgentState::SPEAKING) {
                // 连续多帧人声防抖确认（防键盘声、咳嗽、单帧残留回声误打断）
                if (consecutive_barge_in_frames == 0) {
                    std::lock_guard<std::mutex> llock(latency_mtx_);
                    barge_in_onset_tp_ = vad_t0;
                    barge_in_onset_active_ = true;
                }
                consecutive_barge_in_frames++;
                int needed = barge_in_confirm_frames_.load(std::memory_order_acquire);
                if (consecutive_barge_in_frames >= needed) {
                    consecutive_barge_in_frames = 0;
                    TriggerBargeIn();
                    if (observer_.on_latency_metrics) {
                        observer_.on_latency_metrics(GetLastLatencyMetrics());
                    }
                }
            } else {
                consecutive_barge_in_frames = 0;
                if (cur_state == AgentState::IDLE && !wake_word_enabled_.load(std::memory_order_relaxed)) {
                    // 待命状态下若未启用唤醒词限制，检测到人声直接开始倾听
                    SetState(AgentState::LISTENING);
                }
            }
        } else {
            if (consecutive_barge_in_frames > 0) {
                consecutive_barge_in_frames = 0;
                std::lock_guard<std::mutex> llock(latency_mtx_);
                barge_in_onset_active_ = false;
            }
        }
        if (cur_state == AgentState::IDLE && wake_word_enabled_.load(std::memory_order_relaxed)) {
            // 待机状态且启用了离线唤醒词检测：持续从 ASR 引擎获取识别文本，检测是否包含热词/唤醒词
            std::string partial = perception_engine_->GetRecognizedText(false);
            std::string matched_kw;
            if (!partial.empty() && MatchesWakeWord(partial, &matched_kw)) {
                if (observer_.on_wake_word_detected) {
                    observer_.on_wake_word_detected(matched_kw);
                }
                SetState(AgentState::LISTENING);
            } else if (perception_engine_->IsEndpointDetected()) {
                // 未命中唤醒词但已达到静音端点，清空 ASR 状态以防环境杂音累积
                perception_engine_->Reset();
            }
        }

        if (state_.load(std::memory_order_acquire) == AgentState::LISTENING) {
            // 上报流式实时识别中间字
            std::string partial = perception_engine_->GetRecognizedText(false);
            if (!partial.empty() && observer_.on_asr_partial) {
                observer_.on_asr_partial(partial);
            }

            // 检测到静音端点（约 320ms 连续静音，用户说话完毕）
            if (perception_engine_->IsEndpointDetected()) {
                {
                    std::lock_guard<std::mutex> llock(latency_mtx_);
                    turn_submit_tp_ = std::chrono::steady_clock::now();
                    turn_timing_active_ = true;
                    first_token_recorded_ = false;
                    first_audio_recorded_ = false;
                }
                std::string final_query = perception_engine_->GetRecognizedText(true);
                perception_engine_->Reset();

                if (!final_query.empty()) {
                    if (observer_.on_asr_final) {
                        observer_.on_asr_final(final_query);
                    }
                    SubmitUserQuery(final_query);
                } else {
                    SetState(AgentState::IDLE);
                }
            }
        }
    }
}

/**
 * @brief 认知决策循环（运行于独立线程，绑定性能大核）
 * 
 * 职责：
 * 1. 从 query_queue_ 获取用户提问文本；
 * 2. 状态迁入 THINKING；
 * 3. 启动 TTFT 3 秒首字看门狗定时器；
 * 4. 组装多层记忆上下文（FormatPromptContext）；
 * 5. 将 StreamingSentenceChunker 作为流式缓冲区注入大模型，驱动流式推理；
 * 6. 首句断句生成后触发 EnqueueTtsSentence 并喂狗解除告警；
 * 7. 推理完毕后将完整对话更新入 L1 活跃记忆。
 */
void AudioAgentPipeline::CognitionWorkerLoop() {
    // LLM 推理需要最强算力，绑定至 Cortex-X / 大核
    BindThreadToBigCores(4);

    while (is_running_.load(std::memory_order_acquire)) {
        QueuedQuery item;
        {
            std::unique_lock<std::mutex> lock(query_mtx_);
            query_cv_.wait(lock, [this]() {
                return !query_queue_.empty() || !is_running_.load(std::memory_order_acquire);
            });

            if (!is_running_.load(std::memory_order_acquire)) break;
            item = std::move(query_queue_.front());
            query_queue_.pop();
        }
        std::string& query = item.query;

        abort_flag_.store(false, std::memory_order_release);
        SetState(AgentState::THINKING);

        const AffectiveState turn_start_affect = GetLastAffectiveState();
        {
            std::lock_guard<std::mutex> lock(spoken_mtx_);
            spoken_text_accumulator_.clear();
            current_user_query_ = query;
            turn_start_affect_ = turn_start_affect;
        }

        std::string full_assistant_response;
        // 意图仲裁器前置分析：提前提取确定性的端侧系统控制意图
        std::string fallback_tool_json = IntentArbiter::ResolveToolCall(query);


        // 构建流式断句器回调
        SentenceChunkerCallbacks callbacks;
        callbacks.on_sentence_ready = [this, &full_assistant_response](const std::string& sentence) {
            watchdog_.Feed(); // 首句生成成功，立即喂狗！
            {
                std::lock_guard<std::mutex> llock(latency_mtx_);
                if (turn_timing_active_ && !first_token_recorded_) {
                    first_token_recorded_ = true;
                    last_latency_.asr_endpoint_to_first_token_ms =
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - turn_submit_tp_).count();
                }
            }
            full_assistant_response += sentence;
            EnqueueTtsSentence(sentence);
        };
        callbacks.on_tool_call = [this](const std::string& tool_json) {
            DispatchAsyncToolCall(tool_json);
        };
        callbacks.on_action = [this](const std::string& action_name, const std::string& raw_tag) {
            if (observer_.on_action) {
                observer_.on_action(action_name, raw_tag);
            }
        };
        callbacks.on_action_command = [this](const std::string& action_name, const std::string& direction, float distance) {
            if (observer_.on_action_command) {
                observer_.on_action_command(action_name, direction, distance);
            }
        };
        callbacks.is_aborted = [this]() {
            return IsBargeInAborted();
        };
        callbacks.on_repetition_detected = [this]() {
            abort_flag_.store(true, std::memory_order_release);
            if (observer_.on_watchdog_fallback) {
                observer_.on_watchdog_fallback("N-gram Repetition Loop");
            }
            EnqueueTtsSentence(TTFTWatchdog::GetFallbackResponsePrompt(), /*force=*/true);
        };

        StreamingSentenceChunker chunker(std::move(callbacks));
        std::ostream llm_stream(&chunker);

        // 启动 3 秒 TTFT 看门狗超时熔断
        watchdog_.Start(3000, [this]() {
            abort_flag_.store(true, std::memory_order_release);
            if (observer_.on_watchdog_fallback) {
                observer_.on_watchdog_fallback("TTFT 3s Timeout");
            }
            EnqueueTtsSentence(TTFTWatchdog::GetFallbackResponsePrompt(), /*force=*/true);
        });

        // 拼接 ChatML Prompt（若来自 Harness EDGE_SLM 四层路径则采用静态 Prefix + 瞬态 TurnEnvelope）
        std::string prompt = item.cache_friendly
            ? memory_.FormatPromptContextWithEnvelope(query, item.turn_envelope)
            : memory_.FormatPromptContext(query);
        if (llm_engine_) {
            llm_engine_->ResponseStream(prompt, &llm_stream);
        }

        chunker.Flush();
        watchdog_.Stop();
        // 意图补偿防漏调：若端侧小模型未能吐出 <|tool_call|>，而该 Query 包含明确的系统控制指令
        if (!chunker.HasDispatchedToolCall() && !fallback_tool_json.empty() && !IsBargeInAborted()) {
            DispatchAsyncToolCall(fallback_tool_json);

            // 若模型未生成任何回复（如超时或未吐字），自动合成口语安抚回复推入 TTS
            if (full_assistant_response.empty()) {
                std::string reassurance;
                if (fallback_tool_json.find("play_music") != std::string::npos) {
                    if (fallback_tool_json.find("pause") != std::string::npos) {
                        reassurance = "好的，已为您暂停音乐播放。";
                    } else if (fallback_tool_json.find("next") != std::string::npos) {
                        reassurance = "好的，已为您切到下一首。";
                    } else if (fallback_tool_json.find("previous") != std::string::npos) {
                        reassurance = "好的，已为您切回上一首。";
                    } else if (fallback_tool_json.find("resume") != std::string::npos) {
                        reassurance = "好的，继续播放音乐。";
                    } else {
                        reassurance = "好的，为您播放音乐。";
                    }
                } else if (fallback_tool_json.find("set_alarm") != std::string::npos) {
                    reassurance = "好的，已为您设定闹钟。";
                } else if (fallback_tool_json.find("query_weather") != std::string::npos) {
                    reassurance = "好的，正在为您查询天气。";
                }
                if (!reassurance.empty()) {
                    full_assistant_response = reassurance;
                    EnqueueTtsSentence(reassurance);
                }
            }
        }


        // 派发性能指标上报
        if (llm_engine_ && observer_.on_llm_stats) {
            observer_.on_llm_stats(llm_engine_->GetLatestStats());
        }

        // 若未被打断，记录该完整轮次至 L1 记忆
        if (!full_assistant_response.empty() && !IsBargeInAborted()) {
            memory_.AddTurn(query, full_assistant_response, false);
            if (observer_.on_turn_completed) {
                observer_.on_turn_completed(query, full_assistant_response, false);
            }
            if (observer_.on_turn_completed_affective) {
                AffectiveState end_aff = GetLastAffectiveState();
                observer_.on_turn_completed_affective(query, full_assistant_response, false, turn_start_affect, end_aff);
            }
        }
    }
}

/**
 * @brief 表达合成循环（运行于独立线程，绑定性能大核）
 * 
 * 职责：
 * 1. 逐句从 tts_queue_ 中消费断句文本；
 * 2. 状态迁入 SPEAKING；
 * 3. 驱动 Sherpa-onnx VITS/Zipformer TTS 执行流式声学合成；
 * 4. 合成回调中以 Float PCM 块形式直接写入 spk_ring_buffer_；
 * 5. 精准累计已实际播报完成的文字，为打断回滚提供精准基准。
 */
void AudioAgentPipeline::ExpressionWorkerLoop() {
    BindThreadToBigCores(4);

    while (is_running_.load(std::memory_order_acquire)) {
        std::string sentence;
        {
            std::unique_lock<std::mutex> lock(tts_mtx_);
            tts_cv_.wait(lock, [this]() {
                return !tts_queue_.empty() || !is_running_.load(std::memory_order_acquire);
            });

            if (!is_running_.load(std::memory_order_acquire)) break;
            sentence = std::move(tts_queue_.front());
            tts_queue_.pop();
        }

        if (IsBargeInAborted()) {
            continue; // 已被打断，丢弃队列中剩余待播报句子
        }

        SetState(AgentState::SPEAKING);
        if (observer_.on_tts_sentence_start) {
            observer_.on_tts_sentence_start(sentence);
        }

        bool aborted_during_tts = false;

        if (tts_engine_) {
            tts_engine_->SynthesizeStreaming(
                sentence,
                [this, &aborted_during_tts](const float* samples, int32_t count, float /*progress*/) -> int32_t {
                    if (IsBargeInAborted()) {
                        aborted_during_tts = true;
                        return 0; // 立即中止 TTS 合成循环
                    }
                    if (spk_ring_buffer_) {
                        spk_ring_buffer_->write(samples, count);
                    }
                    bool emit_latency = false;
                    AcousticLatencyMetrics snapshot;
                    {
                        std::lock_guard<std::mutex> llock(latency_mtx_);
                        if (turn_timing_active_ && !first_audio_recorded_) {
                            first_audio_recorded_ = true;
                            turn_timing_active_ = false;
                            last_latency_.asr_endpoint_to_first_audio_ms =
                                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - turn_submit_tp_).count();
                            last_latency_.neural_vad_active = IsNeuralVadLoaded();
                            last_latency_.hardware_aec_active = IsHardwareAecActive();
                            snapshot = last_latency_;
                            emit_latency = true;
                        }
                    }
                    if (emit_latency && observer_.on_latency_metrics) {
                        observer_.on_latency_metrics(snapshot);
                    }
                    return 1;
                }
            );
        }

        if (!aborted_during_tts && !IsBargeInAborted()) {
            std::lock_guard<std::mutex> lock(spoken_mtx_);
            spoken_text_accumulator_ += sentence;
        }

        // 检查所有待发音句子是否已经全部消费并播放完成
        bool queue_empty = false;
        {
            std::lock_guard<std::mutex> lock(tts_mtx_);
            queue_empty = tts_queue_.empty();
        }

        if (queue_empty && !IsBargeInAborted()) {
            const bool hardware_playing = audio_io_ && audio_io_->IsHardwareStreamsEnabled() && audio_io_->IsRunning();
            if (hardware_playing) {
                // 等待扬声器缓冲区内的剩余音频被硬件声卡（Oboe / macOS VoiceProcessingIO）彻底消费完毕
                while (spk_ring_buffer_ && spk_ring_buffer_->available_read() > 0 &&
                       !IsBargeInAborted() && is_running_.load(std::memory_order_acquire) &&
                       audio_io_ && audio_io_->IsRunning()) {
                    {
                        std::lock_guard<std::mutex> lock(tts_mtx_);
                        if (!tts_queue_.empty()) break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(15));
                }
            }
            if (spk_ring_buffer_ && (!hardware_playing || !audio_io_->IsRunning())) {
                spk_ring_buffer_->clear();
            }
            if (audio_io_) {
                audio_io_->ClearSpeakerReference();
            }
            if (!IsBargeInAborted() && state_.load(std::memory_order_acquire) == AgentState::SPEAKING) {
                std::lock_guard<std::mutex> lock(tts_mtx_);
                if (tts_queue_.empty()) {
                    SetState(AgentState::IDLE);
                }
            }
        }
    }
}

/**
 * @brief 闲置监控后台线程：低频（每秒一次）巡检对话静默时长并触发记忆归纳
 */
void AudioAgentPipeline::IdleMonitorWorkerLoop() {
    while (is_running_.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (state_.load(std::memory_order_acquire) == AgentState::IDLE) {
            memory_.MaybeTriggerIdleSummarization(GetCurrentTimeMs());
        }
    }
}

void AudioAgentPipeline::EnqueueTtsSentence(std::string sentence, bool force) {
    if ((!force && IsBargeInAborted()) || sentence.empty()) return;

    {
        std::lock_guard<std::mutex> lock(tts_mtx_);
        tts_queue_.push(std::move(sentence));
    }
    tts_cv_.notify_one();
}

void AudioAgentPipeline::SpeakDirect(const std::string& sentence, const std::string& user_query) {
    if (sentence.empty()) return;

    abort_flag_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(spoken_mtx_);
        spoken_text_accumulator_.clear();
        current_user_query_ = user_query;
        turn_start_affect_ = GetLastAffectiveState();
    }

    EnqueueTtsSentence(sentence);

    if (!user_query.empty() && observer_.on_turn_completed) {
        observer_.on_turn_completed(user_query, sentence, false);
    }
    if (!user_query.empty() && observer_.on_turn_completed_affective) {
        observer_.on_turn_completed_affective(user_query, sentence, false, turn_start_affect_, turn_start_affect_);
    }
}

void AudioAgentPipeline::DispatchAsyncToolCall(const std::string& tool_json) {
    if (observer_.on_tool_call) {
        observer_.on_tool_call(tool_json);
    }
}

} // namespace audio_agent
