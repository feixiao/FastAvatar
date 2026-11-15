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
