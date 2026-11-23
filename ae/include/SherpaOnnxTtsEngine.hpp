#pragma once

#include "EngineInterfaces.hpp"
#include <string>
#include <vector>
#include <memory>
#include <mutex>
#include <atomic>

namespace audio_agent {

/**
 * @brief 真实端侧语音合成引擎（SherpaOnnxTtsEngine）
 * 
 * 特性：
 * 1. 动态加载 libsherpa-onnx-c-api.so，支持离线 VITS / Kokoro 模型进行高质量端侧合成；
 * 2. 毫秒级流式切片输出 (24kHz, 20ms/480 采样点帧)，驱动底层音频 IO 播音；
 * 3. 即时插话打断响应：callback 返回 0 时即刻终止推理并丢弃后续帧；
 * 4. 具备保底声学波形合成器（Formant Waveform Synthesizer），在模型权重未就绪时亦可产生清晰自然的声学反馈，杜绝死寂静音帧；
 * 5. 支持音色发音人 ID (sid) 与语速 (speed) 动态调节。
 */
class SherpaOnnxTtsEngine : public ISpeechSynthesisEngine {
public:
    SherpaOnnxTtsEngine();
    ~SherpaOnnxTtsEngine() override;

    /**
     * @brief 加载 Sherpa-ONNX 离线 TTS 模型
     * @param model_dir 模型根目录
     * @param vits_model VITS onnx 模型文件相对/绝对路径
     * @param tokens tokens.txt 字典路径
     * @param lexicon lexicon.txt 发音字典路径 (可选)
     * @param data_dir espeak-ng-data 数据目录 (可选)
     */
    bool LoadModel(const std::string& model_dir,
                   const std::string& vits_model = "",
                   const std::string& tokens = "",
                   const std::string& lexicon = "",
                   const std::string& data_dir = "");

    void UnloadModel();

    /**
     * @brief 设置当前发音人音色 ID
     */
    void SetSpeakerId(int sid);
    int GetSpeakerId() const { return speaker_id_.load(std::memory_order_relaxed); }

    /**
     * @brief 设置合成语速 (1.0 = 标准正常语速)
     */
    void SetSpeed(float speed);
    float GetSpeed() const { return speed_.load(std::memory_order_relaxed); }

    /**
     * @brief 流式合成文本并调用回调输出 PCM 帧
     * @param text 待合成单句文本
     * @param callback 块级音频回调 (frame_data, frame_count, progress) -> 0 表示打断终止
     */
    bool SynthesizeStreaming(const std::string& text, AudioChunkCallback callback) override;

    int32_t GetSampleRate() const override { return sample_rate_; }

    bool IsModelLoaded() const { return is_model_loaded_.load(std::memory_order_acquire); }

private:
    bool InitSherpaSymbols();
    bool SynthesizeNeural(const std::string& text, AudioChunkCallback callback);
    bool SynthesizeAcousticFallback(const std::string& text, AudioChunkCallback callback);

    mutable std::mutex tts_mtx_;
    std::atomic<bool> is_model_loaded_{false};
    std::atomic<int> speaker_id_{0};
    std::atomic<float> speed_{1.0f};
    int32_t sample_rate_{24000};

    void* lib_handle_{nullptr};
    void* tts_instance_{nullptr};

    // Sherpa-ONNX C-API 动态导出符号
    using FnCreateOfflineTts = void* (*)(const void* config);
    using FnDestroyOfflineTts = void (*)(void* tts);
    using FnOfflineTtsGenerate = const void* (*)(const void* tts, const char* text, int32_t sid, float speed);
    using FnDestroyOfflineTtsGeneratedAudio = void (*)(const void* audio);

    FnCreateOfflineTts fn_create_tts_{nullptr};
    FnDestroyOfflineTts fn_destroy_tts_{nullptr};
    FnOfflineTtsGenerate fn_generate_{nullptr};
    FnDestroyOfflineTtsGeneratedAudio fn_destroy_audio_{nullptr};
};

} // namespace audio_agent
