#include "LockFreeRingBuffer.hpp"
#include "CpuAffinity.hpp"
#include "StreamingSentenceChunker.hpp"
#include "WatchdogAndRepetition.hpp"
#include "ThreeTierMemory.hpp"
#include "FullDuplexAudioIO.hpp"
#include "AudioAgentPipeline.hpp"
#include "MockCloudLlmEngine.hpp"
#include "IntentArbiter.hpp"
#include "SherpaOnnxPerceptionEngine.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <chrono>
#include <vector>
#include <iomanip>
#include <atomic>
#include <thread>
#include <mutex>
#include <condition_variable>

using namespace audio_agent;

static double BenchmarkRingBuffer() {
    constexpr size_t NUM_OPS = 100000;
    LockFreeSPSCRingBuffer<float> rb(4096);
    std::vector<float> in_buf(256, 0.5f);
    std::vector<float> out_buf(256, 0.0f);
    volatile float sink = 0.0f;
    auto start = std::chrono::high_resolution_clock::now();
    for (size_t i = 0; i < NUM_OPS; ++i) {
        rb.write(in_buf.data(), in_buf.size());
        rb.read(out_buf.data(), in_buf.size());
        sink += out_buf[0];
    }
    auto end = std::chrono::high_resolution_clock::now();
    (void)sink;
    auto elapsed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
    return static_cast<double>(elapsed_ns) / static_cast<double>(NUM_OPS);
}

static double BenchmarkIntentArbiter() {
    IntentArbiter arbiter;
    const std::vector<std::string> queries = {
        "播放周杰伦的稻香",
        "明天天气怎么样",
        "定一个明天早上八点的闹钟",
        "播放周杰伦的七里香",
        "暂停播放音乐",
        "调大一点声音",
        "帮我定一个明天早晨七点半的闹钟",
        "给张三打个电话",
        "今天杭州的天气怎么样",
        "今天星期几啊"
    };

    constexpr size_t ITERATIONS = 5000;
    auto start = std::chrono::high_resolution_clock::now();
    for (size_t i = 0; i < ITERATIONS; ++i) {
        const auto& q = queries[i % queries.size()];
        auto res = arbiter.Arbitrate(q);
        (void)res;
    }
    auto end = std::chrono::high_resolution_clock::now();
    auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
    return static_cast<double>(elapsed_us) / static_cast<double>(ITERATIONS);
}

static double BenchmarkSentenceChunker() {
    std::vector<std::string> emitted;
    SentenceChunkerCallbacks callbacks;
    callbacks.on_sentence_ready = [&](const std::string& s) { emitted.push_back(s); };
    callbacks.on_tool_call = [](const std::string&) {};
    callbacks.is_aborted = []() { return false; };

    StreamingSentenceChunker chunker(callbacks);
    std::vector<std::string> tokens = {
        "好", "的", "，", "马", "上", "为", "您", "处", "理", "。",
        "今", "天", "天", "气", "晴", "朗", "，", "气", "温", "二", "十", "二", "度", "。",
        "如", "需", "帮", "助", "请", "随", "时", "唤", "醒", "我", "。"
    };

    constexpr size_t ITERATIONS = 1000;
    auto start = std::chrono::high_resolution_clock::now();
    for (size_t iter = 0; iter < ITERATIONS; ++iter) {
        chunker.Reset();
        for (const auto& tok : tokens) {
            chunker.sputn(tok.data(), static_cast<std::streamsize>(tok.size()));
        }
        chunker.Flush();
    }
    auto end = std::chrono::high_resolution_clock::now();
    (void)emitted.size();
    auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
    size_t total_tokens = ITERATIONS * tokens.size();
    return static_cast<double>(elapsed_us) / static_cast<double>(total_tokens);
}

