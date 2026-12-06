#include "TinyVocaTtsEngine.hpp"
#include "nlohmann/json.hpp"

#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <chrono>
#include <thread>
#include <atomic>
#include <csignal>
#include <unistd.h>
#include <sys/wait.h>
#include <fcntl.h>

using json = nlohmann::json;

static std::atomic<pid_t> g_player_pid{0};
static std::string g_current_wav_path;
static std::mutex g_player_mtx;

static void StopCurrentPlayback() {
    std::lock_guard<std::mutex> lock(g_player_mtx);
    pid_t pid = g_player_pid.load();
    if (pid > 0) {
        kill(pid, SIGTERM);
        int status = 0;
        waitpid(pid, &status, WNOHANG);
        g_player_pid.store(0);
    }
    if (!g_current_wav_path.empty()) {
        unlink(g_current_wav_path.c_str());
        g_current_wav_path.clear();
    }
}

static bool WriteWav(const std::string& path, const std::vector<float>& samples, int sample_rate) {
    std::ofstream out(path, std::ios::binary);
    if (!out.is_open()) return false;

    int32_t data_size = static_cast<int32_t>(samples.size() * sizeof(int16_t));
    int32_t chunk_size = 36 + data_size;
    int16_t num_channels = 1;
    int32_t byte_rate = sample_rate * num_channels * sizeof(int16_t);
    int16_t block_align = num_channels * sizeof(int16_t);
    int16_t bits_per_sample = 16;

    out.write("RIFF", 4);
    out.write(reinterpret_cast<const char*>(&chunk_size), 4);
    out.write("WAVE", 4);
    out.write("fmt ", 4);
    int32_t subchunk1_size = 16;
    int16_t audio_format = 1; // PCM
    out.write(reinterpret_cast<const char*>(&subchunk1_size), 4);
    out.write(reinterpret_cast<const char*>(&audio_format), 2);
    out.write(reinterpret_cast<const char*>(&num_channels), 2);
    out.write(reinterpret_cast<const char*>(&sample_rate), 4);
    out.write(reinterpret_cast<const char*>(&byte_rate), 4);
    out.write(reinterpret_cast<const char*>(&block_align), 2);
    out.write(reinterpret_cast<const char*>(&bits_per_sample), 2);
    out.write("data", 4);
    out.write(reinterpret_cast<const char*>(&data_size), 4);

    for (float s : samples) {
        if (s > 1.0f) s = 1.0f;
        if (s < -1.0f) s = -1.0f;
        int16_t val = static_cast<int16_t>(s * 32767.0f);
        out.write(reinterpret_cast<const char*>(&val), 2);
    }
    return true;
}

static bool PlayAudioFile(const std::string& wav_path) {
    StopCurrentPlayback();
    std::lock_guard<std::mutex> lock(g_player_mtx);
    g_current_wav_path = wav_path;

    pid_t pid = fork();
    if (pid == 0) {
        // Child: suppress output
        int devnull = open("/dev/null", O_WRONLY);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        close(devnull);
#if defined(__APPLE__)
        execl("/usr/bin/afplay", "afplay", wav_path.c_str(), (char*)nullptr);
#else
        execlp("aplay", "aplay", "-q", wav_path.c_str(), (char*)nullptr);
#endif
        _exit(127);
    } else if (pid > 0) {
        g_player_pid.store(pid);
        int status = 0;
        waitpid(pid, &status, 0);
        g_player_pid.store(0);
        return WIFEXITED(status) && (WEXITSTATUS(status) == 0);
    }
    return false;
}

static void RunDaemon(audio_agent::TinyVocaTtsEngine& engine) {
    json ready_msg = {
        {"event", "ready"},
        {"sample_rate", engine.GetSampleRate()}
    };
    std::cout << ready_msg.dump() << std::endl;

    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty()) continue;
        try {
            json req = json::parse(line);
            std::string cmd = req.value("cmd", "");

            if (cmd == "stop") {
                StopCurrentPlayback();
                json resp = {{"event", "stopped"}};
                std::cout << resp.dump() << std::endl;
            } else if (cmd == "speak") {
                std::string req_id = req.value("id", "");
                std::string text = req.value("text", "");
                std::string voice = req.value("voice", "GIRLFRIEND");
                float speed = req.value("speed", 1.0f);
                bool play_locally = req.value("play", true);

                if (play_locally) {
                    StopCurrentPlayback();
                }

                if (text.empty()) {
                    json resp = {
                        {"event", "done"},
                        {"id", req_id},
                        {"duration_s", 0.0f}
                    };
                    std::cout << resp.dump() << std::endl;
                    continue;
                }

                engine.SetVoice(voice);
                engine.SetSpeed(speed);

                auto t0 = std::chrono::high_resolution_clock::now();
                std::vector<float> audio;
                bool ok = engine.Synthesize(text, audio);
                auto t1 = std::chrono::high_resolution_clock::now();

                if (!ok || audio.empty()) {
                    json resp = {
                        {"event", "error"},
                        {"id", req_id},
                        {"error", "Synthesis failed or yielded no audio"}
                    };
                    std::cout << resp.dump() << std::endl;
                    continue;
                }

                double synth_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
                double duration_s = static_cast<double>(audio.size()) / engine.GetSampleRate();

                char tmp_path[] = "/tmp/avatar_tinyvoca_XXXXXX.wav";
                int fd = mkstemps(tmp_path, 4);
                if (fd >= 0) close(fd);

                WriteWav(tmp_path, audio, engine.GetSampleRate());

                if (!play_locally) {
                    json resp = {
                        {"event", "done"},
                        {"id", req_id},
                        {"wav_path", std::string(tmp_path)},
                        {"synth_ms", synth_ms},
                        {"duration_s", duration_s},
                        {"interrupted", false}
                    };
                    std::cout << resp.dump() << std::endl;
                    continue;
                }

                bool play_ok = PlayAudioFile(tmp_path);
                unlink(tmp_path);

                json resp = {
                    {"event", "done"},
                    {"id", req_id},
                    {"synth_ms", synth_ms},
                    {"duration_s", duration_s},
                    {"interrupted", !play_ok}
                };
                std::cout << resp.dump() << std::endl;
            } else if (cmd == "exit" || cmd == "quit") {
                break;
            }
        } catch (const std::exception& ex) {
            json resp = {
                {"event", "error"},
                {"error", std::string("Malformed JSON: ") + ex.what()}
            };
            std::cout << resp.dump() << std::endl;
        }
    }
}

