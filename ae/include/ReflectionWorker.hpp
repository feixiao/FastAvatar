#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>

namespace avatar_harness {

enum class SilenceMode {
    OFF,
    NORMAL, ///< 默认 30s
    RARE    ///< 默认 90s
};

enum class ReflectionAction {
    SILENT,
    HINT,
    SPEAK
};

struct ReflectionDecision {
    ReflectionAction action{ReflectionAction::SILENT};
    std::string content;
};

/**
 * @brief 锚定 SpeechDone 的后台反思层 (ReflectionWorker)
 *
 * 核心设计：
 * 1. 静默计时起点严格锚定在端侧扬声器真正播完最后一帧的 OnSpeechDone(ts_ms)，
 *    绝不在文本生成完时就开始倒计时；
 * 2. 一旦用户开嗓 (OnUserSpeechStart) 立即重置计时状态；
 * 3. 输出三态决策：SILENT / HINT（注入下轮 TurnEnvelope）/ SPEAK（主动关怀）。
 */
class ReflectionWorker {
public:
    using EvaluatorFn = std::function<ReflectionDecision(int64_t silence_elapsed_ms)>;
    using ProactiveSpeakFn = std::function<void(const std::string& text)>;

    ReflectionWorker() = default;
    ~ReflectionWorker() = default;

    void SetSilenceMode(SilenceMode mode);
    SilenceMode GetSilenceMode() const;

    void SetCustomThresholdMs(int64_t threshold_ms);
    int64_t GetThresholdMs() const;

    void SetEvaluator(EvaluatorFn fn);
    void SetProactiveSpeakCallback(ProactiveSpeakFn cb);

    /// 扬声器真正播完语音时调用，开启静默计时
    void OnSpeechDone(int64_t timestamp_ms);

    /// 用户开嗓或主动打断时调用，立即重置计时器
    void OnUserSpeechStart();

    /// 周期检查（由外部 Tick 或测试驱动），超时且未触发过则执行反思决策
    ReflectionDecision PollSilence(int64_t now_ms);

    /// 获取并消费后台留给下一轮的策略提示
    std::string ConsumePendingHint();

private:
    mutable std::mutex mtx_;
    SilenceMode mode_{SilenceMode::NORMAL};
    int64_t custom_threshold_ms_{0};
    int64_t speech_done_at_ms_{0};
    bool waiting_for_silence_{false};
    bool triggered_for_current_idle_{false};
    std::string pending_hint_;
    EvaluatorFn evaluator_;
    ProactiveSpeakFn on_proactive_speak_;
};

} // namespace avatar_harness