static double BenchmarkBargeIn() {
    constexpr size_t ITERATIONS = 1000;
    auto mem = std::make_shared<ThreeTierMemory>("系统提示词");
    LockFreeSPSCRingBuffer<float> spk_rb(4096);
    std::vector<float> audio(480, 0.1f);

    auto start = std::chrono::high_resolution_clock::now();
    for (size_t i = 0; i < ITERATIONS; ++i) {
        spk_rb.write(audio.data(), audio.size());
        mem->AddTurn("你好", "这是一段正在朗读中的语音长回复内容", false);

        std::atomic<bool> abort_flag{false};
        abort_flag.store(true, std::memory_order_release);
        spk_rb.clear();
        mem->RollbackLastAssistantTurn("这是一段正在朗读");
    }
    auto end = std::chrono::high_resolution_clock::now();
    (void)mem->GetActiveTurns().size();
    auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
    return static_cast<double>(elapsed_us) / static_cast<double>(ITERATIONS);
}

class FastBenchTtsEngine : public ISpeechSynthesisEngine {
public:
    bool SynthesizeStreaming(const std::string&, AudioChunkCallback callback) override {
        std::vector<float> pcm(480, 0.0f);
        return callback(pcm.data(), static_cast<int32_t>(pcm.size()), 1.0f) != 0;
    }
    int32_t GetSampleRate() const override { return 24000; }
};

class FastBenchPerceptionEngine : public ISpeechPerceptionEngine {
public:
    bool AcceptAudioChunk(const float*, int32_t) override { return false; }
    bool IsEndpointDetected() override { return false; }
    std::string GetRecognizedText(bool) override { return ""; }
    void Reset() override {}
};
class FastOnDeviceLlmEngine : public ILlmEngine {
public:
    bool WarmupPrefix(const std::string&) override { return true; }
    void RollbackTokens(size_t) override {}
    LlmStats GetLatestStats() const override { return {}; }
    void ResponseStream(const std::string&, std::ostream* out_stream) override {
        if (!out_stream) return;
        *out_stream << "好的，";
        out_stream->flush();
        *out_stream << "今天天气晴朗，气温二十二度。";
        out_stream->flush();
    }
};

static double BenchmarkPipelineTurnaround() {
    constexpr size_t ITERATIONS = 50;

    auto perception = std::make_shared<FastBenchPerceptionEngine>();
    auto llm = std::make_shared<FastOnDeviceLlmEngine>();
    auto tts = std::make_shared<FastBenchTtsEngine>();

    std::mutex cv_mtx;
    std::condition_variable cv;
    std::atomic<bool> turn_done{false};

    PipelineObserver observer;
    observer.on_state_changed = [&](AgentState new_state, AgentState old_state) {
        if (old_state != AgentState::IDLE && new_state == AgentState::IDLE) {
            {
                std::lock_guard<std::mutex> lock(cv_mtx);
                turn_done = true;
            }
            cv.notify_one();
        }
    };

    AudioAgentPipeline pipeline(perception, llm, tts, observer);
    pipeline.Start();

    auto start = std::chrono::high_resolution_clock::now();
    for (size_t i = 0; i < ITERATIONS; ++i) {
        {
            std::lock_guard<std::mutex> lock(cv_mtx);
            turn_done = false;
        }
        pipeline.SubmitUserQuery("今天天气怎么样");
        std::unique_lock<std::mutex> lock(cv_mtx);
        cv.wait_for(lock, std::chrono::milliseconds(200), [&]() { return turn_done.load(); });
    }
    auto end = std::chrono::high_resolution_clock::now();
    pipeline.Stop();

    auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
    return static_cast<double>(elapsed_us) / static_cast<double>(ITERATIONS);
}

static double Percentile(std::vector<double> values, double p) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    double idx = (p / 100.0) * static_cast<double>(values.size() - 1);
    size_t lo = static_cast<size_t>(std::floor(idx));
    size_t hi = static_cast<size_t>(std::ceil(idx));
    double frac = idx - static_cast<double>(lo);
    return values[lo] * (1.0 - frac) + values[hi] * frac;
}

