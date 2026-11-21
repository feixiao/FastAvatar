#include "Harness.hpp"
#include "EngineInterfaces.hpp"
#include "SherpaOnnxPerceptionEngine.hpp"
#include "platform/PosixFileSystem.hpp"
#include "platform/PosixHttpClient.hpp"
#include "HttpLlmEngine.hpp"

#include <iostream>
#include <string>
#include <vector>
#include <memory>
#include <chrono>
#include <thread>
#include <condition_variable>
#include <mutex>
#include <iomanip>
#include <sstream>
#include <filesystem>
#include <csignal>
#include <atomic>
#include <algorithm>
#include <cctype>
#include <unistd.h>
#include <cstring>
#include <cstdlib>

#if defined(HAVE_LIBEDIT)
  #include <editline/readline.h>
#elif defined(HAVE_READLINE)
  #include <readline/readline.h>
  #include <readline/history.h>
#elif defined(__has_include)
  #if __has_include(<editline/readline.h>)
    #define HAVE_LIBEDIT 1
    #include <editline/readline.h>
  #elif __has_include(<readline/readline.h>)
    #define HAVE_READLINE 1
    #include <readline/readline.h>
    #include <readline/history.h>
  #endif
#endif

namespace fs = std::filesystem;

namespace {

// ANSI Colors for interactive terminal UX
constexpr const char* COLOR_RESET   = "\033[0m";
constexpr const char* COLOR_BOLD    = "\033[1m";
constexpr const char* COLOR_DIM     = "\033[2m";
constexpr const char* COLOR_RED     = "\033[1;31m";
constexpr const char* COLOR_GREEN   = "\033[1;32m";
constexpr const char* COLOR_YELLOW  = "\033[1;33m";
constexpr const char* COLOR_BLUE    = "\033[1;34m";
constexpr const char* COLOR_MAGENTA = "\033[1;35m";
constexpr const char* COLOR_CYAN    = "\033[1;36m";
constexpr const char* COLOR_WHITE   = "\033[1;37m";

std::atomic<bool> g_interrupted{false};
std::shared_ptr<avatar_harness::Harness> g_harness = nullptr;

void SignalHandler(int signum) {
    if (signum == SIGINT) {
        if (g_harness) {
            g_harness->TriggerBargeIn();
        }
        g_interrupted.store(true);
    }
}

// Lightweight Speech Synthesis Mock for text mode (0 hardware overhead)
class CliTtsEngine : public audio_agent::ISpeechSynthesisEngine {
public:
    bool SynthesizeStreaming(const std::string&, audio_agent::ISpeechSynthesisEngine::AudioChunkCallback callback) override {
        std::vector<float> pcm(480, 0.0f);
        return callback(pcm.data(), static_cast<int32_t>(pcm.size()), 1.0f) != 0;
    }
    int32_t GetSampleRate() const override { return 24000; }
};

// Levenshtein distance for fuzzy slash command typo suggestions
int LevenshteinDistance(const std::string& s1, const std::string& s2) {
    const size_t m = s1.size();
    const size_t n = s2.size();
    std::vector<std::vector<int>> dp(m + 1, std::vector<int>(n + 1, 0));
    for (size_t i = 0; i <= m; ++i) dp[i][0] = static_cast<int>(i);
    for (size_t j = 0; j <= n; ++j) dp[0][j] = static_cast<int>(j);
    for (size_t i = 1; i <= m; ++i) {
        for (size_t j = 1; j <= n; ++j) {
            int cost = (s1[i - 1] == s2[j - 1]) ? 0 : 1;
            dp[i][j] = std::min({dp[i - 1][j] + 1, dp[i][j - 1] + 1, dp[i - 1][j - 1] + cost});
        }
    }
    return dp[m][n];
}


// Auto-discovery helper for assets directories
std::string FindExistingDir(const std::vector<std::string>& candidates) {
    for (const auto& c : candidates) {
        if (fs::exists(c) && fs::is_directory(c)) {
            return c;
        }
    }
    return candidates.empty() ? "" : candidates[0];
}

#if defined(HAVE_LIBEDIT) || defined(HAVE_READLINE)
char* SlashCommandGenerator(const char* text, int state) {
    static std::vector<std::string> matches;
    static size_t match_index = 0;
    if (state == 0) {
        matches.clear();
        match_index = 0;
        static const std::vector<std::string> kCommands = {
            "/switch", "/chars", "/skills", "/facts", "/memory", "/clear", "/status", "/help", "/quit", "/exit"
        };
        for (const auto& cmd : kCommands) {
            if (cmd.find(text) == 0) {
                matches.push_back(cmd);
            }
        }
    }
    if (match_index < matches.size()) {
        return strdup(matches[match_index++].c_str());
    }
    return nullptr;
}

char* CharacterArgGenerator(const char* text, int state) {
    static std::vector<std::string> matches;
    static size_t match_index = 0;
    if (state == 0) {
        matches.clear();
        match_index = 0;
        if (g_harness && g_harness->GetCharacterRegistry()) {
            auto chars = g_harness->GetCharacterRegistry()->GetAllCharacters();
            for (size_t i = 0; i < chars.size(); ++i) {
                std::string num = std::to_string(i + 1);
                if (num.find(text) == 0) matches.push_back(num);
                if (chars[i].id.find(text) == 0) matches.push_back(chars[i].id);
                if (chars[i].name.find(text) == 0) matches.push_back(chars[i].name);
            }
        }
    }
    if (match_index < matches.size()) {
        return strdup(matches[match_index++].c_str());
    }
    return nullptr;
}

char** CliAttemptedCompletion(const char* text, int start, int end) {
    (void)end;
    if (rl_line_buffer && rl_line_buffer[0] == '/') {
        rl_attempted_completion_over = 1;
    }

    if (start == 0) {
        return rl_completion_matches(text, SlashCommandGenerator);
    }

    std::string line_so_far(rl_line_buffer, start);
    if (line_so_far.rfind("/switch ", 0) == 0 || line_so_far.rfind("/sw ", 0) == 0 || line_so_far.rfind("/swtich ", 0) == 0) {
        return rl_completion_matches(text, CharacterArgGenerator);
    }

    return nullptr;
}
#endif

bool ReadLineWithHistory(std::string& out_line, const std::string& hist_file) {
#if defined(HAVE_LIBEDIT) || defined(HAVE_READLINE)
    if (isatty(STDIN_FILENO)) {
        // Enclose ANSI escape codes in \001...\002 for exact prompt width calculation
        const char* prompt = "\001\033[1;36m\002[You] > \001\033[0m\002";
        char* raw = readline(prompt);
        if (!raw) {
            return false; // EOF (Ctrl+D)
        }
        out_line = raw;
        free(raw);

        // Trim whitespace
        size_t first = out_line.find_first_not_of(" \t\r\n");
        if (first != std::string::npos) {
            size_t last = out_line.find_last_not_of(" \t\r\n");
            std::string trimmed = out_line.substr(first, last - first + 1);

            // Add non-empty & non-duplicate lines to history
            static std::string s_last_entry;
            if (!trimmed.empty() && trimmed != s_last_entry) {
                add_history(trimmed.c_str());
                s_last_entry = trimmed;
                if (!hist_file.empty()) {
                    write_history(hist_file.c_str());
                }
            }
        }
        return true;
    }
#endif

    std::cout << COLOR_CYAN << "[You] > " << COLOR_RESET << std::flush;
    if (!std::getline(std::cin, out_line)) {
        return false;
    }
    return true;
}

void PrintBanner(const std::string& persona_name, const std::string& persona_id, const std::string& badge,
                 const audio_agent::HttpLlmEngine& llm) {
    std::cout << COLOR_CYAN << "================================================================================" << COLOR_RESET << "\n";
    std::cout << COLOR_BOLD << "  🎙️  FastAvatar Audio Engine (ae) - Command Line Interface (CLI)\n" << COLOR_RESET;
    std::cout << "  运行模式: " << COLOR_GREEN << "纯文字终端交互 (Text-Only Mode)" << COLOR_RESET << " (无硬件麦克风/声卡依赖)\n";
    std::cout << "  当前伴侣: " << COLOR_YELLOW << badge << " " << persona_name << COLOR_RESET 
              << " [" << COLOR_MAGENTA << persona_id << COLOR_RESET << "]\n";
    if (llm.IsConnected()) {
        std::cout << "  推理后端: " << COLOR_GREEN << "⚡ 真实神经大模型" << COLOR_RESET
                  << " (" << COLOR_BOLD << llm.GetActiveModel() << COLOR_RESET 
                  << " @ " << COLOR_CYAN << llm.GetBaseUrl() << COLOR_RESET << ")\n";
    } else {
        std::cout << "  推理后端: " << COLOR_YELLOW << "离线规则仿真" << COLOR_RESET 
                  << " (未连接到 127.0.0.1:1234/11434, 启动 LM Studio 或 Ollama 即可实时生成)\n";
    }
    std::cout << "  交互提示: " << COLOR_GREEN << "[↑/↓]" << COLOR_RESET << " 翻阅历史命令, "
              << COLOR_GREEN << "[Tab]" << COLOR_RESET << " 自动补全指令, "
              << COLOR_WHITE << "/switch" << COLOR_RESET << " 切换人设, "
              << COLOR_WHITE << "/chars" << COLOR_RESET << " 角色列表, "
              << COLOR_WHITE << "/status" << COLOR_RESET << " 状态, "
              << COLOR_WHITE << "/help" << COLOR_RESET << " 帮助, "
              << COLOR_WHITE << "/quit" << COLOR_RESET << " 退出\n";
    std::cout << COLOR_CYAN << "================================================================================" << COLOR_RESET << "\n\n";
}

void PrintHelp() {
    std::cout << COLOR_BOLD << "【可用终端斜杠命令】" << COLOR_RESET << "\n";
    std::cout << "  " << COLOR_CYAN << "/help" << COLOR_RESET << "              显示此帮助信息\n";
    std::cout << "  " << COLOR_CYAN << "/switch <编号|ID|名称>" << COLOR_RESET << "  切换角色人设 (例如: /switch 2, /switch 浅汐, /switch aries_enfp)\n";
    std::cout << "  " << COLOR_CYAN << "/chars" << COLOR_RESET << "             列出所有已装载的角色灵魂 (ID/星座/MBTI/音色)\n";
    std::cout << "  " << COLOR_CYAN << "/skills" << COLOR_RESET << "            列出所有已装载的外部技能\n";
    std::cout << "  " << COLOR_CYAN << "/facts, /memory" << COLOR_RESET << "    查看当前沉淀的长效事实记忆库\n";
    std::cout << "  " << COLOR_CYAN << "/clear" << COLOR_RESET << "             清空当前会话短期轮次上下文\n";
    std::cout << "  " << COLOR_CYAN << "/status" << COLOR_RESET << "            查看当前引擎状态与各项统计指标\n";
    std::cout << "  " << COLOR_CYAN << "/quit, /exit" << COLOR_RESET << "       安全保存记忆并退出程序\n\n";
    std::cout << COLOR_BOLD << "【快捷键与历史记录】" << COLOR_RESET << "\n";
    std::cout << "  - " << COLOR_GREEN << "↑ / ↓ 方向键" << COLOR_RESET << ": 实时翻阅与调用历史输入命令 (支持跨会话自动保存)\n";
    std::cout << "  - " << COLOR_GREEN << "Tab 键" << COLOR_RESET << "      : 自动补全斜杠命令 (如 /sw<Tab>) 及角色编号/名称/ID\n";
    std::cout << "  - " << COLOR_GREEN << "← / → 方向键" << COLOR_RESET << ": 行内快速移动光标并支持就地修改文本\n\n";
    std::cout << COLOR_BOLD << "【大模型连接配置】" << COLOR_RESET << "\n";
    std::cout << "  - 启动参数: --llm-url <url> (默认自动探测 http://127.0.0.1:1234/v1 或 11434)\n";
    std::cout << "  - 指定模型: --model <model_id> (例如: --model qwen2.5-1.5b-instruct)\n";
    std::cout << "  - 强制离线: --mock (强制仅使用离线规则仿真引擎)\n\n";
    std::cout << COLOR_BOLD << "【口语交互特色技巧】" << COLOR_RESET << "\n";
    std::cout << "  - 口语切换角色: \"切换白羊模式\"、\"浅汐在吗\"、\"呼叫金牛\"、\"切换大白\"\n";
    std::cout << "  - 显式口语记忆: \"记住我喜欢喝冰美式\"、\"忘掉咖啡的事\"、\"我喜欢吃什么\"\n";
    std::cout << "  - 动作指令测试: \"往前走两步\"、\"跳个舞\"、\"做个深呼吸\"\n\n";
}

} // namespace