int main(int argc, char* argv[]) {
    std::string model_dir = "models/tiny-voca-zh";
    std::string voice = "GIRLFRIEND";
    float speed = 1.0f;
    std::string output_file;
    bool daemon_mode = false;
    std::string text;

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--daemon") {
            daemon_mode = true;
        } else if (arg.rfind("--model-dir=", 0) == 0) {
            model_dir = arg.substr(12);
        } else if (arg == "-m" && i + 1 < argc) {
            model_dir = argv[++i];
        } else if (arg.rfind("--voice=", 0) == 0) {
            voice = arg.substr(8);
        } else if (arg == "-v" && i + 1 < argc) {
            voice = argv[++i];
        } else if (arg.rfind("--speed=", 0) == 0) {
            speed = std::stof(arg.substr(8));
        } else if (arg == "-s" && i + 1 < argc) {
            speed = std::stof(argv[++i]);
        } else if (arg.rfind("--output-filename=", 0) == 0) {
            output_file = arg.substr(18);
        } else if (arg == "-o" && i + 1 < argc) {
            output_file = argv[++i];
        } else if (arg == "-h" || arg == "--help") {
            std::cout << "Usage: tiny-voca-tts [options] [text]\n"
                      << "Options:\n"
                      << "  --daemon                 Run persistent JSON daemon over stdin/stdout\n"
                      << "  -m, --model-dir <dir>    Path to tiny-voca-zh model directory (default: models/tiny-voca-zh)\n"
                      << "  -v, --voice <voice>      Voice or persona name (GIRLFRIEND, WHALE, COMPANION, JARVIS, ROASTER)\n"
                      << "  -s, --speed <speed>      Speaking speed multiplier (default: 1.0)\n"
                      << "  -o, --output-filename <file.wav> Output WAV file path\n";
            return 0;
        } else if (!arg.empty() && arg[0] != '-') {
            text = arg;
        }
    }

    audio_agent::TinyVocaTtsEngine engine;
    if (!engine.LoadModel(model_dir)) {
        std::cerr << "[Error] Failed to load TinyVoca model from: " << model_dir << std::endl;
        return 1;
    }

    if (daemon_mode) {
        RunDaemon(engine);
        return 0;
    }

    if (text.empty()) {
        std::cerr << "No text provided. Use --daemon or supply text argument." << std::endl;
        return 2;
    }

    engine.SetVoice(voice);
    engine.SetSpeed(speed);

    std::vector<float> audio;
    auto t0 = std::chrono::high_resolution_clock::now();
    bool ok = engine.Synthesize(text, audio);
    auto t1 = std::chrono::high_resolution_clock::now();

    if (!ok || audio.empty()) {
        std::cerr << "[Error] Synthesis failed." << std::endl;
        return 3;
    }

    double synth_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double duration_s = static_cast<double>(audio.size()) / engine.GetSampleRate();

    std::cout << "Synthesized " << audio.size() << " samples (" << duration_s << "s) in "
              << synth_ms << "ms (RTF: " << (synth_ms / 1000.0 / duration_s) << ")" << std::endl;

    if (!output_file.empty()) {
        if (WriteWav(output_file, audio, engine.GetSampleRate())) {
            std::cout << "Saved audio to " << output_file << std::endl;
        } else {
            std::cerr << "Failed to write WAV to " << output_file << std::endl;
            return 4;
        }
    } else {
        char tmp_path[] = "/tmp/avatar_tinyvoca_cli_XXXXXX.wav";
        int fd = mkstemps(tmp_path, 4);
        if (fd >= 0) close(fd);
        WriteWav(tmp_path, audio, engine.GetSampleRate());
        PlayAudioFile(tmp_path);
        unlink(tmp_path);
    }

    return 0;
}
