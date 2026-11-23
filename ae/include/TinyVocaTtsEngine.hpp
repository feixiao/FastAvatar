#pragma once

#include "EngineInterfaces.hpp"
#include "TextFrontend.hpp"

#include <string>
#include <vector>
#include <memory>
#include <mutex>
#include <atomic>

namespace audio_agent {

struct VoiceProfile {
    int64_t slot{0};           // 0: female base, 1: male base
    float speed{1.0f};
    float pitch_shift{0.0f};
    float pitch_range{1.0f};
};

class TinyVocaTtsEngine : public ISpeechSynthesisEngine {
public:
    TinyVocaTtsEngine();
    ~TinyVocaTtsEngine() override;

    // Load tiny-voca-zh model.onnx + config.json + pinyin_dict.json from directory
    bool LoadModel(const std::string& model_dir = "models/tiny-voca-zh");
    void UnloadModel();
    bool IsModelLoaded() const { return is_loaded_.load(std::memory_order_acquire); }

    // Voice & prosody configuration
    void SetVoice(const std::string& voice_name);
    void SetSpeed(float speed);
    void SetPitchShift(float shift);
    void SetPitchRange(float range);

    std::string GetVoice() const;
    float GetSpeed() const { return user_speed_.load(std::memory_order_relaxed); }

    // ISpeechSynthesisEngine implementation (24kHz streaming synthesis)
    bool SynthesizeStreaming(const std::string& text, AudioChunkCallback callback) override;
    int32_t GetSampleRate() const override { return 24000; }

    // Direct synthesis to in-memory float PCM buffer
    bool Synthesize(const std::string& text, std::vector<float>& out_audio);

    static void LimitPeak(std::vector<float>& samples, float peak = 0.99f);

private:
    bool InitOrtSymbols();
    bool SynthesizeSentenceInternal(const std::string& sentence, std::vector<float>& out_audio);

    void* lib_handle_{nullptr};
    void* ort_api_base_{nullptr};
    const void* ort_api_{nullptr};
    void* ort_env_{nullptr};
    void* ort_session_{nullptr};
    void* ort_mem_info_{nullptr};

    std::atomic<bool> is_loaded_{false};
    std::mutex tts_mtx_;

    TextFrontend frontend_;
    std::string active_voice_{"GIRLFRIEND"};
    VoiceProfile active_profile_;
    std::atomic<float> user_speed_{1.0f};
    std::atomic<float> user_pitch_shift_{0.0f};
    std::atomic<float> user_pitch_range_{1.0f};
    std::atomic<bool> override_pitch_{false};
};

} // namespace audio_agent
