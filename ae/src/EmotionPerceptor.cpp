#include "EmotionPerceptor.hpp"
#include <cmath>
#include <algorithm>

namespace audio_agent {

// 辅助计算 UTF-8 字符数
static size_t CountUtf8Characters(const std::string& str) {
    size_t count = 0;
    for (size_t i = 0; i < str.size(); ) {
        unsigned char c = static_cast<unsigned char>(str[i]);
        if (c < 0x80) {
            i += 1;
        } else if ((c & 0xE0) == 0xC0) {
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            i += 3;
        } else if ((c & 0xF8) == 0xF0) {
            i += 4;
        } else {
            i += 1;
        }
        count++;
    }
    return count;
}

EmotionPerceptor::EmotionPerceptor() {
    ResetTurn();
}

void EmotionPerceptor::ResetTurn() {
    std::lock_guard<std::mutex> lock(mtx_);
    speech_samples_count_ = 0;
    total_samples_count_ = 0;
    sum_squared_energy_ = 0.0;
    total_zero_crossings_ = 0;
    speech_frames_count_ = 0;
    pause_frames_count_ = 0;
    turn_started_ = false;

    // 保留部分跨轮行为（如用户连续打断），但清除单轮文本语义标记
    user_expressed_gratitude_ = false;
    user_expressed_complaint_ = false;
    user_expressed_sadness_ = false;
    user_expressed_anxiety_ = false;
    last_recognized_text_.clear();

    current_state_ = AffectiveState{};
}

void EmotionPerceptor::SetBaseline(float baseline_energy_db, float baseline_cps) {
    std::lock_guard<std::mutex> lock(mtx_);
    baseline_energy_db_ = baseline_energy_db;
    baseline_cps_ = std::max(baseline_cps, 0.5f);
}

void EmotionPerceptor::ProcessAudioFrame(const float* samples, int32_t count, bool is_voice) {
    if (!samples || count <= 0) return;

    std::lock_guard<std::mutex> lock(mtx_);
    ComputeFrameProsody(samples, count, is_voice);
    EvaluateAffectiveStateLocked();
}

void EmotionPerceptor::ComputeFrameProsody(const float* samples, int32_t count, bool is_voice) {
    if (is_voice) {
        if (!turn_started_) {
            turn_start_time_ = std::chrono::steady_clock::now();
            turn_started_ = true;
        }
        speech_frames_count_++;
        speech_samples_count_ += count;
    } else {
        if (turn_started_) {
            pause_frames_count_++;
        }
    }
    total_samples_count_ += count;

    double frame_sq_energy = 0.0;
    int frame_zero_crossings = 0;

    for (int32_t i = 0; i < count; ++i) {
        float s = samples[i];
        frame_sq_energy += s * s;
        if (i > 0 && ((samples[i - 1] >= 0.0f && s < 0.0f) || (samples[i - 1] < 0.0f && s >= 0.0f))) {
            frame_zero_crossings++;
        }
    }

    sum_squared_energy_ += frame_sq_energy;
    total_zero_crossings_ += frame_zero_crossings;
}

void EmotionPerceptor::AnalyzeLexicalAnchors(const std::string& text) {
    auto contains_any = [&](const std::vector<std::string>& keywords) {
        for (const auto& kw : keywords) {
            if (text.find(kw) != std::string::npos) return true;
        }
        return false;
    };

    // 积极/感谢/愉悦锚点词
    if (contains_any({"谢谢", "太棒", "开心", "真好", "多亏", "哈哈", "点赞", "厉害", "喜欢", "太强", "感谢"})) {
        user_expressed_gratitude_ = true;
    }

    // 抱怨/排斥/焦躁锚点词
    if (contains_any({"烦死", "太慢", "闭嘴", "别说", "听不懂", "服了", "无语", "崩溃", "生气", "真差", "不对", "别吵", "讨厌", "胡说"})) {
        user_expressed_complaint_ = true;
    }

    // 低落/疲惫/哀伤锚点词
    if (contains_any({"好累", "难受", "伤心", "难过", "想哭", "心累", "压力", "委屈", "叹气", "不想动", "唉", "哎"})) {
        user_expressed_sadness_ = true;
    }

    // 焦虑/紧迫/惊慌锚点词
    if (contains_any({"怎么办", "急死", "来不及", "焦虑", "担心", "害怕", "紧张", "慌", "完蛋"})) {
        user_expressed_anxiety_ = true;
    }
}

void EmotionPerceptor::UpdateRecognizedText(const std::string& text, bool is_final) {
    std::lock_guard<std::mutex> lock(mtx_);
    last_recognized_text_ = text;
    AnalyzeLexicalAnchors(text);

    if (is_final && turn_started_ && !text.empty()) {
        auto now = std::chrono::steady_clock::now();
        float duration_sec = std::chrono::duration<float>(now - turn_start_time_).count();
        size_t utf8_chars = CountUtf8Characters(text);
        if (duration_sec > 0.15f) {
            current_state_.speech_rate_cps = static_cast<float>(utf8_chars) / duration_sec;
        }
    }

    EvaluateAffectiveStateLocked();
}

void EmotionPerceptor::RecordBargeIn() {
    std::lock_guard<std::mutex> lock(mtx_);
    consecutive_barge_ins_++;
    EvaluateAffectiveStateLocked();
}

AffectiveState EmotionPerceptor::GetAffectiveState() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return current_state_;
}

