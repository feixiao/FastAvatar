#include "SherpaOnnxPerceptionEngine.hpp"
#include "sherpa-onnx/c-api.h"
#include <cmath>
#include <cstring>
#include <fstream>
#include <dlfcn.h>

#if defined(__ANDROID__)
#include <android/log.h>
#define LOG_TAG "SherpaOnnxPerception"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#else
#include <cstdio>
#define LOGI(...) do { printf("[INFO] " __VA_ARGS__); printf("\n"); } while(0)
#define LOGW(...) do { printf("[WARN] " __VA_ARGS__); printf("\n"); } while(0)
#define LOGE(...) do { fprintf(stderr, "[ERROR] " __VA_ARGS__); fprintf(stderr, "\n"); } while(0)
#endif

namespace audio_agent {

SherpaOnnxPerceptionEngine::SherpaOnnxPerceptionEngine() {
    emotion_perceptor_ = std::make_shared<EmotionPerceptor>();
    InitSherpaSymbols();
}

SherpaOnnxPerceptionEngine::~SherpaOnnxPerceptionEngine() {
    UnloadVadModel();
    UnloadModel();
    if (lib_handle_) {
        dlclose(lib_handle_);
        lib_handle_ = nullptr;
    }
}

bool SherpaOnnxPerceptionEngine::InitSherpaSymbols() {
    if (lib_handle_) return true;

#if defined(__ANDROID__)
    const char* candidates[] = {"libsherpa-onnx-c-api.so", nullptr};
#elif defined(__APPLE__)
    const char* candidates[] = {
        "lib/libsherpa-onnx-c-api.dylib",
        "libsherpa-onnx-c-api.dylib",
        "../lib/libsherpa-onnx-c-api.dylib",
        "/opt/homebrew/lib/libsherpa-onnx-c-api.dylib",
        "/usr/local/lib/libsherpa-onnx-c-api.dylib",
        nullptr
    };
#else
    const char* candidates[] = {
        "lib/libsherpa-onnx-c-api.so",
        "libsherpa-onnx-c-api.so",
        "/usr/local/lib/libsherpa-onnx-c-api.so",
        nullptr
    };
#endif

    for (int i = 0; candidates[i] != nullptr; ++i) {
        lib_handle_ = dlopen(candidates[i], RTLD_NOW | RTLD_GLOBAL);
        if (lib_handle_) break;
    }
    if (!lib_handle_) {
        return false;
    }

#define BIND_OPT_SYMBOL(fn, name) \
    fn = reinterpret_cast<decltype(fn)>(dlsym(lib_handle_, name))

    // ASR symbols
    BIND_OPT_SYMBOL(fn_create_recognizer_, "SherpaOnnxCreateOnlineRecognizer");
    BIND_OPT_SYMBOL(fn_destroy_recognizer_, "SherpaOnnxDestroyOnlineRecognizer");
    BIND_OPT_SYMBOL(fn_create_stream_, "SherpaOnnxCreateOnlineStream");
    BIND_OPT_SYMBOL(fn_destroy_stream_, "SherpaOnnxDestroyOnlineStream");
    BIND_OPT_SYMBOL(fn_accept_waveform_, "SherpaOnnxOnlineStreamAcceptWaveform");
    BIND_OPT_SYMBOL(fn_is_ready_, "SherpaOnnxIsOnlineStreamReady");
    BIND_OPT_SYMBOL(fn_decode_, "SherpaOnnxDecodeOnlineStream");
    BIND_OPT_SYMBOL(fn_get_result_, "SherpaOnnxGetOnlineStreamResult");
    BIND_OPT_SYMBOL(fn_destroy_result_, "SherpaOnnxDestroyOnlineRecognizerResult");
    BIND_OPT_SYMBOL(fn_is_endpoint_, "SherpaOnnxOnlineStreamIsEndpoint");
    BIND_OPT_SYMBOL(fn_reset_, "SherpaOnnxOnlineStreamReset");

    // Silero/Ten Neural VAD symbols
    BIND_OPT_SYMBOL(fn_create_vad_, "SherpaOnnxCreateVoiceActivityDetector");
    BIND_OPT_SYMBOL(fn_destroy_vad_, "SherpaOnnxDestroyVoiceActivityDetector");
    BIND_OPT_SYMBOL(fn_vad_accept_waveform_, "SherpaOnnxVoiceActivityDetectorAcceptWaveform");
    BIND_OPT_SYMBOL(fn_vad_detected_, "SherpaOnnxVoiceActivityDetectorDetected");
    BIND_OPT_SYMBOL(fn_vad_reset_, "SherpaOnnxVoiceActivityDetectorReset");
    BIND_OPT_SYMBOL(fn_vad_clear_, "SherpaOnnxVoiceActivityDetectorClear");
#undef BIND_OPT_SYMBOL

    bool has_asr = fn_create_recognizer_ && fn_destroy_recognizer_ && fn_create_stream_ &&
                   fn_destroy_stream_ && fn_accept_waveform_ && fn_is_ready_ &&
                   fn_decode_ && fn_get_result_ && fn_destroy_result_ && fn_is_endpoint_ && fn_reset_;
    bool has_vad = fn_create_vad_ && fn_destroy_vad_ && fn_vad_accept_waveform_ &&
                   fn_vad_detected_ && fn_vad_reset_;
    if (!has_asr && !has_vad) {
        dlclose(lib_handle_);
        lib_handle_ = nullptr;
        return false;
    }

    LOGI("Loaded libsherpa-onnx-c-api (ASR=%d, NeuralVAD=%d)", has_asr ? 1 : 0, has_vad ? 1 : 0);
    return true;
}

void SherpaOnnxPerceptionEngine::UnloadVadModel() {
    std::lock_guard<std::mutex> lock(recognizer_mtx_);
    is_vad_loaded_.store(false, std::memory_order_release);
    if (vad_ && fn_destroy_vad_) {
        fn_destroy_vad_(vad_);
        vad_ = nullptr;
    }
}

bool SherpaOnnxPerceptionEngine::LoadVadModel(const std::string& vad_model_path, float threshold) {
    if (vad_model_path.empty()) {
        UnloadVadModel();
        return false;
    }
    std::ifstream ifs(vad_model_path, std::ios::binary);
    if (!ifs.good()) {
        LOGW("Silero VAD model file not found: %s", vad_model_path.c_str());
        return false;
    }
    if (!InitSherpaSymbols() || !fn_create_vad_ || !fn_vad_accept_waveform_ || !fn_vad_detected_) {
        LOGW("Cannot load Silero VAD model: Sherpa VAD C-API unavailable");
        return false;
    }

    UnloadVadModel();
    std::lock_guard<std::mutex> lock(recognizer_mtx_);

    SherpaOnnxVadModelConfig cfg;
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.silero_vad.model = vad_model_path.c_str();
    cfg.silero_vad.threshold = threshold;
    cfg.silero_vad.min_silence_duration = VAD_SILENCE_THRESHOLD_SEC;
    cfg.silero_vad.min_speech_duration = 0.08f;
    cfg.silero_vad.max_speech_duration = 30.0f;
    cfg.silero_vad.window_size = VAD_FRAME_SIZE_SAMPLES;
    cfg.sample_rate = DEFAULT_MIC_SAMPLE_RATE;
    cfg.num_threads = 1;
    cfg.provider = "cpu";
    cfg.debug = 0;

    vad_ = fn_create_vad_(&cfg, 30.0f);
    if (!vad_) {
        LOGE("Failed to create SherpaOnnxVoiceActivityDetector from %s", vad_model_path.c_str());
        return false;
    }

    is_vad_loaded_.store(true, std::memory_order_release);
    LOGI("SherpaOnnxPerceptionEngine: Silero Neural VAD loaded (%s, threshold=%.2f)",
         vad_model_path.c_str(), threshold);
    return true;
}

void SherpaOnnxPerceptionEngine::UnloadModel() {
    std::lock_guard<std::mutex> lock(recognizer_mtx_);
    is_model_loaded_.store(false, std::memory_order_release);
    endpoint_detected_.store(false, std::memory_order_release);

    if (stream_ && fn_destroy_stream_) {
        fn_destroy_stream_(stream_);
        stream_ = nullptr;
    }
    if (recognizer_ && fn_destroy_recognizer_) {
        fn_destroy_recognizer_(recognizer_);
        recognizer_ = nullptr;
    }
}

bool SherpaOnnxPerceptionEngine::LoadZipformerModel(const std::string& dir_path) {
    if (!InitSherpaSymbols() || !fn_create_recognizer_) {
        LOGW("Cannot load Zipformer model: Sherpa C-API library unavailable");
        return false;
    }

    std::string enc = dir_path + "/encoder-epoch-99-avg-1.int8.onnx";
    std::string dec = dir_path + "/decoder-epoch-99-avg-1.onnx";
    std::string joiner = dir_path + "/joiner-epoch-99-avg-1.int8.onnx";
    std::string tokens = dir_path + "/tokens.txt";

    // 校验四个必要模型权重文件是否存在且有效
    auto file_ok = [](const std::string& f) {
        std::ifstream ifs(f, std::ios::binary);
        return ifs.good();
    };

    if (!file_ok(enc) || !file_ok(dec) || !file_ok(joiner) || !file_ok(tokens)) {
        LOGW("Zipformer model files incomplete in directory: %s", dir_path.c_str());
        return false;
    }

    UnloadModel();

    std::lock_guard<std::mutex> lock(recognizer_mtx_);

    SherpaOnnxOnlineRecognizerConfig config;
    std::memset(&config, 0, sizeof(config));

    // 16kHz 黄金采样率，80 维 Fbank 特征
    config.feat_config.sample_rate = 16000;
    config.feat_config.feature_dim = 80;

    config.model_config.transducer.encoder = enc.c_str();
    config.model_config.transducer.decoder = dec.c_str();
    config.model_config.transducer.joiner = joiner.c_str();
    config.model_config.tokens = tokens.c_str();
    config.model_config.num_threads = 2; // 双核并行
    config.model_config.provider = "cpu";

    config.decoding_method = "greedy_search";
    config.max_active_paths = 4;
    config.enable_endpoint = 1;
    config.rule1_min_trailing_silence = 2.4f;
    config.rule2_min_trailing_silence = VAD_SILENCE_THRESHOLD_SEC; // 静音判定句末落音 (EngineInterfaces.hpp)
    config.rule3_min_utterance_length = 30.0f;

    LOGI("Creating SherpaOnnxOnlineRecognizer with encoder: %s", enc.c_str());
    recognizer_ = fn_create_recognizer_(&config);
    if (!recognizer_) {
        LOGE("Failed to create SherpaOnnxOnlineRecognizer");
        return false;
    }

    stream_ = fn_create_stream_(recognizer_);
    if (!stream_) {
        LOGE("Failed to create SherpaOnnxOnlineStream");
        fn_destroy_recognizer_(recognizer_);
        recognizer_ = nullptr;
        return false;
    }

    model_dir_ = dir_path;
    is_model_loaded_.store(true, std::memory_order_release);
    LOGI("SherpaOnnxPerceptionEngine: Zipformer ASR model successfully loaded and ready!");
    return true;
}

void SherpaOnnxPerceptionEngine::SetModelPath(const std::string& path) {
    if (path.empty()) {
        UnloadVadModel();
        UnloadModel();
        return;
    }
    // Auto-load bundled silero_vad.onnx if present alongside ASR model weights
    std::string silero_candidate = path + "/silero_vad.onnx";
    std::ifstream vad_check(silero_candidate, std::ios::binary);
    if (vad_check.good()) {
        LoadVadModel(silero_candidate, 0.5f);
    }
    LoadZipformerModel(path);
}

void SherpaOnnxPerceptionEngine::SetManualText(const std::string& text) {
    std::lock_guard<std::mutex> lock(recognizer_mtx_);
    manual_text_ = text;
    if (emotion_perceptor_ && !text.empty()) {
        emotion_perceptor_->UpdateRecognizedText(text, true);
    }
    if (!text.empty()) {
        endpoint_detected_.store(true, std::memory_order_release);
    }
}

bool SherpaOnnxPerceptionEngine::EvaluateDspSpeechVad(const float* samples, int32_t count, float& out_score) {
    if (!samples || count <= 0) {
        out_score = 0.0f;
        return false;
    }

    // 1st-order cascade bandpass (300Hz HPF + 3400Hz LPF at 16kHz): isolates human vocal band,
    // rejecting mains/fan rumble (<300Hz) and high-frequency hiss (>3400Hz).
    constexpr float kAlphaHp = 0.8946f;
    constexpr float kAlphaLp = 0.5718f;

    double total_sq = 0.0;
    double band_sq = 0.0;
    float peak = 0.0f;
    int zero_crossings = 0;
    float prev_bp = lp_prev_y_;

    for (int32_t i = 0; i < count; ++i) {
        float x = samples[i];
        total_sq += static_cast<double>(x) * static_cast<double>(x);
        float ax = std::abs(x);
        if (ax > peak) peak = ax;

        float hp = kAlphaHp * (hp_prev_y_ + x - hp_prev_x_);
        hp_prev_x_ = x;
        hp_prev_y_ = hp;

        float bp = lp_prev_y_ + kAlphaLp * (hp - lp_prev_y_);
        lp_prev_y_ = bp;

        band_sq += static_cast<double>(bp) * static_cast<double>(bp);
        if ((bp >= 0.0f && prev_bp < 0.0f) || (bp < 0.0f && prev_bp >= 0.0f)) {
            zero_crossings++;
        }
        prev_bp = bp;
    }

    float total_rms = static_cast<float>(std::sqrt(total_sq / static_cast<double>(count)));
    float band_rms = static_cast<float>(std::sqrt(band_sq / static_cast<double>(count)));
    float band_ratio = (total_sq > 1e-12) ? static_cast<float>(band_sq / total_sq) : 0.0f;
    float zcr = static_cast<float>(zero_crossings) / static_cast<float>(count);
    float crest_factor = (total_rms > 1e-6f) ? (peak / total_rms) : 0.0f;

    // Adaptive noise floor (asymmetric: fast drop on silence, slow rise on stationary noise)
    if (!in_speech_) {
        float clamped = std::min(band_rms, 0.04f);
        float alpha = (clamped < noise_floor_) ? 0.12f : 0.03f;
        noise_floor_ = (1.0f - alpha) * noise_floor_ + alpha * clamped;
    }

    // Base threshold + speaker-reference double-talk echo-leakage margin
    float base_thresh = std::max(0.015f, noise_floor_ * 2.5f);
    float ref_rms = speaker_ref_rms_.load(std::memory_order_acquire);
    float echo_margin = (ref_rms > 0.005f) ? (ref_rms * 0.45f) : 0.0f;
    float effective_thresh = std::max(base_thresh, echo_margin);

    // Speech feature gates:
    // - Energy clears noise floor & speaker echo-leakage gate
    // - Vocal band energy dominance (>= 35% of frame energy)
    // - Voiced/unvoiced speech ZCR window [0.012, 0.36] (rejects white noise ~0.50 & DC thumps)
    // - Crest factor <= 6.5 (rejects short impulsive desk knocks / keyboard clicks)
    bool energy_ok = band_rms > effective_thresh;
    bool band_ok = band_ratio >= 0.35f;
    bool zcr_ok = (zcr >= 0.012f && zcr <= 0.36f);
    bool not_impulse = (crest_factor <= 6.5f);

    float snr_score = std::min(1.0f, band_rms / std::max(effective_thresh * 1.5f, 1e-4f));
    float feature_weight = (band_ok ? 0.4f : 0.0f) + (zcr_ok ? 0.35f : 0.0f) + (not_impulse ? 0.25f : 0.0f);
    out_score = energy_ok ? (snr_score * feature_weight) : (snr_score * 0.25f);

    return energy_ok && band_ok && zcr_ok && not_impulse;
}

bool SherpaOnnxPerceptionEngine::AcceptAudioChunk(const float* samples, int32_t count) {
    float vad_score = 0.0f;
    bool is_voice = false;

    if (is_vad_loaded_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(recognizer_mtx_);
        if (vad_ && fn_vad_accept_waveform_ && fn_vad_detected_) {
            fn_vad_accept_waveform_(vad_, samples, count);
            is_voice = (fn_vad_detected_(vad_) != 0);
            vad_score = is_voice ? 0.95f : 0.05f;
            // Apply double-talk speaker reference guard even on neural VAD during heavy speaker leakage
            float ref_rms = speaker_ref_rms_.load(std::memory_order_acquire);
            if (is_voice && ref_rms > 0.02f) {
                double sum_sq = 0.0;
                for (int32_t i = 0; i < count; ++i) {
                    sum_sq += static_cast<double>(samples[i]) * static_cast<double>(samples[i]);
                }
                float mic_rms = count > 0 ? static_cast<float>(std::sqrt(sum_sq / count)) : 0.0f;
                if (mic_rms < ref_rms * 0.30f) {
                    is_voice = false;
                    vad_score = 0.15f;
                }
            }
        }
    } else {
        is_voice = EvaluateDspSpeechVad(samples, count, vad_score);
    }

    last_vad_score_.store(vad_score, std::memory_order_release);

    if (emotion_perceptor_) {
        emotion_perceptor_->ProcessAudioFrame(samples, count, is_voice || in_speech_);
    }

    if (is_model_loaded_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(recognizer_mtx_);
        if (stream_ && recognizer_) {
            // 将 16kHz PCM 采样点灌入在线解码流
            fn_accept_waveform_(stream_, 16000, samples, count);

            // 驱动声学网络解码前向推理
            while (fn_is_ready_(recognizer_, stream_)) {
                fn_decode_(recognizer_, stream_);
            }

            // 检查端点静音截断
            if (fn_is_endpoint_(recognizer_, stream_) != 0) {
                endpoint_detected_.store(true, std::memory_order_release);
                const auto* r = fn_get_result_(recognizer_, stream_);
                if (r && r->text && strlen(r->text) > 0) {
                    LOGI("Sherpa-onnx neural endpoint detected! Current text: '%s'", r->text);
                }
                if (r) {
                    fn_destroy_result_(r);
                }
            }
        }
    }

    // 辅助 VAD 状态跟踪
    if (is_voice) {
        speech_frames_++;
        silence_frames_ = 0;
        if (speech_frames_ >= 3) {
            in_speech_ = true;
        }
    } else {
        if (in_speech_) {
            silence_frames_++;
            // 根据 VAD_SILENCE_THRESHOLD_SEC 动态计算所需连续静音帧数 (例如 800ms / 32ms = 25 帧)
            constexpr int kEndpointSilenceFrames = static_cast<int>(
                VAD_SILENCE_THRESHOLD_SEC * DEFAULT_MIC_SAMPLE_RATE / VAD_FRAME_SIZE_SAMPLES
            );
            if (silence_frames_ >= kEndpointSilenceFrames) {
                in_speech_ = false;
                endpoint_detected_.store(true, std::memory_order_release);
                speech_frames_ = 0;
                silence_frames_ = 0;
            }
        }
    }

    return is_voice || in_speech_;
}

bool SherpaOnnxPerceptionEngine::IsEndpointDetected() {
    return endpoint_detected_.load(std::memory_order_acquire);
}

std::string SherpaOnnxPerceptionEngine::GetRecognizedText(bool is_final) {
    std::lock_guard<std::mutex> lock(recognizer_mtx_);

    if (!manual_text_.empty() && is_final) {
        std::string res = manual_text_;
        manual_text_.clear();
        endpoint_detected_.store(false, std::memory_order_release);
        if (emotion_perceptor_) {
            emotion_perceptor_->UpdateRecognizedText(res, true);
        }
        return res;
    }

    if (is_model_loaded_.load(std::memory_order_acquire) && recognizer_ && stream_) {
        const auto* r = fn_get_result_(recognizer_, stream_);
        std::string text;
        if (r && r->text) {
            text = r->text;
        }
        if (r) {
            fn_destroy_result_(r);
        }

        if (is_final) {
            endpoint_detected_.store(false, std::memory_order_release);
            last_partial_text_.clear();
            if (!text.empty()) {
                LOGI("Final recognized ASR query emitted: '%s'", text.c_str());
            }
                if (emotion_perceptor_) {
                    emotion_perceptor_->UpdateRecognizedText(text, true);
                }
            return text;
        } else {
            if (!text.empty()) {
                last_partial_text_ = text;
                return text;
            }
                if (emotion_perceptor_) {
                    emotion_perceptor_->UpdateRecognizedText(text, false);
                }
            return in_speech_ ? "正在倾听..." : "";
        }
    }

    if (is_final) {
        endpoint_detected_.store(false, std::memory_order_release);
        return "";
    }
    return in_speech_ ? "正在倾听..." : "";
}

void SherpaOnnxPerceptionEngine::Reset() {
    std::lock_guard<std::mutex> lock(recognizer_mtx_);
    endpoint_detected_.store(false, std::memory_order_release);
    in_speech_ = false;
    speech_frames_ = 0;
    silence_frames_ = 0;
    noise_floor_ = 0.008f;
    hp_prev_x_ = 0.0f;
    hp_prev_y_ = 0.0f;
    lp_prev_y_ = 0.0f;
    last_vad_score_.store(0.0f, std::memory_order_release);
    manual_text_.clear();
    last_partial_text_.clear();

    if (is_vad_loaded_.load(std::memory_order_acquire) && vad_ && fn_vad_reset_) {
        fn_vad_reset_(vad_);
        if (fn_vad_clear_) fn_vad_clear_(vad_);
    }
    if (is_model_loaded_.load(std::memory_order_acquire) && recognizer_ && stream_) {
        fn_reset_(recognizer_, stream_);
    }
    if (emotion_perceptor_) {
        emotion_perceptor_->ResetTurn();
    }
}
AffectiveState SherpaOnnxPerceptionEngine::GetLastAffectiveState() const {
    if (emotion_perceptor_) {
        return emotion_perceptor_->GetAffectiveState();
    }
    return AffectiveState{};
}

void SherpaOnnxPerceptionEngine::NotifyBargeIn() {
    if (emotion_perceptor_) {
        emotion_perceptor_->RecordBargeIn();
    }
}

} // namespace audio_agent
