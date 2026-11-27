#include "ReflectionWorker.hpp"

namespace avatar_harness {

void ReflectionWorker::SetSilenceMode(SilenceMode mode) {
    std::lock_guard<std::mutex> lock(mtx_);
    mode_ = mode;
}

SilenceMode ReflectionWorker::GetSilenceMode() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return mode_;
}

void ReflectionWorker::SetCustomThresholdMs(int64_t threshold_ms) {
    std::lock_guard<std::mutex> lock(mtx_);
    custom_threshold_ms_ = threshold_ms;
}

int64_t ReflectionWorker::GetThresholdMs() const {
    std::lock_guard<std::mutex> lock(mtx_);
    if (custom_threshold_ms_ > 0) return custom_threshold_ms_;
    switch (mode_) {
        case SilenceMode::OFF: return -1;
        case SilenceMode::NORMAL: return 30000;
        case SilenceMode::RARE: return 90000;
    }
    return 30000;
}

void ReflectionWorker::SetEvaluator(EvaluatorFn fn) {
    std::lock_guard<std::mutex> lock(mtx_);
    evaluator_ = std::move(fn);
}

void ReflectionWorker::SetProactiveSpeakCallback(ProactiveSpeakFn cb) {
    std::lock_guard<std::mutex> lock(mtx_);
    on_proactive_speak_ = std::move(cb);
}

void ReflectionWorker::OnSpeechDone(int64_t timestamp_ms) {
    std::lock_guard<std::mutex> lock(mtx_);
    speech_done_at_ms_ = timestamp_ms;
    waiting_for_silence_ = true;
    triggered_for_current_idle_ = false;
}

void ReflectionWorker::OnUserSpeechStart() {
    std::lock_guard<std::mutex> lock(mtx_);
    waiting_for_silence_ = false;
    triggered_for_current_idle_ = false;
}

ReflectionDecision ReflectionWorker::PollSilence(int64_t now_ms) {
    EvaluatorFn eval_fn;
    ProactiveSpeakFn speak_cb;
    int64_t elapsed = 0;

    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!waiting_for_silence_ || triggered_for_current_idle_) {
            return {};
        }
        int64_t threshold = (custom_threshold_ms_ > 0)
            ? custom_threshold_ms_
            : (mode_ == SilenceMode::OFF ? -1 : (mode_ == SilenceMode::RARE ? 90000 : 30000));
        if (threshold < 0) {
            return {};
        }
        elapsed = now_ms - speech_done_at_ms_;
        if (elapsed < threshold) {
            return {};
        }
        triggered_for_current_idle_ = true;
        eval_fn = evaluator_;
        speak_cb = on_proactive_speak_;
    }

    ReflectionDecision decision;
    if (eval_fn) {
        decision = eval_fn(elapsed);
    }

    if (decision.action == ReflectionAction::HINT && !decision.content.empty()) {
        std::lock_guard<std::mutex> lock(mtx_);
        pending_hint_ = decision.content;
    } else if (decision.action == ReflectionAction::SPEAK && !decision.content.empty()) {
        if (speak_cb) {
            speak_cb(decision.content);
        }
    }
    return decision;
}

std::string ReflectionWorker::ConsumePendingHint() {
    std::lock_guard<std::mutex> lock(mtx_);
    std::string out = std::move(pending_hint_);
    pending_hint_.clear();
    return out;
}

} // namespace avatar_harness
