#include "CloudBridge.hpp"

#include <sstream>

namespace avatar_harness {

static std::string JsonEscape(const std::string& str) {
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

CloudBridge::CloudBridge(
    std::shared_ptr<IHttpClient> http,
    std::shared_ptr<audio_agent::AudioAgentPipeline> pipeline,
    CloudBridgeConfig config
) : http_(std::move(http)), pipeline_(std::move(pipeline)), config_(std::move(config)) {}

CloudBridge::~CloudBridge() {
    Abort();
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
}

void CloudBridge::Abort() {
    is_active_.store(false, std::memory_order_release);
    if (http_) {
        http_->AbortStream();
    }
    if (pipeline_) {
        pipeline_->AbortCloudTurn();
    }
    if (worker_thread_.joinable() && std::this_thread::get_id() != worker_thread_.get_id()) {
        worker_thread_.join();
    }
}

std::string CloudBridge::FormatTurnEnvelope(const TurnEnvelope& envelope) {
    std::ostringstream env;
    if (!envelope.exact_time_str.empty()) {
        env << "【当前时间】: " << envelope.exact_time_str << "\n";
    }
    if (!envelope.volatile_affect_note.empty()) {
        env << envelope.volatile_affect_note << "\n";
    }
    if (!envelope.dynamic_skill_snippet.empty()) {
        env << envelope.dynamic_skill_snippet << "\n";
    }
    if (!envelope.relevant_facts.empty()) {
        env << "【本轮召回证据与记忆】:\n";
        for (const auto& fact : envelope.relevant_facts) {
            env << "- " << fact << "\n";
        }
    }
    if (!envelope.delivered_tools.empty()) {
        env << "【刚送达的帮手结果（请自然转述给用户）】:\n";
        for (const auto& item : envelope.delivered_tools) {
            env << "- " << item << "\n";
        }
    }
    if (!envelope.reflection_hint.empty()) {
        env << "【后台策略提示】: " << envelope.reflection_hint << "\n";
    }
    std::string out = env.str();
    if (!out.empty()) {
        out = "<turn_context>\n" + out + "</turn_context>\n";
    }
    return out;
}

std::string CloudBridge::BuildRequestBodyCacheFriendly(
    const std::string& query,
    const std::string& static_system_prompt,
    const std::vector<audio_agent::DialogueTurn>& history,
    const TurnEnvelope& envelope,
    const std::string& memory_profile_prompt
) const {
    std::ostringstream oss;
    oss << "{\n";
    oss << "  \"model\": \"" << JsonEscape(config_.model) << "\",\n";
    oss << "  \"stream\": true,\n";
    oss << "  \"messages\": [\n";

    // Layer 0 + Layer 1: 严格稳定的 System Prefix（不包含每轮易变事实/时间/情绪）
    std::ostringstream sys_content;
    sys_content << static_system_prompt;
    if (!memory_profile_prompt.empty()) {
        sys_content << "\n" << memory_profile_prompt;
    }
    oss << "    {\"role\": \"system\", \"content\": \"" << JsonEscape(sys_content.str()) << "\"}";

    // Layer 2: Append-Only 多轮历史对话上下文
    for (const auto& turn : history) {
        oss << ",\n    {\"role\": \"user\", \"content\": \"" << JsonEscape(turn.user_query) << "\"}";
        oss << ",\n    {\"role\": \"assistant\", \"content\": \"" << JsonEscape(turn.assistant_response) << "\"}";
    }

    // Layer 3: 瞬态 TurnEnvelope 附着在最新一条 user 消息前
    std::string env_prefix = FormatTurnEnvelope(envelope);
    std::string final_user_msg = env_prefix.empty() ? query : (env_prefix + query);
    oss << ",\n    {\"role\": \"user\", \"content\": \"" << JsonEscape(final_user_msg) << "\"}\n";

    oss << "  ]\n";
    oss << "}\n";
    return oss.str();
}

std::string CloudBridge::BuildRequestBody(
    const std::string& query,
    const std::string& system_prompt,
    const std::vector<audio_agent::DialogueTurn>& history,
    const std::vector<std::string>& relevant_facts,
    const std::string& memory_profile_prompt
) const {
    TurnEnvelope env;
    env.relevant_facts = relevant_facts;
    return BuildRequestBodyCacheFriendly(query, system_prompt, history, env, memory_profile_prompt);
}

bool CloudBridge::ExecuteCloudTurnAsync(
    const std::string& query,
    const std::string& system_prompt,
    const std::vector<audio_agent::DialogueTurn>& history,
    const std::vector<std::string>& relevant_facts,
    const std::string& memory_profile_prompt
) {
    TurnEnvelope env;
    env.relevant_facts = relevant_facts;
    return ExecuteCloudTurnAsync(query, system_prompt, history, env, memory_profile_prompt);
}

bool CloudBridge::ExecuteCloudTurnAsync(
    const std::string& query,
    const std::string& static_system_prompt,
    const std::vector<audio_agent::DialogueTurn>& history,
    const TurnEnvelope& envelope,
    const std::string& memory_profile_prompt
) {
    if (!http_ || !pipeline_) return false;

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }

    is_active_.store(true, std::memory_order_release);

    // 启动 core 流水线慢环时钟与看门狗
    pipeline_->StartCloudTurn(query);

    std::string body = BuildRequestBodyCacheFriendly(
        query, static_system_prompt, history, envelope, memory_profile_prompt);
    std::string url = config_.endpoint_url;
    std::string headers = config_.auth_token.empty() ? "{}" : 
        "{\"Authorization\": \"Bearer " + config_.auth_token + "\"}";

    worker_thread_ = std::thread([this, url, headers, body]() {
        bool ok = http_->StreamSSE(
            url,
            headers,
            body,
            [this](const std::string& token) {
                if (is_active_.load(std::memory_order_acquire)) {
                    pipeline_->PushCloudToken(token);
                }
            },
            [this]() {
                if (is_active_.load(std::memory_order_acquire)) {
                    pipeline_->FinishCloudTurn();
                }
                is_active_.store(false, std::memory_order_release);
            },
            [this](const std::string& /*error*/) {
                if (is_active_.load(std::memory_order_acquire)) {
                    pipeline_->FailCloudTurn();
                }
                is_active_.store(false, std::memory_order_release);
            }
        );

        // 传输失败不是用户打断：不能走 AbortCloudTurn/TriggerBargeIn，否则会给技能计负反馈
        if (!ok && is_active_.load(std::memory_order_acquire)) {
            pipeline_->FailCloudTurn();
            is_active_.store(false, std::memory_order_release);
        }
    });

    return true;
}

} // namespace avatar_harness