int main(int argc, char* argv[]) {
    std::signal(SIGINT, SignalHandler);

    // Command line argument variables
    bool text_only = true;
    bool single_shot = false;
    std::string single_query = "";
    std::string initial_persona = "aries_enfp";
    std::string chars_dir = "";
    std::string skills_dir = "";
    std::string memory_file = "memory.json";
    bool list_chars_only = false;
    bool list_skills_only = false;
    std::string llm_url = "";
    std::string llm_model = "";
    std::string llm_key = "";
    bool force_mock = false;

    // Parse command line arguments
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            std::cout << "FastAvatar Audio Engine (ae) CLI\n";
            std::cout << "Usage: " << argv[0] << " [options]\n\n";
            std::cout << "Options:\n";
            std::cout << "  -h, --help                 显示本帮助信息并退出\n";
            std::cout << "  -t, --text                 纯文字交互模式 (默认启用, 零音频硬件依赖)\n";
            std::cout << "  -a, --audio                启用音频硬件模式 (开启声卡流式推拉)\n";
            std::cout << "  -q, --query <text>         单次执行指定文本查询并输出响应后退出\n";
            std::cout << "  -p, --persona <id>         指定初始激活角色 (默认: aries_enfp)\n";
            std::cout << "  -c, --characters <dir>     指定角色资源目录 (默认自动探测 assets/characters)\n";
            std::cout << "  -s, --skills <dir>         指定技能资源目录 (默认自动探测 assets/skills)\n";
            std::cout << "  -m, --memory <file>        指定长期记忆存储文件 (默认: memory.json)\n";
            std::cout << "  --list-chars               列出所有已扫描到的角色后退出\n";
            std::cout << "  --list-skills              列出所有已扫描到的技能后退出\n";
            std::cout << "  -u, --llm-url <url>        指定大模型服务地址 (默认自动探测 127.0.0.1:1234/11434)\n";
            std::cout << "  --model <id>               指定大模型 ID (例如: qwen2.5-1.5b-instruct)\n";
            std::cout << "  --api-key <key>            指定大模型 API Key (如有)\n";
            std::cout << "  --mock                     强制使用离线规则仿真引擎\n";
            return 0;
        } else if (arg == "-t" || arg == "--text") {
            text_only = true;
        } else if (arg == "-a" || arg == "--audio") {
            text_only = false;
        } else if ((arg == "-q" || arg == "--query") && i + 1 < argc) {
            single_shot = true;
            single_query = argv[++i];
        } else if ((arg == "-p" || arg == "--persona") && i + 1 < argc) {
            initial_persona = argv[++i];
        } else if ((arg == "-c" || arg == "--characters") && i + 1 < argc) {
            chars_dir = argv[++i];
        } else if ((arg == "-s" || arg == "--skills") && i + 1 < argc) {
            skills_dir = argv[++i];
        } else if ((arg == "-m" || arg == "--memory") && i + 1 < argc) {
            memory_file = argv[++i];
        } else if (arg == "--list-chars" || arg == "--chars") {
            list_chars_only = true;
        } else if (arg == "--list-skills") {
            list_skills_only = true;
        } else if ((arg == "-u" || arg == "--llm-url") && i + 1 < argc) {
            llm_url = argv[++i];
        } else if (arg == "--model" && i + 1 < argc) {
            llm_model = argv[++i];
        } else if (arg == "--api-key" && i + 1 < argc) {
            llm_key = argv[++i];
        } else if (arg == "--mock") {
            force_mock = true;
        }
    }

    // Auto-detect assets directories if not provided
    if (chars_dir.empty()) {
        chars_dir = FindExistingDir({"assets/characters", "../assets/characters", "../../assets/characters"});
    }
    if (skills_dir.empty()) {
        skills_dir = FindExistingDir({"assets/skills", "../assets/skills", "../../assets/skills"});
    }

    // 1. Initialize Posix FileSystem and Native Posix Http Client
    auto fs = std::make_shared<avatar_harness::PosixFileSystem>();
    auto http = std::make_shared<avatar_harness::PosixHttpClient>();

    // 2. Build Pipeline with CLI Persona-aware LLM and Perception Engine
    auto perception = std::make_shared<audio_agent::SherpaOnnxPerceptionEngine>();
    auto tts = std::make_shared<CliTtsEngine>();
    auto pipeline = std::make_shared<audio_agent::AudioAgentPipeline>(perception, nullptr, tts);

    // In text-only mode, explicitly disable hardware audio streams
    if (text_only) {
        pipeline->EnableHardwareAudio(false);
    }

    // 3. Assemble Harness Facade
    auto harness = std::make_shared<avatar_harness::Harness>(fs, http, pipeline);
    g_harness = harness;

    avatar_harness::HarnessConfig cfg;
    cfg.characters_dir = chars_dir;
    cfg.skills_dir = skills_dir;
    cfg.memory_file = memory_file;
    cfg.cloud_enabled = false; // CLI text mode defaults to fast local SLM loop
    cfg.is_offline = true;

    if (!harness->Init(cfg)) {
        std::cerr << COLOR_RED << "[ERROR] Failed to initialize Harness facade!" << COLOR_RESET << std::endl;
        return 1;
    }

    // Configure Real HTTP LLM Engine (LM Studio / Ollama / OpenAI-compatible SSE)
    audio_agent::HttpLlmConfig llm_cfg;
    if (!llm_url.empty()) llm_cfg.base_url = llm_url;
    if (!llm_model.empty()) llm_cfg.model = llm_model;
    if (!llm_key.empty()) llm_cfg.api_key = llm_key;
    llm_cfg.fallback_to_rules = !force_mock;

    auto http_llm = std::make_shared<audio_agent::HttpLlmEngine>(http, llm_cfg, &pipeline->GetPersonaManager());
    if (force_mock) {
        // User explicitly requested mock rules only
    } else {
        http_llm->AutoConnect();
    }
    pipeline->SetLlmEngine(http_llm);

    // Switch to initial persona if specified
    if (!initial_persona.empty()) {
        avatar_harness::CharacterManifest resolved_char;
        if (harness->GetCharacterRegistry()->ResolveCharacter(initial_persona, resolved_char)) {
            pipeline->GetPersonaManager().SetActiveSlot(resolved_char.id);
        } else {
            pipeline->GetPersonaManager().SetActiveSlot(initial_persona);
        }
    }

    // Handle listing flags
    if (list_chars_only) {
        auto chars = harness->GetCharacterRegistry()->GetAllCharacters();
        std::cout << COLOR_BOLD << "已注册的角色列表 (" << chars.size() << " 个):\n" << COLOR_RESET;
        std::cout << "------------------------------------------------------------------------------------------------\n";
        std::cout << std::left << std::setw(6) << "序号"
                  << std::setw(16) << "ID"
                  << std::setw(6) << "Badge"
                  << std::setw(24) << "Name"
                  << std::setw(22) << "Voice"
                  << std::setw(8) << "Rate"
                  << "Triggers\n";
        std::cout << "------------------------------------------------------------------------------------------------\n";
        for (size_t i = 0; i < chars.size(); ++i) {
            const auto& c = chars[i];
            std::string trigs;
            for (size_t k = 0; k < c.triggers.size() && k < 4; ++k) {
                if (k > 0) trigs += ", ";
                trigs += c.triggers[k];
            }
            std::cout << std::left << std::setw(6) << ("[" + std::to_string(i + 1) + "]")
                      << std::setw(16) << c.id
                      << std::setw(6) << c.badge
                      << std::setw(24) << c.name
                      << std::setw(22) << c.voice_tag
                      << std::setw(8) << std::fixed << std::setprecision(2) << c.speech_rate
                      << trigs << "\n";
        }
        std::cout << "------------------------------------------------------------------------------------------------\n";
        return 0;
    }

    if (list_skills_only) {
        auto skills = harness->GetSkillRegistry()->GetAllSkills();
        std::cout << COLOR_BOLD << "已注册的技能列表 (" << skills.size() << " 个):\n" << COLOR_RESET;
        for (const auto& s : skills) {
            std::cout << "  - " << COLOR_GREEN << s.id << COLOR_RESET << " (" << s.name << "): " 
                      << s.description << "\n";
        }
        return 0;
    }

    // Turn synchronization primitives
    std::mutex turn_mtx;
    std::condition_variable turn_cv;
    bool turn_finished = false;
    std::string active_char_name = "小炽";
    std::string active_char_id = initial_persona;
    std::string active_char_badge = "♈";

    auto update_active_char = [&]() {
        auto slot = pipeline->GetPersonaManager().GetActiveSlot();
        active_char_id = slot.id;
        active_char_name = slot.name;
        avatar_harness::CharacterManifest manifest;
        if (harness->GetCharacterRegistry()->GetCharacter(active_char_id, manifest)) {
            active_char_badge = manifest.badge;
        } else {
            active_char_badge = "✨";
        }
    };
    update_active_char();

    // 4. Configure Terminal Pipeline Observer
    audio_agent::PipelineObserver obs;
    bool is_speaking = false;

    obs.on_persona_switched = [&](const std::string& persona_id, const std::string& persona_name) {
        update_active_char();
        std::cout << "\n" << COLOR_YELLOW << "[Persona] 人格切换: " << active_char_badge << " " 
                  << persona_name << " (" << persona_id << ")" << COLOR_RESET << "\n";
    };

    obs.on_tts_sentence_start = [&](const std::string& sentence) {
        if (!is_speaking) {
            std::cout << COLOR_GREEN << "[" << active_char_name << "]" << COLOR_RESET << " " << sentence << std::flush;
            is_speaking = true;
        } else {
            std::cout << sentence << std::flush;
        }
    };

    obs.on_action = [&](const std::string& action_name, const std::string& raw_tag) {
        std::cout << "\n" << COLOR_MAGENTA << "[Action] 触发动画: " << action_name 
                  << " " << raw_tag << COLOR_RESET << std::flush;
    };

    obs.on_action_command = [&](const std::string& action_name, const std::string& direction, float distance) {
        std::cout << "\n" << COLOR_MAGENTA << "[Motion] 运动指令: " << action_name 
                  << " [方向: " << direction << ", 距离: " << distance << "m]" << COLOR_RESET << std::flush;
    };

    obs.on_tool_call = [&](const std::string& tool_json) {
        std::cout << "\n" << COLOR_YELLOW << "[Tool] 工具调用: " << tool_json << COLOR_RESET << std::flush;
    };

    obs.on_turn_completed = [&](const std::string& /*q*/, const std::string& /*a*/, bool /*interrupted*/) {
        std::cout << "\n" << std::flush;
        is_speaking = false;
        {
            std::lock_guard<std::mutex> lk(turn_mtx);
            turn_finished = true;
        }
        turn_cv.notify_all();
    };

    harness->SetObserver(obs);

    // 5. Start Harness Engine
    if (!harness->Start()) {
        std::cerr << COLOR_RED << "[ERROR] Failed to start Harness threads!" << COLOR_RESET << std::endl;
        return 1;
    }

    // 6. Single-shot query execution
    if (single_shot) {
        {
            std::lock_guard<std::mutex> lk(turn_mtx);
            turn_finished = false;
        }
        harness->SubmitQuery(single_query);
        {
            std::unique_lock<std::mutex> lk(turn_mtx);
            turn_cv.wait_for(lk, std::chrono::seconds(30), [&] { return turn_finished; });
        }
        harness->Stop();
        return 0;
    }

    // 7. Interactive REPL Mode
    PrintBanner(active_char_name, active_char_id, active_char_badge, *http_llm);
    // 8. Initialize history and tab completion
    std::string hist_file;