void EmotionPerceptor::EvaluateAffectiveStateLocked() {
    float rms = 0.0f;
    if (total_samples_count_ > 0) {
        rms = static_cast<float>(std::sqrt(sum_squared_energy_ / total_samples_count_));
    }
    float energy_db = 20.0f * std::log10(std::max(rms, 1e-5f));
    current_state_.energy_rms_db = energy_db;

    int32_t active_total_frames = speech_frames_count_ + pause_frames_count_;
    float pause_ratio = 0.0f;
    if (active_total_frames > 0) {
        pause_ratio = static_cast<float>(pause_frames_count_) / active_total_frames;
    }
    current_state_.pause_ratio = pause_ratio;
    current_state_.consecutive_barge_ins = consecutive_barge_ins_;
    current_state_.user_expressed_gratitude = user_expressed_gratitude_;
    current_state_.user_expressed_complaint = user_expressed_complaint_;

    float energy_delta = energy_db - baseline_energy_db_;
    float cps_delta = current_state_.speech_rate_cps > 0.0f ? (current_state_.speech_rate_cps - baseline_cps_) : 0.0f;

    // 多模态融合判决
    // 1. 连续打断判定为沮丧/焦躁
    if (consecutive_barge_ins_ >= 2) {
        current_state_.mood = MoodTag::FRUSTRATED;
        current_state_.valence = -0.70f;
        current_state_.arousal = 0.85f;
        current_state_.confidence = 0.90f;
        return;
    }

    // 2. 显式愤怒/抱怨或高能量打断
    if (user_expressed_complaint_ || (consecutive_barge_ins_ >= 1 && energy_delta > 3.0f)) {
        if (energy_delta > 5.0f || cps_delta > 1.0f) {
            current_state_.mood = MoodTag::ANGRY;
            current_state_.valence = -0.80f;
            current_state_.arousal = 0.90f;
            current_state_.confidence = 0.85f;
        } else {
            current_state_.mood = MoodTag::FRUSTRATED;
            current_state_.valence = -0.65f;
            current_state_.arousal = 0.75f;
            current_state_.confidence = 0.80f;
        }
        return;
    }

    // 3. 显式哀伤或低能量/长停顿/低语速
    if (user_expressed_sadness_ || (energy_delta < -6.0f && pause_ratio > 0.30f)) {
        if (user_expressed_sadness_ || energy_delta < -9.0f) {
            current_state_.mood = MoodTag::SAD;
            current_state_.valence = -0.65f;
            current_state_.arousal = 0.25f;
            current_state_.confidence = 0.80f;
        } else {
            current_state_.mood = MoodTag::TIRED;
            current_state_.valence = -0.40f;
            current_state_.arousal = 0.20f;
            current_state_.confidence = 0.75f;
        }
        return;
    }

    // 4. 显式焦虑或高语速+长停顿冲动
    if (user_expressed_anxiety_ || (cps_delta > 1.8f && energy_delta > 2.0f)) {
        current_state_.mood = MoodTag::ANXIOUS;
        current_state_.valence = -0.55f;
        current_state_.arousal = 0.80f;
        current_state_.confidence = 0.80f;
        return;
    }

    // 5. 显式喜悦/赞许
    if (user_expressed_gratitude_) {
        if (energy_delta > 3.0f || cps_delta > 1.0f) {
            current_state_.mood = MoodTag::EXCITED;
            current_state_.valence = 0.85f;
            current_state_.arousal = 0.80f;
            current_state_.confidence = 0.85f;
        } else {
            current_state_.mood = MoodTag::HAPPY;
            current_state_.valence = 0.75f;
            current_state_.arousal = 0.55f;
            current_state_.confidence = 0.85f;
        }
        return;
    }

    // 6. 默认平静/中立
    current_state_.mood = MoodTag::NEUTRAL;
    current_state_.valence = 0.0f;
    current_state_.arousal = 0.40f;
    current_state_.confidence = 0.60f;
}

} // namespace audio_agent
