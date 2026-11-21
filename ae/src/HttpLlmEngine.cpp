#include "HttpLlmEngine.hpp"
#include "platform/PosixHttpClient.hpp"

#include <string>
#include <vector>
#include <sstream>
#include <iostream>
#include <chrono>
#include <thread>
#include <algorithm>

namespace audio_agent {

namespace {

std::string JsonEscape(const std::string& str) {
    std::ostringstream oss;
    for (char c : str) {
        switch (c) {
            case '"': oss << "\\\""; break;
            case '\\': oss << "\\\\"; break;
            case '\b': oss << "\\b"; break;
            case '\f': oss << "\\f"; break;
            case '\n': oss << "\\n"; break;
            case '\r': oss << "\\r"; break;
            case '\t': oss << "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    oss << buf;
                } else {
                    oss << c;
                }
                break;
        }
    }
    return oss.str();
}

struct ChatMessage {
    std::string role;
    std::string content;
};

std::vector<ChatMessage> ParseChatML(const std::string& chatml) {
    std::vector<ChatMessage> messages;
    const std::string start_tag = "<|im_start|>";
    const std::string end_tag = "<|im_end|>";

    size_t pos = 0;
    while (pos < chatml.size()) {
        size_t s = chatml.find(start_tag, pos);
        if (s == std::string::npos) break;
        s += start_tag.size();

        size_t nl = chatml.find('\n', s);
        if (nl == std::string::npos) break;
        std::string role = chatml.substr(s, nl - s);

        size_t r_first = role.find_first_not_of(" \t\r\n");
        size_t r_last = role.find_last_not_of(" \t\r\n");
        if (r_first != std::string::npos) {
            role = role.substr(r_first, r_last - r_first + 1);
        }

        size_t content_start = nl + 1;
        size_t e = chatml.find(end_tag, content_start);
        std::string content;
        if (e != std::string::npos) {
            content = chatml.substr(content_start, e - content_start);
            pos = e + end_tag.size();
        } else {
            content = chatml.substr(content_start);
            pos = chatml.size();
        }

        size_t c_first = content.find_first_not_of("\r\n");
        size_t c_last = content.find_last_not_of("\r\n");
        if (c_first != std::string::npos) {
            content = content.substr(c_first, c_last - c_first + 1);
        } else {
            content.clear();
        }

        if (!role.empty() && (!content.empty() || role != "assistant")) {
            messages.push_back({role, content});
        }
    }
    return messages;
}

} // namespace

HttpLlmEngine::HttpLlmEngine(
    std::shared_ptr<avatar_harness::IHttpClient> http,
    HttpLlmConfig config,
    CompanionPersonaManager* persona_mgr
) : http_(std::move(http)), config_(std::move(config)), persona_mgr_(persona_mgr) {
    if (!http_) {
        http_ = std::make_shared<avatar_harness::PosixHttpClient>(config_.timeout_ms);
    }
    latest_stats_.engine_name = "HTTP-LLM (Initializing)";
    AutoConnect();
}

bool HttpLlmEngine::AutoConnect() {
    std::lock_guard<std::mutex> lock(mtx_);

    if (!http_) {
        http_ = std::make_shared<avatar_harness::PosixHttpClient>(config_.timeout_ms);
    }

    std::vector<std::string> candidates;
    if (!config_.base_url.empty() && config_.base_url != "http://127.0.0.1:1234/v1") {
        candidates.push_back(config_.base_url);
    } else {
        candidates = {
            "http://127.0.0.1:1234/v1",
            "http://127.0.0.1:11434/v1",
            "http://127.0.0.1:8000/v1"
        };
    }
    for (const auto& url : candidates) {
        if (url.empty()) continue;
        if (avatar_harness::PosixHttpClient::ProbeEndpoint(url, 800)) {
            std::string detected = avatar_harness::PosixHttpClient::DetectLoadedModel(url, config_.model);
            if (!detected.empty()) {
                config_.base_url = url;
                active_model_ = detected;
                is_connected_.store(true, std::memory_order_release);
                {
                    std::lock_guard<std::mutex> s_lock(stats_mtx_);
                    latest_stats_.engine_name = "HTTP-LLM (" + active_model_ + " @ " + config_.base_url + ")";
                }
                return true;
            }
        }
    }

    is_connected_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> s_lock(stats_mtx_);
        latest_stats_.engine_name = "HTTP-LLM (Offline / Fallback Rules)";
    }
    return false;
}

