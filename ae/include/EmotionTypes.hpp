#pragma once

#include <string>
#include <cstdint>

namespace audio_agent {

/**
 * @brief 离散情绪分类标签 (对齐拟人语音伴侣常见情绪象限)
 */
enum class MoodTag : uint8_t {
    NEUTRAL = 0,    ///< 平和、中立
    HAPPY = 1,      ///< 喜悦、轻松
    EXCITED = 2,    ///< 兴奋、激动
    SAD = 3,        ///< 悲伤、低落
    ANXIOUS = 4,    ///< 焦虑、担忧
    ANGRY = 5,      ///< 愤怒、暴躁
    FRUSTRATED = 6, ///< 挫败、不耐烦（如频繁打断、短语否定）
    TIRED = 7,      ///< 疲惫、无精打采（低能量、长停顿）
    TOUCHED = 8     ///< 感动、温情
};

inline const char* MoodTagToString(MoodTag mood) {
    switch (mood) {
        case MoodTag::NEUTRAL: return "NEUTRAL";
        case MoodTag::HAPPY: return "HAPPY";
        case MoodTag::EXCITED: return "EXCITED";
        case MoodTag::SAD: return "SAD";
        case MoodTag::ANXIOUS: return "ANXIOUS";
        case MoodTag::ANGRY: return "ANGRY";
        case MoodTag::FRUSTRATED: return "FRUSTRATED";
        case MoodTag::TIRED: return "TIRED";
        case MoodTag::TOUCHED: return "TOUCHED";
        default: return "UNKNOWN";
    }
}

inline MoodTag MoodTagFromString(const std::string& str) {
    if (str == "HAPPY") return MoodTag::HAPPY;
    if (str == "EXCITED") return MoodTag::EXCITED;
    if (str == "SAD") return MoodTag::SAD;
    if (str == "ANXIOUS") return MoodTag::ANXIOUS;
    if (str == "ANGRY") return MoodTag::ANGRY;
    if (str == "FRUSTRATED") return MoodTag::FRUSTRATED;
    if (str == "TIRED") return MoodTag::TIRED;
    if (str == "TOUCHED") return MoodTag::TOUCHED;
    return MoodTag::NEUTRAL;
}

/**
 * @brief 多模态连续与离散情绪状态结构体
 */
struct AffectiveState {
    MoodTag mood{MoodTag::NEUTRAL};
    float valence{0.0f};      ///< 情绪效价 [-1.0 (极度负向) ~ +1.0 (极度正向)]
    float arousal{0.4f};      ///< 唤醒度 [0.0 (极度低沉/平缓) ~ 1.0 (极度激动/激烈)]
    float confidence{0.5f};   ///< 判定置信度 [0.0 ~ 1.0]

    // 声学物理特征快照 (Acoustic Prosody)
    float speech_rate_cps{0.0f}; ///< 每秒字符数 (Characters Per Second)
    float energy_rms_db{-50.0f};  ///< RMS 能量分贝
    float pause_ratio{0.0f};     ///< 静音停顿占比 [0.0 ~ 1.0]
    float zcr_variance{0.0f};    ///< 过零率方差 (Jitter Proxy)

    // 交互行为指标 (Behavioral Signals)
    int consecutive_barge_ins{0};
    bool user_expressed_gratitude{false};
    bool user_expressed_complaint{false};

    std::string ToString() const {
        return std::string("Mood=") + MoodTagToString(mood) +
               ", Valence=" + std::to_string(valence).substr(0, 5) +
               ", Arousal=" + std::to_string(arousal).substr(0, 5) +
               ", Conf=" + std::to_string(confidence).substr(0, 5);
    }
};

} // namespace audio_agent
