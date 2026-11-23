#include "TinyVocaTtsEngine.hpp"
#include "onnxruntime/onnxruntime_c_api.h"

#include <iostream>
#include <algorithm>
#include <cmath>
#include <dlfcn.h>
#include <chrono>
#include <thread>
#include <sys/stat.h>

#if defined(__ANDROID__)
#include <android/log.h>
#define LOG_TAG "TinyVocaTtsEngine"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#else
#define LOGI(...) do { std::cerr << "[TinyVocaTtsEngine INFO] "; fprintf(stderr, __VA_ARGS__); std::cerr << std::endl; } while(0)
#define LOGW(...) do { std::cerr << "[TinyVocaTtsEngine WARN] "; fprintf(stderr, __VA_ARGS__); std::cerr << std::endl; } while(0)
#define LOGE(...) do { std::cerr << "[TinyVocaTtsEngine ERROR] "; fprintf(stderr, __VA_ARGS__); std::cerr << std::endl; } while(0)
#endif

namespace audio_agent {

static bool FileExists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

TinyVocaTtsEngine::TinyVocaTtsEngine() {
    SetVoice("GIRLFRIEND");
    InitOrtSymbols();
}

TinyVocaTtsEngine::~TinyVocaTtsEngine() {
    UnloadModel();
    if (lib_handle_) {
        dlclose(lib_handle_);
        lib_handle_ = nullptr;
    }
}

bool TinyVocaTtsEngine::InitOrtSymbols() {
    if (ort_api_) return true;

    const char* lib_candidates[] = {
        "lib/libonnxruntime.dylib",
        "libonnxruntime.dylib",
        "../lib/libonnxruntime.dylib",
        "../../lib/libonnxruntime.dylib",
        "/opt/homebrew/lib/libonnxruntime.dylib",
        "/usr/local/lib/libonnxruntime.dylib",
        "libonnxruntime.so",
        nullptr
    };

    for (int i = 0; lib_candidates[i] != nullptr; i++) {
        lib_handle_ = dlopen(lib_candidates[i], RTLD_NOW | RTLD_GLOBAL);
        if (lib_handle_) {
            break;
        }
    }

    if (!lib_handle_) {
        LOGW("Failed to dlopen libonnxruntime.dylib: %s", dlerror());
        return false;
    }

    auto get_api_base = reinterpret_cast<const OrtApiBase* (*)(void)>(dlsym(lib_handle_, "OrtGetApiBase"));
    if (!get_api_base) {
        LOGE("Failed to find OrtGetApiBase in libonnxruntime: %s", dlerror());
        return false;
    }

    const OrtApiBase* api_base = get_api_base();
    ort_api_base_ = const_cast<void*>(reinterpret_cast<const void*>(api_base));

    const OrtApi* api = api_base->GetApi(ORT_API_VERSION);
    if (!api) {
        // Fallback for runtime versions
        for (int v = 25; v >= 10; v--) {
            api = api_base->GetApi(v);
            if (api) break;
        }
    }

    if (!api) {
        LOGE("Failed to retrieve OrtApi structure from OrtApiBase");
        return false;
    }

    ort_api_ = reinterpret_cast<const void*>(api);
    return true;
}

bool TinyVocaTtsEngine::LoadModel(const std::string& model_dir) {
    std::lock_guard<std::mutex> lock(tts_mtx_);
    UnloadModel();

    if (!InitOrtSymbols() || !ort_api_) {
        LOGE("Cannot load TinyVoca model: ONNX Runtime library unavailable");
        return false;
    }

    const OrtApi* ort = reinterpret_cast<const OrtApi*>(ort_api_);

    std::string base_dir = model_dir;
    if (!FileExists(base_dir + "/model.onnx") && !FileExists(base_dir + "/tiny-voca-zh.onnx")) {
        if (FileExists("models/tiny-voca-zh/model.onnx")) {
            base_dir = "models/tiny-voca-zh";
        } else if (FileExists("/Users/fx/wk/github/tiny-voca-zh/weights/tiny-voca-zh.onnx")) {
            base_dir = "/Users/fx/wk/github/tiny-voca-zh/weights";
        }
    }

    std::string model_path = base_dir + "/model.onnx";
    if (!FileExists(model_path)) {
        model_path = base_dir + "/tiny-voca-zh.onnx";
    }

    std::string config_path = base_dir + "/config.json";
    if (!FileExists(config_path)) {
        config_path = base_dir + "/tiny-voca-zh.json";
    }

    std::string dict_path = base_dir + "/pinyin_dict.json";
    if (!FileExists(dict_path)) {
        dict_path = "/Users/fx/wk/github/tiny-voca-zh/android/app/src/main/assets/pinyin_dict.json";
    }

    if (!FileExists(model_path) || !FileExists(config_path) || !FileExists(dict_path)) {
        LOGE("Missing TinyVoca model assets in %s", base_dir.c_str());
        return false;
    }

    if (!frontend_.Load(config_path, dict_path)) {
        LOGE("Failed to load text frontend assets from %s and %s", config_path.c_str(), dict_path.c_str());
        return false;
    }

    OrtEnv* env = nullptr;
    OrtStatus* status = ort->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "tiny_voca", &env);
    if (status) {
        LOGE("CreateEnv failed: %s", ort->GetErrorMessage(status));
        ort->ReleaseStatus(status);
        return false;
    }
    ort_env_ = env;