#if defined(HAVE_LIBEDIT) || defined(HAVE_READLINE)
    if (isatty(STDIN_FILENO)) {
        const char* home = std::getenv("HOME");
        if (home) {
            hist_file = std::string(home) + "/.fastavatar_history";
        }
        using_history();
        stifle_history(1000);
        if (!hist_file.empty()) {
            read_history(hist_file.c_str());
        }
        rl_attempted_completion_function = CliAttemptedCompletion;
    }
#endif

    std::string line;
    while (!g_interrupted.load()) {
        if (!ReadLineWithHistory(line, hist_file)) {
            break; // EOF (Ctrl+D)
        }

        // Trim leading and trailing whitespace
        size_t first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) continue;
        size_t last = line.find_last_not_of(" \t\r\n");
        line = line.substr(first, last - first + 1);

        // Slash command parsing
        if (line[0] == '/') {
            std::string cmd;
            std::string arg;
            size_t sp = line.find_first_of(" \t");
            if (sp != std::string::npos) {
                cmd = line.substr(0, sp);
                size_t arg_start = line.find_first_not_of(" \t", sp);
                if (arg_start != std::string::npos) {
                    size_t arg_end = line.find_last_not_of(" \t\r\n");
                    arg = line.substr(arg_start, arg_end - arg_start + 1);
                }
            } else {
                cmd = line;
                // 容错：支持无空格直接跟数字或参数的形式 (如 /switch2, /swtich3, /sw1)
                if ((cmd.rfind("/switch", 0) == 0 && cmd.size() > 7 && std::isdigit(static_cast<unsigned char>(cmd[7]))) ||
                    (cmd.rfind("/swtich", 0) == 0 && cmd.size() > 7 && std::isdigit(static_cast<unsigned char>(cmd[7])))) {
                    arg = cmd.substr(7);
                    cmd = "/switch";
                } else if (cmd.rfind("/sw", 0) == 0 && cmd.size() > 3 && std::isdigit(static_cast<unsigned char>(cmd[3]))) {
                    arg = cmd.substr(3);
                    cmd = "/switch";
                }
            }

            if (cmd == "/quit" || cmd == "/exit" || cmd == "/q") {
                std::cout << COLOR_YELLOW << "正在保存记忆并退出 FastAvatar CLI，再见！" << COLOR_RESET << std::endl;
                break;
            } else if (cmd == "/help" || cmd == "/h" || cmd == "/?") {
                PrintHelp();
                continue;
            } else if (cmd == "/chars" || cmd == "/char") {
                auto chars = harness->GetCharacterRegistry()->GetAllCharacters();
                std::cout << COLOR_BOLD << "当前已装载的角色清单 (输入 /switch <编号|ID|名称> 快速切换):\n" << COLOR_RESET;
                for (size_t i = 0; i < chars.size(); ++i) {
                    const auto& c = chars[i];
                    bool is_active = (c.id == active_char_id);
                    std::cout << "  [" << (i + 1) << "] " << c.badge << " " << COLOR_GREEN << c.name << COLOR_RESET 
                              << " [" << c.id << "]"
                              << (is_active ? (std::string(" ") + COLOR_YELLOW + "(当前使用中)" + COLOR_RESET) : "")
                              << " " << c.description << "\n";
                }
                std::cout << "\n";
                continue;
            } else if (cmd == "/skills" || cmd == "/skill") {
                auto skills = harness->GetSkillRegistry()->GetAllSkills();
                std::cout << COLOR_BOLD << "当前已装载的技能清单:\n" << COLOR_RESET;
                for (const auto& s : skills) {
                    std::cout << "  - " << COLOR_GREEN << s.name << COLOR_RESET 
                              << " [" << s.id << "] " << s.description << "\n";
                }
                std::cout << "\n";
                continue;
            } else if (cmd == "/facts" || cmd == "/fact" || cmd == "/memory" || cmd == "/mem") {
                auto facts = harness->GetMemoryStore()->GetAllFacts();
                std::cout << COLOR_BOLD << "长效记忆事实库 (共 " << facts.size() << " 条):\n" << COLOR_RESET;
                if (facts.empty()) {
                    std::cout << COLOR_DIM << "  (当前暂无沉淀的长效事实，试着对我说：\"记住我喜欢喝热奶茶\")\n" << COLOR_RESET;
                } else {
                    for (size_t idx = 0; idx < facts.size(); ++idx) {
                        std::cout << "  " << (idx + 1) << ". " << COLOR_BLUE << facts[idx].fact_text << COLOR_RESET << "\n";
                    }
                }
                std::cout << "\n";
                continue;
            } else if (cmd == "/clear" || cmd == "/cls") {
                pipeline->GetMemory().ClearTurns();
                std::cout << COLOR_YELLOW << "[Memory] 对话历史上下文已清空。\n" << COLOR_RESET;
                continue;
            } else if (cmd == "/status" || cmd == "/stat" || cmd == "/info") {
                auto slot = pipeline->GetPersonaManager().GetActiveSlot();
                auto stats = http_llm->GetLatestStats();
                std::cout << COLOR_BOLD << "【系统运行状态】\n" << COLOR_RESET;
                std::cout << "  - 活跃角色: " << slot.name << " [" << slot.id << "]\n";
                std::cout << "  - 推荐音色: " << slot.voice_tag << " (语速: " << slot.speech_rate << ")\n";
                std::cout << "  - 推理后端: " << (http_llm->IsConnected() ? (COLOR_GREEN + std::string("⚡ 真实神经大模型") + COLOR_RESET) : (COLOR_YELLOW + std::string("离线规则仿真") + COLOR_RESET)) << "\n";
                std::cout << "  - 活跃模型: " << http_llm->GetActiveModel() << " (" << http_llm->GetBaseUrl() << ")\n";
                if (stats.generated_tokens > 0) {
                    std::cout << "  - 首字延迟: " << stats.ttft_ms << " ms\n";
                    std::cout << "  - 生成速率: " << std::fixed << std::setprecision(1) << stats.tokens_per_second << " tok/s (共 " << stats.generated_tokens << " tokens)\n";
                }
                std::cout << "  - 记忆事实数: " << harness->GetMemoryStore()->GetAllFacts().size() << " 条\n";
                std::cout << "  - 对话轮次数: " << pipeline->GetMemory().GetActiveTurns().size() << " 轮\n";
                std::cout << "  - 硬件音频: " << (text_only ? "已禁用 (纯文字模式)" : "已开启") << "\n\n";
                continue;
            } else if (cmd == "/switch" || cmd == "/swtich" || cmd == "/swicth" || cmd == "/sw") {
                std::string target = arg;
                if (target.empty()) {
                    std::cout << COLOR_YELLOW << "[提示] 请输入要切换的目标角色！" << COLOR_RESET << "\n";
                    std::cout << "用法: " << COLOR_CYAN << "/switch <编号 | 名称 | ID>" << COLOR_RESET << "\n";
                    std::cout << "示例:\n";
                    std::cout << "  /switch 2            (按编号切换至大白)\n";
                    std::cout << "  /switch 浅汐          (按角色名称切换至浅汐)\n";
                    std::cout << "  /switch aries_enfp   (按角色 ID 切换)\n";
                    std::cout << "输入 " << COLOR_WHITE << "/chars" << COLOR_RESET << " 可查看所有角色清单与编号。\n\n";
                    continue;
                }

                std::string resolved_id;
                avatar_harness::CharacterManifest resolved_char;
                bool found = false;

                if (harness->GetCharacterRegistry()->ResolveCharacter(target, resolved_char)) {
                    resolved_id = resolved_char.id;
                    found = true;
                } else {
                    // 检查是否为内置卡槽 (如 butler, companion, roaster)
                    auto slots = pipeline->GetPersonaManager().GetAllSlots();
                    for (const auto& s : slots) {
                        if (s.id == target || s.name == target || s.name.find(target) != std::string::npos) {
                            resolved_id = s.id;
                            found = true;
                            break;
                        }
                        for (const auto& trig : s.triggers) {
                            if (trig == target || trig.find(target) != std::string::npos || target.find(trig) != std::string::npos) {
                                resolved_id = s.id;
                                found = true;
                                break;
                            }
                        }
                        if (found) break;
                    }
                }

                if (!found || !pipeline->GetPersonaManager().SetActiveSlot(resolved_id)) {
                    std::cout << COLOR_RED << "[ERROR] 未找到匹配 '" << target << "' 的角色！" << COLOR_RESET << "\n";
                    std::cout << "输入 " << COLOR_WHITE << "/chars" << COLOR_RESET 
                              << " 查看可用角色清单，支持通过 [编号] (如 /switch 2)、[名称] (如 /switch 浅汐) 或 [ID] (如 /switch aries_enfp) 切换。\n\n";
                } else {
                    pipeline->GetMemory().SetSystemPrompt(pipeline->GetPersonaManager().AssembleSystemPrompt());
                    update_active_char();
                    auto slot = pipeline->GetPersonaManager().GetActiveSlot();
                    std::string conf = slot.confirmation_msg.empty() ? ("你好，我是" + slot.name + "。") : slot.confirmation_msg;
                    
                    std::cout << COLOR_YELLOW << "[Persona] 人格切换: " << active_char_badge << " " 
                              << slot.name << " (" << slot.id << ")" << COLOR_RESET << "\n";

                    // 同步播报确认语并等待完成，避免与 REPL 提示符抢占
                    pipeline->SpeakDirect(conf, "/switch " + resolved_id);
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    while (pipeline->GetState() == audio_agent::AgentState::SPEAKING) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    }
                    std::cout << "\n" << std::flush;
                }
                continue;
            } else {
                // 拦截所有未知斜杠命令，禁止透传给大模型
                std::cout << COLOR_RED << "[ERROR] 未知命令 '" << cmd << "'！" << COLOR_RESET << "\n";
                static const std::vector<std::string> kKnownCommands = {
                    "/switch", "/chars", "/skills", "/facts", "/memory", "/clear", "/status", "/help", "/quit", "/exit"
                };
                int min_dist = 999;
                std::string best_match;
                for (const auto& known : kKnownCommands) {
                    int d = LevenshteinDistance(cmd, known);
                    if (d < min_dist) {
                        min_dist = d;
                        best_match = known;
                    }
                }
                if (min_dist <= 3) {
                    std::cout << COLOR_YELLOW << "💡 提示: 你是否想输入: " << COLOR_CYAN << best_match
                              << (arg.empty() ? "" : (" " + arg)) << COLOR_RESET << "？\n";
                }
                std::cout << "输入 " << COLOR_WHITE << "/help" << COLOR_RESET << " 查看所有可用命令。\n\n";
                continue;
            }
        }

        // Normal dialogue query execution
        {
            std::lock_guard<std::mutex> lk(turn_mtx);
            turn_finished = false;
        }

        harness->SubmitQuery(line);

        // Wait for turn completion with timeout
        {
            std::unique_lock<std::mutex> lk(turn_mtx);
            turn_cv.wait_for(lk, std::chrono::seconds(30), [&] { return turn_finished; });
        }
    }
#if defined(HAVE_LIBEDIT) || defined(HAVE_READLINE)
    if (isatty(STDIN_FILENO) && !hist_file.empty()) {
        write_history(hist_file.c_str());
    }
#endif

    harness->Stop();
    return 0;
}