static std::vector<float> MakeBenchSpeechFrame(size_t n, float amp, size_t offset) {
    std::vector<float> out(n, 0.0f);
    constexpr float kTwoPi = 6.28318530718f;
    constexpr float kFs = 16000.0f;
    for (size_t i = 0; i < n; ++i) {
        float t = static_cast<float>(i + offset) / kFs;
        out[i] = amp * (0.55f * std::sin(kTwoPi * 500.0f * t) +
                        0.30f * std::sin(kTwoPi * 1200.0f * t) +
                        0.15f * std::sin(kTwoPi * 2400.0f * t));
    }
    return out;
}

class SlowSpeakBenchTtsEngine : public ISpeechSynthesisEngine {
public:
    bool SynthesizeStreaming(const std::string&, AudioChunkCallback cb) override {
        std::vector<float> pcm(480, 0.25f);
        for (int i = 0; i < 40; ++i) {
            if (cb(pcm.data(), static_cast<int32_t>(pcm.size()), static_cast<float>(i + 1) / 40.0f) == 0) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return true;
    }
    int32_t GetSampleRate() const override { return DEFAULT_SPK_SAMPLE_RATE; }
};

static void BenchmarkAcousticBaseline(bool probe_hardware) {
    // 1. VAD compute latency & discrimination confusion matrix
    SherpaOnnxPerceptionEngine vad;
    std::vector<double> vad_us_samples;
    vad_us_samples.reserve(400);

    int speech_tp = 0, speech_total = 0;
    int non_speech_fp = 0, non_speech_total = 0;

    std::vector<float> silence(512, 0.0f);
    std::vector<float> white_noise(512, 0.0f);
    uint32_t rng = 0xCAFEBABEu;
    for (size_t i = 0; i < 512; ++i) {
        rng = rng * 1664525u + 1013904223u;
        white_noise[i] = 0.08f * ((static_cast<float>(rng & 0xFFFFu) / 32768.0f) - 1.0f);
    }
    std::vector<float> click(512, 0.0f);
    click[120] = 0.85f;
    click[121] = -0.80f;

    for (int i = 0; i < 50; ++i) {
        vad.Reset();
        // Non-speech: silence, white noise, impulse click, speaker echo leakage
        auto measure_neg = [&](const std::vector<float>& buf, float ref_rms) {
            vad.SetSpeakerReferenceRms(ref_rms);
            auto t0 = std::chrono::steady_clock::now();
            bool active = vad.AcceptAudioChunk(buf.data(), 512);
            auto t1 = std::chrono::steady_clock::now();
            vad_us_samples.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
            non_speech_total++;
            if (active) non_speech_fp++;
        };
        measure_neg(silence, 0.0f);
        measure_neg(white_noise, 0.0f);
        measure_neg(click, 0.0f);
        auto echo_frame = MakeBenchSpeechFrame(512, 0.08f, static_cast<size_t>(i) * 512);
        measure_neg(echo_frame, 0.35f);

        // Speech positive: normal speech & loud double-talk speech
        vad.Reset();
        vad.SetSpeakerReferenceRms(0.0f);
        auto speech_frame = MakeBenchSpeechFrame(512, 0.18f, static_cast<size_t>(i) * 512);
        auto t0 = std::chrono::steady_clock::now();
        bool active = vad.AcceptAudioChunk(speech_frame.data(), 512);
        auto t1 = std::chrono::steady_clock::now();
        vad_us_samples.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
        speech_total++;
        if (active) speech_tp++;
    }

    // 2. Real-time TTFT, E2E First-Audio & Confirmed Barge-in Onset-to-Mute P50/P95/P99
    constexpr int kTrials = 25;
    std::vector<double> ttft_ms_samples;
    std::vector<double> e2e_audio_ms_samples;
    std::vector<double> barge_in_ms_samples;
    int echo_false_barge_ins = 0;

    auto perception = std::make_shared<SherpaOnnxPerceptionEngine>();
    auto llm = std::make_shared<FastOnDeviceLlmEngine>();
    auto tts = std::make_shared<SlowSpeakBenchTtsEngine>();

    std::mutex mtx;
    std::condition_variable cv;
    bool speaking = false;
    bool barged = false;

    PipelineObserver obs;
    obs.on_state_changed = [&](AgentState next, AgentState) {
        if (next == AgentState::SPEAKING) {
            std::lock_guard<std::mutex> lk(mtx);
            speaking = true;
            cv.notify_all();
        }
    };
    obs.on_barge_in = [&](const std::string&) {
        std::lock_guard<std::mutex> lk(mtx);
        barged = true;
        cv.notify_all();
    };

    AudioAgentPipeline pipeline(perception, llm, tts, obs);
    pipeline.SetBargeInConfirmFrames(3);
    pipeline.Start();

    for (int t = 0; t < kTrials; ++t) {
        {
            std::lock_guard<std::mutex> lk(mtx);
            speaking = false;
            barged = false;
        }
        perception->Reset();
        pipeline.SubmitUserQuery("今天天气怎么样");
        {
            std::unique_lock<std::mutex> lk(mtx);
            cv.wait_for(lk, std::chrono::milliseconds(300), [&]() { return speaking; });
        }
        // Wait briefly for first PCM write & latency snapshot
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        auto m_turn = pipeline.GetLastLatencyMetrics();
        ttft_ms_samples.push_back(m_turn.asr_endpoint_to_first_token_ms);
        e2e_audio_ms_samples.push_back(m_turn.asr_endpoint_to_first_audio_ms);

        // Inject 2 frames of click/noise -> verify zero false barge-in
        pipeline.PushMicAudio(click.data(), click.size());
        pipeline.PushMicAudio(white_noise.data(), white_noise.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        if (barged) {
            echo_false_barge_ins++;
            continue;
        }

        // Inject 3 confirmed user speech frames -> measure onset-to-mute latency
        for (int f = 0; f < 4; ++f) {
            auto sp = MakeBenchSpeechFrame(512, 0.35f, static_cast<size_t>(t * 4 + f) * 512);
            pipeline.PushMicAudio(sp.data(), sp.size());
        }
        {
            std::unique_lock<std::mutex> lk(mtx);
            cv.wait_for(lk, std::chrono::milliseconds(200), [&]() { return barged; });
        }
        auto m_bi = pipeline.GetLastLatencyMetrics();
        barge_in_ms_samples.push_back(m_bi.barge_in_onset_to_mute_ms);
    }
    pipeline.Stop();

    std::cout << "\n--- Acoustic Loop Baseline (P50 / P95 / P99) ---\n";
    std::cout << "VAD Speech TPR:            " << (100.0 * speech_tp / std::max(1, speech_total))
              << "% (" << speech_tp << "/" << speech_total << ")\n";
    std::cout << "VAD Non-Speech FPR:        " << (100.0 * non_speech_fp / std::max(1, non_speech_total))
              << "% (" << non_speech_fp << "/" << non_speech_total << ")\n";
    std::cout << "VAD Frame Compute (us):    P50=" << Percentile(vad_us_samples, 50)
              << "  P95=" << Percentile(vad_us_samples, 95)
              << "  P99=" << Percentile(vad_us_samples, 99) << "\n";
    std::cout << "Turn TTFT (ms):            P50=" << Percentile(ttft_ms_samples, 50)
              << "  P95=" << Percentile(ttft_ms_samples, 95)
              << "  P99=" << Percentile(ttft_ms_samples, 99) << "\n";
    std::cout << "Turn E2E First-Audio (ms): P50=" << Percentile(e2e_audio_ms_samples, 50)
              << "  P95=" << Percentile(e2e_audio_ms_samples, 95)
              << "  P99=" << Percentile(e2e_audio_ms_samples, 99) << "\n";
    std::cout << "Barge-in Onset->Mute (ms): P50=" << Percentile(barge_in_ms_samples, 50)
              << "  P95=" << Percentile(barge_in_ms_samples, 95)
              << "  P99=" << Percentile(barge_in_ms_samples, 99) << "\n";
    std::cout << "Noise/Click False BargeIn: " << echo_false_barge_ins << "/" << kTrials << "\n";

    if (probe_hardware) {
        auto mic_rb = std::make_shared<LockFreeSPSCRingBuffer<float>>(16000 * 2);
        auto spk_rb = std::make_shared<LockFreeSPSCRingBuffer<float>>(24000 * 2);
        FullDuplexAudioIO hw(mic_rb, spk_rb, 16000, 24000);
        hw.EnableHardwareStreams(true);
        bool started = hw.StartStreams();
        bool aec_active = hw.IsHardwareAecActive();
        if (started) {
            // Feed 100ms silent playback buffer to verify live hardware callback activity
            std::vector<float> silent_spk(2400, 0.0f);
            spk_rb->write(silent_spk.data(), silent_spk.size());
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            size_t mic_captured = mic_rb->available_read();
            size_t spk_remaining = spk_rb->available_read();
            hw.StopStreams();
            std::cout << "Hardware Audio Probe:      started=" << (started ? "true" : "false")
                      << "  hardware_aec=" << (aec_active ? "VoiceProcessingIO" : "fallback")
                      << "  mic_frames_250ms=" << mic_captured
                      << "  spk_drained=" << (spk_remaining == 0 ? "true" : "false") << "\n";
        } else {
            std::cout << "Hardware Audio Probe:      started=false (no accessible audio device)\n";
        }
    }
    std::cout << "------------------------------------------------\n";
    std::cout << "METRIC vad_frame_p95_us=" << Percentile(vad_us_samples, 95) << "\n";
    std::cout << "METRIC ttft_p95_ms=" << Percentile(ttft_ms_samples, 95) << "\n";
    std::cout << "METRIC e2e_first_audio_p95_ms=" << Percentile(e2e_audio_ms_samples, 95) << "\n";
    std::cout << "METRIC barge_in_mute_p95_ms=" << Percentile(barge_in_ms_samples, 95) << "\n";
    std::cout << "METRIC vad_fpr_pct=" << (100.0 * non_speech_fp / std::max(1, non_speech_total)) << "\n";
}

int main(int argc, char* argv[]) {
    bool probe_hardware = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--probe-hardware") == 0) {
            probe_hardware = true;
        }
    }