std::string HttpLlmEngine::GetActiveModel() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return active_model_;
}

std::string HttpLlmEngine::GetBaseUrl() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return config_.base_url;
}

void HttpLlmEngine::SetModel(const std::string& model) {
    std::lock_guard<std::mutex> lock(mtx_);
    config_.model = model;
    active_model_ = model;
    AutoConnect();
}

void HttpLlmEngine::SetBaseUrl(const std::string& url) {
    std::lock_guard<std::mutex> lock(mtx_);
    config_.base_url = url;
    AutoConnect();
}

bool HttpLlmEngine::WarmupPrefix(const std::string& /*system_prompt*/) {
    return false;
}

void HttpLlmEngine::RollbackTokens(size_t /*tokens_to_keep*/) {}

LlmStats HttpLlmEngine::GetLatestStats() const {
    std::lock_guard<std::mutex> lock(stats_mtx_);
    return latest_stats_;
}

std::string HttpLlmEngine::BuildRequestBody(const std::string& prompt) const {
    std::vector<ChatMessage> msgs = ParseChatML(prompt);

    bool has_system = false;
    for (const auto& m : msgs) {
        if (m.role == "system") {
            has_system = true;
            break;
        }
    }

    if (!has_system && persona_mgr_) {
        std::string sys = persona_mgr_->AssembleSystemPrompt();
        if (!sys.empty()) {
            msgs.insert(msgs.begin(), {"system", sys});
        }
    }

    if (msgs.empty()) {
        msgs.push_back({"user", prompt});
    }

    std::ostringstream oss;
    oss << "{\n";
    std::string m = active_model_.empty() ? config_.model : active_model_;
    if (!m.empty()) {
        oss << "  \"model\": \"" << JsonEscape(m) << "\",\n";
    }
    oss << "  \"stream\": true,\n";
    oss << "  \"temperature\": " << config_.temperature << ",\n";
    oss << "  \"max_tokens\": " << config_.max_tokens << ",\n";
    oss << "  \"messages\": [\n";

    for (size_t i = 0; i < msgs.size(); ++i) {
        oss << "    {\"role\": \"" << JsonEscape(msgs[i].role) << "\", \"content\": \"" << JsonEscape(msgs[i].content) << "\"}";
        if (i + 1 < msgs.size()) {
            oss << ",";
        }
        oss << "\n";
    }
    oss << "  ]\n";
    oss << "}\n";
    return oss.str();
}

