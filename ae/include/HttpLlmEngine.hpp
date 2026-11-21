#pragma once

#include "EngineInterfaces.hpp"
#include "CompanionPersona.hpp"
#include "platform/IHttpClient.hpp"

#include <string>
#include <memory>
#include <atomic>
#include <mutex>
#include <vector>

namespace audio_agent {

struct HttpLlmConfig {
    std::string base_url{"http://127.0.0.1:1234/v1"};
    std::string model{""}; // Empty for auto-discovery
    std::string api_key{""};
    int timeout_ms{15000};
    float temperature{0.7f};
    int max_tokens{512};
    bool fallback_to_rules{true};
};

/**
 * @brief Real HTTP SSE LLM Engine for Local Neural Networks (LM Studio / Ollama / vLLM)
 * 
 * Provides true neural language model generation:
 * - Parses ChatML prompt contexts into standard OpenAI chat messages
 * - Connects to local OpenAI-compatible endpoints via streaming SSE
 * - Pushes tokens directly into AudioAgentPipeline's streaming chunker
 * - Supports Barge-in early abortion (<1ms)
 * - Auto-detects running models from LM Studio and Ollama
 * - Graceful fallback to rich persona rules when endpoints are offline
 */
class HttpLlmEngine : public ILlmEngine {
public:
    explicit HttpLlmEngine(
        std::shared_ptr<avatar_harness::IHttpClient> http = nullptr,
        HttpLlmConfig config = {},
        CompanionPersonaManager* persona_mgr = nullptr
    );
    ~HttpLlmEngine() override = default;

    void ResponseStream(const std::string& prompt, std::ostream* out_stream) override;
    bool WarmupPrefix(const std::string& system_prompt) override;
    void RollbackTokens(size_t tokens_to_keep) override;
    LlmStats GetLatestStats() const override;

    bool IsConnected() const { return is_connected_.load(std::memory_order_acquire); }
    std::string GetActiveModel() const;
    std::string GetBaseUrl() const;
    void SetModel(const std::string& model);
    void SetBaseUrl(const std::string& url);

    bool AutoConnect();

private:
    std::string BuildRequestBody(const std::string& prompt) const;
    std::string GenerateFallbackAnswer(const std::string& char_id, const std::string& query, const std::string& prompt);

    std::shared_ptr<avatar_harness::IHttpClient> http_;
    HttpLlmConfig config_;
    CompanionPersonaManager* persona_mgr_{nullptr};

    std::atomic<bool> is_connected_{false};
    std::string active_model_;
    mutable std::mutex mtx_;
    mutable std::mutex stats_mtx_;
    LlmStats latest_stats_;
    std::atomic<size_t> turn_counter_{0};
};

} // namespace audio_agent
