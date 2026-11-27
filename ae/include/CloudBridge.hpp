#pragma once

#include "platform/IHttpClient.hpp"
#include "ThreeTierMemory.hpp"
#include "AudioAgentPipeline.hpp"

#include <string>
#include <vector>
#include <memory>
#include <atomic>
#include <thread>
#include <mutex>
#include <functional>

namespace avatar_harness {

struct CloudBridgeConfig {
    std::string endpoint_url{"http://127.0.0.1:8080/api/v1/chat/completions"};
    std::string model{"cloud-qwen-max"};
    std::string auth_token{""};
    int timeout_ms{15000};
};

/**
 * @brief Layer 3 瞬态轮次信封 (Ephemeral Turn Envelope)
 * 仅附着在当前轮次最后一条 user 消息前，绝不进入 System Prefix 或 L1 历史，
 * 以确保 Layer 0/1/2 在多轮对话中保持字节级稳定、最大化命中 Prompt Cache。
 */
struct TurnEnvelope {
    std::string exact_time_str;                  ///< 当前精确时间，如 "2026-11-27 13:55"
    std::vector<std::string> relevant_facts;     ///< 本轮召回的证据记忆/事实
    std::string volatile_affect_note;            ///< 本轮感知到的用户情绪状态
    std::string dynamic_skill_snippet;           ///< 本轮命中的动态技能片段
    std::vector<std::string> delivered_tools;    ///< 后台异步工具刚送达、尚未转述的结果
    std::string reflection_hint;                 ///< 后台反思层留下的策略提示
};

/**
 * @brief 云端多轮认知流桥接器 (CloudBridge)
 * 
 * 核心机制：
 * 1. 彻底解决云端网关"单轮失忆"问题：自动打包提取 core::ThreeTierMemory L1 活跃历史与 L3 检索事实；
 * 2. 组装标准 Chat Completions JSON 多轮上下文格式；
 * 3. 异步流式拉取 SSE Token 并流式回灌进 core::AudioAgentPipeline::PushCloudToken；
 * 4. 全双工 Barge-in 瞬时熔断：用户打断时立即中断 HTTP 流并通知 core 流水线。
 */
class CloudBridge {
public:
    CloudBridge(
        std::shared_ptr<IHttpClient> http,
        std::shared_ptr<audio_agent::AudioAgentPipeline> pipeline,
        CloudBridgeConfig config = {}
    );
    ~CloudBridge();

    void SetConfig(CloudBridgeConfig config) {
        std::lock_guard<std::mutex> lock(mtx_);
        config_ = std::move(config);
    }

    CloudBridgeConfig GetConfig() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return config_;
    }

    /**
     * @brief 发起云端多轮流式对话
     * @param query 当前用户提问
     * @param system_prompt 包含人设与时间感的系统提示词
     * @param history L1 历史对话轮次
     * @param relevant_facts 检索出的 L3 长期事实
     * @param memory_profile_prompt 持久化画像提示词
     * @return true 若成功发起请求
     */
    bool ExecuteCloudTurnAsync(
        const std::string& query,
        const std::string& system_prompt,
        const std::vector<audio_agent::DialogueTurn>& history,
        const std::vector<std::string>& relevant_facts,
        const std::string& memory_profile_prompt = ""
    );

    /**
     * @brief Cache-first 云端多轮流式对话：静态前缀入 system，易变上下文入 TurnEnvelope
     */
    bool ExecuteCloudTurnAsync(
        const std::string& query,
        const std::string& static_system_prompt,
        const std::vector<audio_agent::DialogueTurn>& history,
        const TurnEnvelope& envelope,
        const std::string& memory_profile_prompt = ""
    );

    /**
     * @brief 用户插话打断时调用：瞬间中断云端连接并重置 chunker
     */
    void Abort();

    /**
     * @brief 组装发送给云端大模型的完整 JSON Payload (包含多轮上下文)
     */
    std::string BuildRequestBody(
        const std::string& query,
        const std::string& system_prompt,
        const std::vector<audio_agent::DialogueTurn>& history,
        const std::vector<std::string>& relevant_facts,
        const std::string& memory_profile_prompt
    ) const;

    /**
     * @brief Prompt Cache 友好的四层组装：Layer 0/1 固定在 system，Layer 2 为 history，Layer 3 为末尾瞬态信封
     */
    std::string BuildRequestBodyCacheFriendly(
        const std::string& query,
        const std::string& static_system_prompt,
        const std::vector<audio_agent::DialogueTurn>& history,
        const TurnEnvelope& envelope,
        const std::string& memory_profile_prompt = ""
    ) const;

    static std::string FormatTurnEnvelope(const TurnEnvelope& envelope);

    bool IsActive() const {
        return is_active_.load(std::memory_order_acquire);
    }

private:
    std::shared_ptr<IHttpClient> http_;
    std::shared_ptr<audio_agent::AudioAgentPipeline> pipeline_;
    CloudBridgeConfig config_;
    mutable std::mutex mtx_;

    std::atomic<bool> is_active_{false};
    std::thread worker_thread_;
};

} // namespace avatar_harness