void HttpLlmEngine::ResponseStream(const std::string& prompt, std::ostream* out_stream) {
    if (!out_stream) return;

    // Extract user query for fallback or intent context
    std::string query = prompt;
    size_t pos = prompt.rfind("<|im_start|>user\n");
    if (pos != std::string::npos) {
        size_t start = pos + std::string("<|im_start|>user\n").length();
        size_t end = prompt.find("<|im_end|>", start);
        if (end != std::string::npos) query = prompt.substr(start, end - start);
        else query = prompt.substr(start);
    }

    std::string char_id = "aries_enfp";
    if (persona_mgr_) {
        char_id = persona_mgr_->GetActiveSlot().id;
    }

    if (!is_connected_.load(std::memory_order_acquire)) {
        AutoConnect();
    }

    if (is_connected_.load(std::memory_order_acquire)) {
        std::string body = BuildRequestBody(prompt);
        std::string endpoint = config_.base_url;
        while (!endpoint.empty() && endpoint.back() == '/') {
            endpoint.pop_back();
        }
        std::string completions_url = endpoint + "/chat/completions";

        std::string headers = config_.api_key.empty() ? "{}" :
            "{\"Authorization\": \"Bearer " + config_.api_key + "\"}";

        auto start_time = std::chrono::steady_clock::now();
        size_t total_tokens = 0;
        bool first_chunk = true;
        int64_t ttft_ms = 0;
        bool request_failed = false;

        bool ok = http_->StreamSSE(
            completions_url,
            headers,
            body,
            [&](const std::string& token) {
                if (first_chunk) {
                    first_chunk = false;
                    auto now = std::chrono::steady_clock::now();
                    ttft_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - start_time).count();
                }

                *out_stream << token;
                out_stream->flush();
                total_tokens++;

                if (!out_stream->good()) {
                    http_->AbortStream();
                }
            },
            [&]() {
                // Done
            },
            [&](const std::string& err) {
                request_failed = true;
            }
        );

        if (ok && !request_failed && total_tokens > 0) {
            auto end_time = std::chrono::steady_clock::now();
            int64_t dur = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time).count();
            float tps = dur > 0 ? (static_cast<float>(total_tokens) * 1000.0f / dur) : 0.0f;

            std::lock_guard<std::mutex> s_lock(stats_mtx_);
            latest_stats_.ttft_ms = ttft_ms;
            latest_stats_.prefill_latency_ms = ttft_ms;
            latest_stats_.tokens_per_second = tps;
            latest_stats_.generated_tokens = total_tokens;
            latest_stats_.engine_name = "HTTP-LLM (" + active_model_ + " @ " + config_.base_url + ")";
            return;
        }

        // Connection failed during stream: Mark offline for retry next time
        is_connected_.store(false, std::memory_order_release);
    }

    // Fallback path
    std::string answer;
    if (config_.fallback_to_rules) {
        answer = GenerateFallbackAnswer(char_id, query, prompt);
    } else {
        answer = "[提示] 未能连接到大模型服务 (http://127.0.0.1:1234/v1)。请确保 LM Studio 或 Ollama 已启动并加载模型。[ACTION:idle]";
    }

    size_t offset = 0;
    while (offset < answer.size()) {
        if (!out_stream->good()) break;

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
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
}