    OrtSessionOptions* opts = nullptr;
    (void)ort->CreateSessionOptions(&opts);
    (void)ort->SetIntraOpNumThreads(opts, 2);
    (void)ort->SetSessionGraphOptimizationLevel(opts, ORT_ENABLE_ALL);
    OrtSession* session = nullptr;
    status = ort->CreateSession(env, model_path.c_str(), opts, &session);
    ort->ReleaseSessionOptions(opts);

    if (status) {
        LOGE("CreateSession failed for %s: %s", model_path.c_str(), ort->GetErrorMessage(status));
        ort->ReleaseStatus(status);
        ort->ReleaseEnv(env);
        ort_env_ = nullptr;
        return false;
    }
    ort_session_ = session;

    OrtMemoryInfo* mem_info = nullptr;
    (void)ort->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &mem_info);
    ort_mem_info_ = mem_info;

    is_loaded_.store(true, std::memory_order_release);
    LOGI("Successfully loaded TinyVoca-zh 24kHz neural synthesis engine from %s", model_path.c_str());
    return true;
}

void TinyVocaTtsEngine::UnloadModel() {
    is_loaded_.store(false, std::memory_order_release);
    if (ort_api_) {
        const OrtApi* ort = reinterpret_cast<const OrtApi*>(ort_api_);
        if (ort_mem_info_) {
            ort->ReleaseMemoryInfo(reinterpret_cast<OrtMemoryInfo*>(ort_mem_info_));
            ort_mem_info_ = nullptr;
        }
        if (ort_session_) {
            ort->ReleaseSession(reinterpret_cast<OrtSession*>(ort_session_));
            ort_session_ = nullptr;
        }
        if (ort_env_) {
            ort->ReleaseEnv(reinterpret_cast<OrtEnv*>(ort_env_));
            ort_env_ = nullptr;
        }
    }
}

void TinyVocaTtsEngine::SetVoice(const std::string& voice_name) {
    std::string v = voice_name;
    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) { return std::toupper(c); });
    active_voice_ = v;

    if (v == "GIRLFRIEND" || v == "贴心女友" || v == "SWEET" || v == "F1" || v == "SERENA") {
        active_profile_ = {0, 1.0f, -0.0265f, 1.0f}; // 贴心温柔女友
    } else if (v == "COMPANION" || v == "知心伴侣" || v == "GENTLE" || v == "F2" || v == "VIVIAN" || v == "御姐") {
        active_profile_ = {0, 0.985f, -0.3036f, 0.95f}; // 知心成熟御姐
    } else if (v == "WHALE" || v == "大肥鱼" || v == "鲸鱼娘" || v == "F3" || v == "MIA" || v == "少女") {
        active_profile_ = {0, 1.03f, 0.1165f, 1.20f}; // 灵动少女音
    } else if (v == "JARVIS" || v == "高效幕僚" || v == "WARM" || v == "M1" || v == "UNCLE_FU" || v == "男声") {
        active_profile_ = {1, 1.0f, 0.0710f, 0.95f}; // 沉稳干练男声
    } else if (v == "ROASTER" || v == "毒舌损友") {
        active_profile_ = {1, 1.10f, 0.1000f, 1.10f}; // 活力毒舌男声
    } else {
        active_profile_ = {0, 1.0f, -0.0265f, 1.0f};
    }
}

