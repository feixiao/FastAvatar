#pragma once

#include "EmotionTypes.hpp"
#include <string>
#include <vector>
#include <mutex>
#include <atomic>
#include <chrono>

namespace audio_agent {

/**
 * @brief 零新增大模型开销的多模态情绪感知器 (EmotionPerceptor)
 * 
 * 核心机制：
 * 1. 32ms 流式 PCM 帧级声学特征提取 (RMS 能量、ZCR 过零率、停顿率)；
 * 2. 结合 ASR 吐字时间戳计算发音语速 (CPS)；
 * 3. 动态 EMA 基线校准 (消除男女/设备拾音灵敏度差异)；
 * 4. 融合文本情绪锚点词（微秒级匹配）与 Barge-in 交互打断行为；
 * 5. 综合计算多维 Valence/Arousal 并映射为 MoodTag。
 */
class EmotionPerceptor {
public:
    EmotionPerceptor();
    ~EmotionPerceptor() = default;

    /**
     * @brief 灌入一帧 16kHz PCM 音频（通常为 512 采样点/32ms）
     * @param samples 音频数据指针
     * @param count 采样点数量
     * @param is_voice 当前帧是否被 VAD 判定为人声
     */
    void ProcessAudioFrame(const float* samples, int32_t count, bool is_voice);

    /**
     * @brief 接收 ASR 转写文本（增量或最终断句）
     * @param text 转写文本内容
     * @param is_final 是否为端点断句最终文本
     */
    void UpdateRecognizedText(const std::string& text, bool is_final);

    /**
     * @brief 记录一次用户打断行为 (Barge-in)
     */
    void RecordBargeIn();

    /**
     * @brief 获取当前多模态综合评估的情绪状态
     */
    AffectiveState GetAffectiveState() const;

    /**
     * @brief 在开启新一轮人机交互时重置当前轮次统计量（保留个人基线）
     */
    void ResetTurn();

    /**
     * @brief 手动校准个人声学基线
     */
    void SetBaseline(float baseline_energy_db, float baseline_cps);

private:
    void ComputeFrameProsody(const float* samples, int32_t count, bool is_voice);
    void EvaluateAffectiveStateLocked();
    void AnalyzeLexicalAnchors(const std::string& text);

private:
    mutable std::mutex mtx_;

    // 个人动态基线 (EMA 平滑)
    float baseline_energy_db_{-28.0f};
    float baseline_cps_{3.5f};

    // 当前轮次声学统计
    int64_t speech_samples_count_{0};
    int64_t total_samples_count_{0};
    double sum_squared_energy_{0.0};
    int64_t total_zero_crossings_{0};
    int32_t speech_frames_count_{0};
    int32_t pause_frames_count_{0};
    std::chrono::steady_clock::time_point turn_start_time_;
    bool turn_started_{false};

    // 交互行为与文本语义
    int consecutive_barge_ins_{0};
    bool user_expressed_gratitude_{false};
    bool user_expressed_complaint_{false};
    bool user_expressed_sadness_{false};
    bool user_expressed_anxiety_{false};
    std::string last_recognized_text_;

    // 最终输出缓存
    AffectiveState current_state_;
};

} // namespace audio_agent