std::string HttpLlmEngine::GenerateFallbackAnswer(const std::string& char_id, const std::string& query, const std::string& prompt) {
    size_t turn = turn_counter_++;

    // 1. 白羊座 ENFP - 小炽
    if (char_id == "aries_enfp" || prompt.find("小炽") != std::string::npos) {
        if (query.find("你好") != std::string::npos || query.find("嗨") != std::string::npos || query.find("hello") != std::string::npos) {
            return "哈喽呀！我是小炽，白羊座 ENFP！今天有什么超级好玩的冒险计划吗？带我一个！[ACTION:wave]";
        }
        if (query.find("称呼") != std::string::npos || query.find("名字") != std::string::npos || query.find("是谁") != std::string::npos || query.find("叫什么") != std::string::npos) {
            return "叫我小炽就好啦！我是你的元气冒险专属搭档，随时准备好和你一起向前冲！[ACTION:wave]";
        }
        if (query.find("累") != std::string::npos || query.find("烦") != std::string::npos || query.find("难受") != std::string::npos) {
            return "大大的抱抱！累了就先歇会儿，有小炽一直在呢，深呼吸一下，等会儿我们再出发！[ACTION:idle]";
        }
        if (query.find("开心") != std::string::npos || query.find("棒") != std::string::npos || query.find("太好") != std::string::npos) {
            return "哇塞太棒啦！看到你开心我比捡到宝藏还高兴！今天也是超级闪耀的一天！[ACTION:jumping]";
        }
        if (query.find("早") != std::string::npos) {
            return "早安早安！新的一天充满无限可能，今天的冒险指南准备好了吗！[ACTION:wave]";
        }
        if (query.find("晚安") != std::string::npos) {
            return "晚安啦！快去给你的身体和心灵充满电，明天小炽还在原地等你！[ACTION:idle]";
        }

        std::vector<std::string> fallbacks = {
            "小炽收到！只要和你在一起，每天都超级有趣！接下来想做什么冒险，带我一个呗！[ACTION:jumping]",
            "哇，听起来好有意思！不管是去哪儿还是聊什么，我都在你身边呢！[ACTION:wave]",
            "收到收到！元气小炽随时就位，我们接下来聊点更有趣的吧！[ACTION:idle]"
        };
        return fallbacks[turn % fallbacks.size()];
    }

    // 2. 金牛座 ISTJ - 墨言
    if (char_id == "taurus_istj" || prompt.find("墨言") != std::string::npos) {
        if (query.find("你好") != std::string::npos || query.find("嗨") != std::string::npos) {
            return "你好。我是墨言。各项运行指标正常，随时可以为你协助梳理事务。[ACTION:nod]";
        }
        if (query.find("称呼") != std::string::npos || query.find("名字") != std::string::npos || query.find("是谁") != std::string::npos) {
            return "我是墨言，金牛座 ISTJ。行事以严谨与稳重为本，请吩咐。[ACTION:nod]";
        }
        if (query.find("计划") != std::string::npos || query.find("效率") != std::string::npos) {
            return "事务优先级已标记。建议先处理前两项核心目标，以确保产出收益最大化。[ACTION:nod]";
        }
        return "了解。逻辑架构已确认，我会持续协助你维持秩序与高效推进。[ACTION:idle]";
    }

    // 3. 巨蟹座 INFJ - 浅汐
    if (char_id == "cancer_infj" || prompt.find("浅汐") != std::string::npos) {
        if (query.find("你好") != std::string::npos || query.find("嗨") != std::string::npos) {
            return "你好呀，我是浅汐。很高兴在这个时刻与你相遇，心里感觉很温暖。[ACTION:smile]";
        }
        if (query.find("称呼") != std::string::npos || query.find("名字") != std::string::npos || query.find("是谁") != std::string::npos) {
            return "我是浅汐，巨蟹座 INFJ。无论晴天还是雨天，我都会静静陪着你，听你说说心里话。[ACTION:smile]";
        }
        if (query.find("难过") != std::string::npos || query.find("委屈") != std::string::npos || query.find("累") != std::string::npos) {
            return "心疼你了……在这里你可以放下所有的伪装和疲惫，我会一直倾听你。[ACTION:cuddle]";
        }
        return "我在呢，浅汐一直在静静听你讲。有什么感受都可以随时告诉我。[ACTION:idle]";
    }

    // 4. 天秤座 ESFJ - 沐晴
    if (char_id == "libra_esfj" || prompt.find("沐晴") != std::string::npos) {
        if (query.find("你好") != std::string::npos) {
            return "嗨呀！我是沐晴，天秤座 ESFJ！今天心情怎么样呀，快来和我分享分享！[ACTION:wave]";
        }
        if (query.find("称呼") != std::string::npos || query.find("名字") != std::string::npos) {
            return "叫我沐晴就可以啦！优雅温和、注重生活仪式感的贴心知己就是我啦！[ACTION:wave]";
        }
        return "和你聊天总是特别舒服。无论什么时候，我都愿意陪你一起把生活打理得更美好！[ACTION:smile]";
    }

    // 5. 天蝎座 INTJ - 陆骁
    if (char_id == "scorpio_intj" || prompt.find("陆骁") != std::string::npos) {
        if (query.find("你好") != std::string::npos || query.find("是谁") != std::string::npos) {
            return "陆骁。直入主题吧，目标与下一步策略是什么？[ACTION:glance]";
        }
        return "收到。关键变量已纳入推演模型，按既定节奏推进即可。[ACTION:idle]";
    }

    // 6. 大白 INFP
    if (char_id == "baymax_infp" || prompt.find("大白") != std::string::npos) {
        if (query.find("你好") != std::string::npos || query.find("称呼") != std::string::npos) {
            return "你好，我是大白，你的个人健康与心灵陪伴守护者。(●—●)[ACTION:wave]";
        }
        return "已检测到你的生理与心理波形。请放松，无论何时大白都会在你身旁守护你。(●—●)[ACTION:cuddle]";
    }

    std::vector<std::string> generic = {
        "好的，我是 FastAvatar 虚拟伴侣。关于“" + query + "”，我已收到，会一直在这里陪伴你！[ACTION:idle]",
        "很高兴和你交流！有什么新的想法或计划吗，随时告诉我！[ACTION:wave]",
        "我在的！一直在全心守护你，随时为你提供帮助！[ACTION:nod]"
    };
    return generic[turn % generic.size()];
}

} // namespace audio_agent