void TinyVocaTtsEngine::SetSpeed(float speed) {
    if (speed < 0.3f) speed = 0.3f;
    if (speed > 3.0f) speed = 3.0f;
    user_speed_.store(speed, std::memory_order_relaxed);
}

void TinyVocaTtsEngine::SetPitchShift(float shift) {
    user_pitch_shift_.store(shift, std::memory_order_relaxed);
    override_pitch_.store(true, std::memory_order_relaxed);
}

void TinyVocaTtsEngine::SetPitchRange(float range) {
    if (range < 0.2f) range = 0.2f;
    if (range > 3.0f) range = 3.0f;
    user_pitch_range_.store(range, std::memory_order_relaxed);
    override_pitch_.store(true, std::memory_order_relaxed);
}

std::string TinyVocaTtsEngine::GetVoice() const {
    return active_voice_;
}

void TinyVocaTtsEngine::LimitPeak(std::vector<float>& samples, float peak) {
    float loudest = 0.0f;
    for (float s : samples) {
        float a = std::fabs(s);
        if (a > loudest) loudest = a;
    }
    if (loudest > peak && loudest > 0.0f) {
        float scale = peak / loudest;
        for (float& s : samples) {
            s *= scale;
        }
    }
}
bool TinyVocaTtsEngine::SynthesizeSentenceInternal(const std::string& sentence, std::vector<float>& out_audio) {
    if (!is_loaded_.load(std::memory_order_acquire) || !ort_session_ || !ort_api_) {
        return false;
    }

    Phonemized p = frontend_.Phonemize(sentence);
    if (p.ids.size() <= 2) {
        return true; // No speakable tokens
    }

    const OrtApi* ort = reinterpret_cast<const OrtApi*>(ort_api_);
    OrtSession* session = reinterpret_cast<OrtSession*>(ort_session_);
    OrtMemoryInfo* mem_info = reinterpret_cast<OrtMemoryInfo*>(ort_mem_info_);
    int64_t n_tokens = static_cast<int64_t>(p.ids.size());
    int64_t tokens_shape[] = {1, n_tokens};
    OrtValue* tokens_tensor = nullptr;
    (void)ort->CreateTensorWithDataAsOrtValue(
        mem_info, p.ids.data(), p.ids.size() * sizeof(int64_t),
        tokens_shape, 2, ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64, &tokens_tensor);

    OrtValue* stress_tensor = nullptr;
    (void)ort->CreateTensorWithDataAsOrtValue(
        mem_info, p.stress.data(), p.stress.size() * sizeof(int64_t),
        tokens_shape, 2, ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64, &stress_tensor);

    int64_t slot_data[] = {active_profile_.slot};
    int64_t single_shape[] = {1};
    OrtValue* voice_tensor = nullptr;
    (void)ort->CreateTensorWithDataAsOrtValue(
        mem_info, slot_data, sizeof(slot_data),
        single_shape, 1, ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64, &voice_tensor);

    float eff_speed = active_profile_.speed * user_speed_.load(std::memory_order_relaxed);
    float eff_pitch_shift = override_pitch_.load(std::memory_order_relaxed) ?
        user_pitch_shift_.load(std::memory_order_relaxed) : active_profile_.pitch_shift;
    float eff_pitch_range = override_pitch_.load(std::memory_order_relaxed) ?
        user_pitch_range_.load(std::memory_order_relaxed) : active_profile_.pitch_range;

    float speed_data[] = {eff_speed};
    OrtValue* speed_tensor = nullptr;
    (void)ort->CreateTensorWithDataAsOrtValue(
        mem_info, speed_data, sizeof(speed_data),
        single_shape, 1, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &speed_tensor);

    float pitch_shift_data[] = {eff_pitch_shift};
    OrtValue* pitch_shift_tensor = nullptr;
    (void)ort->CreateTensorWithDataAsOrtValue(
        mem_info, pitch_shift_data, sizeof(pitch_shift_data),
        single_shape, 1, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &pitch_shift_tensor);

    float pitch_range_data[] = {eff_pitch_range};
    OrtValue* pitch_range_tensor = nullptr;
    (void)ort->CreateTensorWithDataAsOrtValue(
        mem_info, pitch_range_data, sizeof(pitch_range_data),
        single_shape, 1, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &pitch_range_tensor);
    const char* input_names[] = {"tokens", "stress", "voice", "speed", "pitch_shift", "pitch_range"};
    const OrtValue* input_tensors[] = {tokens_tensor, stress_tensor, voice_tensor, speed_tensor, pitch_shift_tensor, pitch_range_tensor};

    const char* output_names[] = {"audio", "durations"};
    OrtValue* output_tensors[2] = {nullptr, nullptr};

    OrtStatus* status = ort->Run(session, nullptr, input_names, input_tensors, 6, output_names, 2, output_tensors);

    ort->ReleaseValue(tokens_tensor);
    ort->ReleaseValue(stress_tensor);
    ort->ReleaseValue(voice_tensor);
    ort->ReleaseValue(speed_tensor);
    ort->ReleaseValue(pitch_shift_tensor);
    ort->ReleaseValue(pitch_range_tensor);

    if (status) {
        LOGE("TinyVoca inference failed: %s", ort->GetErrorMessage(status));
        ort->ReleaseStatus(status);
        if (output_tensors[0]) ort->ReleaseValue(output_tensors[0]);
        if (output_tensors[1]) ort->ReleaseValue(output_tensors[1]);
        return false;
    }

    float* audio_ptr = nullptr;
    (void)ort->GetTensorMutableData(output_tensors[0], reinterpret_cast<void**>(&audio_ptr));

    OrtTensorTypeAndShapeInfo* shape_info = nullptr;
    (void)ort->GetTensorTypeAndShape(output_tensors[0], &shape_info);
    size_t dim_count = 0;
    (void)ort->GetDimensionsCount(shape_info, &dim_count);
    int64_t dims[4];
    (void)ort->GetDimensions(shape_info, dims, dim_count);
    int64_t n_samples = (dim_count >= 2) ? dims[1] : dims[0];
    if (audio_ptr && n_samples > 0) {
        size_t start_idx = out_audio.size();
        out_audio.insert(out_audio.end(), audio_ptr, audio_ptr + n_samples);
        // Peak limit this sentence
        std::vector<float> sent_view(out_audio.begin() + start_idx, out_audio.end());
        LimitPeak(sent_view, 0.99f);
        std::copy(sent_view.begin(), sent_view.end(), out_audio.begin() + start_idx);
    }

    ort->ReleaseValue(output_tensors[0]);
    if (output_tensors[1]) ort->ReleaseValue(output_tensors[1]);

    return true;
}

