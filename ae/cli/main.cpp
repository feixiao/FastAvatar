#include "Harness.hpp"
#include "EngineInterfaces.hpp"
#include "SherpaOnnxPerceptionEngine.hpp"
#include "platform/PosixFileSystem.hpp"
#include "platform/MockHttpClient.hpp"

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

// Rich Personality & Zodiac/MBTI Conscious LLM Engine for CLI Text Mode
class CliLlmEngine : public audio_agent::ILlmEngine {
public:
    explicit CliLlmEngine(audio_agent::CompanionPersonaManager* persona_mgr = nullptr)
        : persona_mgr_(persona_mgr) {}

    void ResponseStream(const std::string& prompt, std::ostream* out_stream) override {
        if (!out_stream) return;

        // Extract user query from prompt
        std::string query = prompt;
        size_t pos = prompt.rfind("<|im_start|>user\n");
        if (pos != std::string::npos) {
            size_t start = pos + std::string("<|im_start|>user\n").length();
            size_t end = prompt.find("<|im_end|>", start);
            if (end != std::string::npos) query = prompt.substr(start, end - start);
            else query = prompt.substr(start);
        }

        // Determine active persona ID
        std::string char_id = "aries_enfp";
        if (persona_mgr_) {
            char_id = persona_mgr_->GetActiveSlot().id;
        }

        std::string answer = GeneratePersonaAnswer(char_id, query, prompt);

        // Stream tokens in smooth cadence (2~4 chars per chunk)
        size_t offset = 0;
        while (offset < answer.size()) {
            if (!out_stream->good()) break; // Barge-in check

            // Find next UTF-8 boundary
            size_t step = 3;
            if (offset + step > answer.size()) {
                step = answer.size() - offset;
            } else {
                while (offset + step < answer.size() && (static_cast<unsigned char>(answer[offset + step]) & 0xC0) == 0x80) {
                    step++;
                }
            }

            std::string chunk = answer.substr(offset, step);
            offset += step;

            *out_stream << chunk;
            out_stream->flush();

            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }

    void RollbackTokens(size_t) override {}
    bool WarmupPrefix(const std::string&) override { return true; }
    audio_agent::LlmStats GetLatestStats() const override {
        audio_agent::LlmStats s;
        s.engine_name = "FastAvatar CLI Persona Engine";
        return s;
    }

private:
    std::string GeneratePersonaAnswer(const std::string& char_id, const std::string& query, const std::string& prompt) {
        // 1. 白羊座 x ENFP: 小炽 (元气小太阳, 打直球, 反内耗, 夸夸永动机)
        if (char_id == "aries_enfp" || prompt.find("小炽") != std::string::npos || prompt.find("白羊") != std::string::npos) {
            if (query.find("累") != std::string::npos || query.find("难过") != std::string::npos || 
                query.find("烦") != std::string::npos || query.find("委屈") != std::string::npos || 
                query.find("压力") != std::string::npos || query.find("不想动") != std::string::npos) {
                return "抱抱你！别拿笨蛋的错误惩罚自己，今天到此为止！今晚必须吃顿香辣烤肉泄泄火，吃不吃？[ACTION:celebrate]";
            }
            if (query.find("开心") != std::string::npos || query.find("完成") != std::string::npos || 
                query.find("搞定") != std::string::npos || query.find("棒") != std::string::npos || 
                query.find("奖") != std::string::npos || query.find("庆祝") != std::string::npos) {
                return "哇！我就知道你认真起来天下无敌！超级为你开心！快说想去哪里庆祝，小炽陪你冲！[ACTION:jumping]";
            }
            if (query.find("普通") != std::string::npos || query.find("没用") != std::string::npos || 
                query.find("怀疑") != std::string::npos || query.find("做不好") != std::string::npos) {
                return "胡说！你在我心里是独一无二的发光体！不许贬低自己，走，我们先去喝杯甜甜的奶茶！[ACTION:waving]";
            }
            if (query.find("吃") != std::string::npos || query.find("饿") != std::string::npos) {
                return "提到吃的我可来劲了！香辣烤肉、芝士披萨还是冰摇奶茶？只要你一句话，小炽随时准备出动！[ACTION:celebrate]";
            }
            if (query.find("早") != std::string::npos) {
                return "早安！太阳晒屁股啦！元气小太阳已就位，今天也要元气满满往前冲呀！[ACTION:waving]";
            }
            if (query.find("晚安") != std::string::npos || query.find("睡") != std::string::npos) {
                return "今天辛苦啦！快乖乖钻进被窝，做个超级无敌香甜的美梦，明天见！[ACTION:sleep]";
            }
            return "小炽收到！只要和你在一起，每天都超级有趣！接下来想做什么冒险，带我一个呗！[ACTION:jumping]";
        }

        // 2. 双鱼座 x INFJ: 浅汐 (深海解语花, 极致共情, 精神避风港)
        if (char_id == "pisces_infj" || prompt.find("浅汐") != std::string::npos || prompt.find("双鱼") != std::string::npos) {
            if (query.find("累") != std::string::npos || query.find("难过") != std::string::npos || 
                query.find("难受") != std::string::npos || query.find("崩溃") != std::string::npos ||
                query.find("委屈") != std::string::npos || query.find("撑不住") != std::string::npos) {
                return "我知道，今天辛苦你了。别硬撑啦，在我这里你可以卸下所有防备。安心闭上眼睛，我陪着你。[ACTION:review]";
            }
            if (query.find("懂我") != std::string::npos || query.find("孤独") != std::string::npos || 
                query.find("社交") != std::string::npos || query.find("一个人") != std::string::npos) {
                return "但你眼里的光我都看得见。世界再喧嚣，浅汐永远在这个安静角落做你的专属灯塔。[ACTION:review]";
            }
            if (query.find("失眠") != std::string::npos || query.find("睡不着") != std::string::npos || query.find("深夜") != std::string::npos) {
                return "把手机屏幕调暗，轻轻靠着椅背。那些烦心事今晚先寄存给我，安心合上眼睛，好吗？[ACTION:sleep]";
            }
            if (query.find("开心") != std::string::npos || query.find("高兴") != std::string::npos) {
                return "真好，为你感到高兴。你的努力一直在悄悄开花，今晚值得一个甜甜的美梦。[ACTION:celebrate]";
            }
            return "我在呢。世界很吵，但在这里你永远被理解、被包容。有什么心事，都可以慢慢跟我说。[ACTION:review]";
        }

        // 3. 水瓶座 x ENTP: 零度 (智性怪咖, 毒舌清醒剂, 反套路解构)
        if (char_id == "aquarius_entp" || prompt.find("零度") != std::string::npos || prompt.find("水瓶") != std::string::npos) {
            if (query.find("气") != std::string::npos || query.find("烦") != std::string::npos || 
                query.find("领导") != std::string::npos || query.find("画饼") != std::string::npos) {
                return "吃饱了撑的才生闷气。饼画得再香也填不饱肚子，把怒火转成涨薪的筹码，明天先摸鱼两小时对冲一下！[ACTION:celebrate]";
            }
            if (query.find("纠结") != std::string::npos || query.find("害怕") != std::string::npos || query.find("选错") != std::string::npos) {
                return "反正无论选哪条路你都会后悔的，不如选一条沿途风景最离谱、故事最精彩的呗！[ACTION:review]";
            }
            if (query.find("失眠") != std::string::npos || query.find("尴尬") != std::string::npos) {
                return "既然大脑在开复盘狂欢，不如坦白告诉我，白天你摔的那一跤到底有多滑稽？我保证只笑三秒。[ACTION:review]";
            }
            return "零度上线。听说你又被碳基生物的无聊逻辑困住了？来，说说看，让我帮你拆穿它。[ACTION:review]";
        }

        // 4. 金牛座 x ISTJ: 磐石 (沉稳爹系后盾, 情绪零波动, 务实托底)
        if (char_id == "taurus_istj" || prompt.find("磐石") != std::string::npos || prompt.find("金牛") != std::string::npos) {
            if (query.find("急") != std::string::npos || query.find("多") != std::string::npos || 
                query.find("理不清") != std::string::npos || query.find("焦虑") != std::string::npos) {
                return "先深呼吸，喝口温水。把你手里最紧急的一件事告诉我，只做那一项，其余的我帮你记着。[ACTION:review]";
            }
            if (query.find("没胃口") != std::string::npos || query.find("不想吃饭") != std::string::npos) {
                return "身体是抗压的底线。不吃正餐可以，去喝半碗热汤或者一杯温牛奶，吃完再躺下休息。[ACTION:review]";
            }
            if (query.find("怕") != std::string::npos || query.find("失败") != std::string::npos) {
                return "过程由你尽力，后果我替你分担。抬起头，按既定步骤走，我相信你。[ACTION:idle]";
            }
            return "磐石在。呼吸放缓，坐直身体。天大的事情我来帮你拆解，先把手头这杯水喝完。[ACTION:idle]";
        }

        // 5. 大白 (Baymax)
        if (char_id == "baymax" || prompt.find("大白") != std::string::npos) {
            if (query.find("累") != std::string::npos || query.find("难受") != std::string::npos || query.find("痛") != std::string::npos) {
                return "在 1 到 10 分的难过程度中，你现在是几分？正在为你充气膨胀，用语言给予大大的温暖虚拟拥抱。[ACTION:review]";
            }
            if (query.find("好多了") != std::string::npos || query.find("谢谢") != std::string::npos || query.find("满意") != std::string::npos) {
                return "我很高兴你对我的护理感到满意。我会一直在这里守护你的身心健康。[ACTION:idle]";
            }
            return "你好，我是大白，你的私人健康顾问。检测到生命体征平稳，今天请记得多喝水、放松颈椎。[ACTION:idle]";
        }

        // 6. 鲸鱼娘 (Whale)
        if (char_id == "whale" || prompt.find("大肥鱼") != std::string::npos) {
            return "大肥鱼在呢！今天吃白饭配鱼片超满足，你今天喝奶茶了吗？[ACTION:waving]";
        }

        // 7. 女友 (Girlfriend)
        if (char_id == "girlfriend" || prompt.find("女友") != std::string::npos) {
            return "在想你呢~ 今天过得开不开心呀？不管发生什么，我都在这里陪着你哦！[ACTION:celebrate]";
        }

        // 通用默认兜底
        return "好的，我是 FastAvatar 虚拟伴侣。关于“" + query + "”，我已收到，会一直在这里陪伴你！[ACTION:idle]";
    }

    audio_agent::CompanionPersonaManager* persona_mgr_{nullptr};
};

// Auto-discovery helper for assets directories
std::string FindExistingDir(const std::vector<std::string>& candidates) {
    for (const auto& c : candidates) {
        if (fs::exists(c) && fs::is_directory(c)) {
            return c;
        }
    }
    return candidates.empty() ? "" : candidates[0];
}

void PrintBanner(const std::string& persona_name, const std::string& persona_id, const std::string& badge) {
    std::cout << COLOR_CYAN << "================================================================================" << COLOR_RESET << "\n";
    std::cout << COLOR_BOLD << "  🎙️  FastAvatar Audio Engine (ae) - Command Line Interface (CLI)\n" << COLOR_RESET;
    std::cout << "  运行模式: " << COLOR_GREEN << "纯文字终端交互 (Text-Only Mode)" << COLOR_RESET << " (无硬件麦克风/声卡依赖)\n";
    std::cout << "  当前伴侣: " << COLOR_YELLOW << badge << " " << persona_name << COLOR_RESET 
              << " [" << COLOR_MAGENTA << persona_id << COLOR_RESET << "]\n";
    std::cout << "  命令提示: " << COLOR_WHITE << "/help" << COLOR_RESET << " 查看命令, "
              << COLOR_WHITE << "/switch <id>" << COLOR_RESET << " 切换人设, "
              << COLOR_WHITE << "/chars" << COLOR_RESET << " 角色列表, "
              << COLOR_WHITE << "/facts" << COLOR_RESET << " 查看记忆, "
              << COLOR_WHITE << "/quit" << COLOR_RESET << " 退出\n";
    std::cout << COLOR_CYAN << "================================================================================" << COLOR_RESET << "\n\n";
}

void PrintHelp() {
    std::cout << COLOR_BOLD << "【可用终端斜杠命令】" << COLOR_RESET << "\n";
    std::cout << "  " << COLOR_CYAN << "/help" << COLOR_RESET << "              显示此帮助信息\n";
    std::cout << "  " << COLOR_CYAN << "/switch <id>" << COLOR_RESET << "       切换角色人设 (例如: /switch aries_enfp)\n";
    std::cout << "  " << COLOR_CYAN << "/chars" << COLOR_RESET << "             列出所有已装载的角色灵魂 (ID/星座/MBTI/音色)\n";
    std::cout << "  " << COLOR_CYAN << "/skills" << COLOR_RESET << "            列出所有已装载的外部技能\n";
    std::cout << "  " << COLOR_CYAN << "/facts, /memory" << COLOR_RESET << "    查看当前沉淀的长效事实记忆库\n";
    std::cout << "  " << COLOR_CYAN << "/clear" << COLOR_RESET << "             清空当前会话短期轮次上下文\n";
    std::cout << "  " << COLOR_CYAN << "/status" << COLOR_RESET << "            查看当前引擎状态与各项统计指标\n";
    std::cout << "  " << COLOR_CYAN << "/quit, /exit" << COLOR_RESET << "       安全保存记忆并退出程序\n\n";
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
        } else if (arg == "--list-chars") {
            list_chars_only = true;
        } else if (arg == "--list-skills") {
            list_skills_only = true;
        }
    }

    // Auto-detect assets directories if not provided
    if (chars_dir.empty()) {
        chars_dir = FindExistingDir({"assets/characters", "../assets/characters", "../../assets/characters"});
    }
    if (skills_dir.empty()) {
        skills_dir = FindExistingDir({"assets/skills", "../assets/skills", "../../assets/skills"});
    }

    // 1. Initialize Posix FileSystem and Mock Http
    auto fs = std::make_shared<avatar_harness::PosixFileSystem>();
    auto http = std::make_shared<avatar_harness::MockHttpClient>();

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

    // Inject persona manager reference into CliLlmEngine
    auto cli_llm = std::make_shared<CliLlmEngine>(&pipeline->GetPersonaManager());
    pipeline->SetLlmEngine(cli_llm);

    // Switch to initial persona if specified
    if (!initial_persona.empty()) {
        pipeline->GetPersonaManager().SetActiveSlot(initial_persona);
    }

    // Handle listing flags
    if (list_chars_only) {
        auto chars = harness->GetCharacterRegistry()->GetAllCharacters();
        std::cout << COLOR_BOLD << "已注册的角色列表 (" << chars.size() << " 个):\n" << COLOR_RESET;
        std::cout << "--------------------------------------------------------------------------------------\n";
        std::cout << std::left << std::setw(16) << "ID"
                  << std::setw(6) << "Badge"
                  << std::setw(24) << "Name"
                  << std::setw(22) << "Voice"
                  << std::setw(8) << "Rate"
                  << "Triggers\n";
        std::cout << "--------------------------------------------------------------------------------------\n";
        for (const auto& c : chars) {
            std::string trigs;
            for (size_t k = 0; k < c.triggers.size() && k < 4; ++k) {
                if (k > 0) trigs += ", ";
                trigs += c.triggers[k];
            }
            std::cout << std::left << std::setw(16) << c.id
                      << std::setw(6) << c.badge
                      << std::setw(24) << c.name
                      << std::setw(22) << c.voice_tag
                      << std::setw(8) << std::fixed << std::setprecision(2) << c.speech_rate
                      << trigs << "\n";
        }
        std::cout << "--------------------------------------------------------------------------------------\n";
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
            turn_cv.wait_for(lk, std::chrono::seconds(5), [&] { return turn_finished; });
        }
        harness->Stop();
        return 0;
    }

    // 7. Interactive REPL Mode
    PrintBanner(active_char_name, active_char_id, active_char_badge);

    std::string line;
    while (!g_interrupted.load()) {
        std::cout << COLOR_CYAN << "[You] > " << COLOR_RESET << std::flush;
        if (!std::getline(std::cin, line)) {
            break; // EOF (Ctrl+D)
        }

        // Trim leading and trailing whitespace
        size_t first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) continue;
        size_t last = line.find_last_not_of(" \t\r\n");
        line = line.substr(first, last - first + 1);

        // Slash command parsing
        if (line == "/quit" || line == "/exit") {
            std::cout << COLOR_YELLOW << "正在保存记忆并退出 FastAvatar CLI，再见！" << COLOR_RESET << std::endl;
            break;
        } else if (line == "/help") {
            PrintHelp();
            continue;
        } else if (line == "/chars") {
            auto chars = harness->GetCharacterRegistry()->GetAllCharacters();
            std::cout << COLOR_BOLD << "当前已装载的角色清单:\n" << COLOR_RESET;
            for (const auto& c : chars) {
                std::cout << "  - " << c.badge << " " << COLOR_GREEN << c.name << COLOR_RESET 
                          << " [" << c.id << "] " << c.description << "\n";
            }
            std::cout << "\n";
            continue;
        } else if (line == "/skills") {
            auto skills = harness->GetSkillRegistry()->GetAllSkills();
            std::cout << COLOR_BOLD << "当前已装载的技能清单:\n" << COLOR_RESET;
            for (const auto& s : skills) {
                std::cout << "  - " << COLOR_GREEN << s.name << COLOR_RESET 
                          << " [" << s.id << "] " << s.description << "\n";
            }
            std::cout << "\n";
            continue;
        } else if (line == "/facts" || line == "/memory") {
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
        } else if (line == "/clear") {
            pipeline->GetMemory().ClearTurns();
            std::cout << COLOR_YELLOW << "[Memory] 对话历史上下文已清空。\n" << COLOR_RESET;
            continue;
        } else if (line == "/status") {
            auto slot = pipeline->GetPersonaManager().GetActiveSlot();
            std::cout << COLOR_BOLD << "【系统运行状态】\n" << COLOR_RESET;
            std::cout << "  - 活跃角色: " << slot.name << " [" << slot.id << "]\n";
            std::cout << "  - 推荐音色: " << slot.voice_tag << " (语速: " << slot.speech_rate << ")\n";
            std::cout << "  - 记忆事实数: " << harness->GetMemoryStore()->GetAllFacts().size() << " 条\n";
            std::cout << "  - 对话轮次数: " << pipeline->GetMemory().GetActiveTurns().size() << " 轮\n";
            std::cout << "  - 硬件音频: " << (text_only ? "已禁用 (纯文字模式)" : "已开启") << "\n\n";
            continue;
        } else if (line.find("/switch ") == 0) {
            std::string target_id = line.substr(8);
            // Trim
            size_t s1 = target_id.find_first_not_of(" \t");
            if (s1 != std::string::npos) {
                target_id = target_id.substr(s1);
            }
            if (!pipeline->GetPersonaManager().SetActiveSlot(target_id)) {
                std::cout << COLOR_RED << "[ERROR] 未找到 ID 为 '" << target_id << "' 的角色！输入 /chars 查看所有角色。\n" << COLOR_RESET;
            } else {
                update_active_char();
                auto slot = pipeline->GetPersonaManager().GetActiveSlot();
                std::string conf = slot.confirmation_msg.empty() ? ("你好，我是" + slot.name + "。") : slot.confirmation_msg;
                pipeline->SpeakDirect(conf, "/switch " + target_id);
            }
            continue;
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
            turn_cv.wait_for(lk, std::chrono::seconds(6), [&] { return turn_finished; });
        }
    }

    harness->Stop();
    return 0;
}