    std::cout << std::fixed << std::setprecision(2);

    double rb_ns = BenchmarkRingBuffer();
    double arbiter_us = BenchmarkIntentArbiter();
    double chunker_us = BenchmarkSentenceChunker();
    double bargein_us = BenchmarkBargeIn();
    double pipeline_us = BenchmarkPipelineTurnaround();

    std::cout << "--- Benchmark Results ---\n";
    std::cout << "Ring Buffer latency: " << rb_ns << " ns/op\n";
    std::cout << "Intent Arbiter latency: " << arbiter_us << " us/query\n";
    std::cout << "Sentence Chunker latency: " << chunker_us << " us/token\n";
    std::cout << "Barge-in Interrupt latency: " << bargein_us << " us/interrupt\n";
    std::cout << "Pipeline Turnaround latency: " << pipeline_us << " us/turn\n";
    std::cout << "-------------------------\n";

    std::cout << "METRIC pipeline_latency_us=" << pipeline_us << "\n";
    std::cout << "METRIC barge_in_latency_us=" << bargein_us << "\n";
    std::cout << "METRIC chunker_latency_us=" << chunker_us << "\n";
    std::cout << "METRIC ring_buffer_ns=" << rb_ns << "\n";
    std::cout << "METRIC intent_arbiter_us=" << arbiter_us << "\n";

    BenchmarkAcousticBaseline(probe_hardware);

    return 0;
}