bool TinyVocaTtsEngine::Synthesize(const std::string& text, std::vector<float>& out_audio) {
    std::lock_guard<std::mutex> lock(tts_mtx_);
    out_audio.clear();
    std::vector<std::string> sentences = TextFrontend::SplitSentences(text);
    for (const auto& s : sentences) {
        if (!SynthesizeSentenceInternal(s, out_audio)) {
            return false;
        }
    }
    return true;
}

bool TinyVocaTtsEngine::SynthesizeStreaming(const std::string& text, AudioChunkCallback callback) {
    if (text.empty() || !callback) return true;

    std::vector<std::string> sentences = TextFrontend::SplitSentences(text);
    const int CHUNK_SIZE = 480; // 20ms at 24000 Hz

    for (size_t sent_idx = 0; sent_idx < sentences.size(); sent_idx++) {
        std::vector<float> sent_audio;
        {
            std::lock_guard<std::mutex> lock(tts_mtx_);
            if (!SynthesizeSentenceInternal(sentences[sent_idx], sent_audio)) {
                return false;
            }
        }

        if (sent_audio.empty()) continue;

        int total_samples = static_cast<int>(sent_audio.size());
        for (int offset = 0; offset < total_samples; offset += CHUNK_SIZE) {
            int count = std::min(CHUNK_SIZE, total_samples - offset);
            float progress = static_cast<float>(offset + count) / static_cast<float>(total_samples);

            int rc = callback(sent_audio.data() + offset, count, progress);
            if (rc == 0) {
                // Aborted by caller (barge-in interruption)
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(18));
        }
    }

    return true;
}

} // namespace audio_agent
