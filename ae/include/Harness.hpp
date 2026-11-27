#pragma once

#include "platform/IFileSystem.hpp"
#include "platform/IHttpClient.hpp"
#include "platform/IAudioDevice.hpp"
#include "MemoryStore.hpp"
#include "ExplicitMemoryHandler.hpp"
#include "CloudBridge.hpp"
#include "MemoryExtractor.hpp"
#include "ConversationRouter.hpp"
#include "AudioAgentPipeline.hpp"
#include "SkillRegistry.hpp"
#include "CharacterRegistry.hpp"
#include "EvolutionWorker.hpp"
#include "PostSpeechClerk.hpp"
#include "ReflectionWorker.hpp"

#include <memory>
#include <string>
#include <vector>

namespace avatar_harness {

struct HarnessConfig {
    std::string app_data_dir{""};
    std::string memory_file{"memory.json"};
    std::string skills_dir{"assets/skills"};
    std::string characters_dir{"assets/characters"};
    std::string system_prompt{""};
    bool cloud_enabled{true};
    bool is_offline{false};
    CloudBridgeConfig cloud_config;
};

/**
 * @brief Harness 顶层门面类 (Facade)
 * 
 * 职责：
 * 1. 组合 core::AudioAgentPipeline (纯内存语音引擎) 与 harness 外层认知管理服务；
 * 2. 负责启动时读取持久化记忆灌入 core L3，运行时写盘；
 * 3. 负责多轮对话路由分流：显式口语指令拦截、端侧快环、云端慢环多轮携带上下文；
 * 4. 平台胶水 (JNI / Swift / CGo) 仅需与 Harness 对话。
 */
class Harness {
public:
    Harness(
        std::shared_ptr<IFileSystem> fs,
        std::shared_ptr<IHttpClient> http,
        std::shared_ptr<audio_agent::AudioAgentPipeline> pipeline = nullptr,
        std::shared_ptr<IAudioDevice> audio_device = nullptr
    );
    ~Harness();

    /**
     * @brief 初始化 Harness 与各子模块 (加载持久化记忆、注入 core)
     */
    bool Init(const HarnessConfig& config = {});

    /**
     * @brief 启动底层流水线与后台服务
     */
    bool Start();

    /**
     * @brief 停止流水线与后台服务，并自动安全刷盘
     */
    void Stop();

    /**
     * @brief 投递一条已识别的用户文本进行全流程决策调度
     */
    void SubmitQuery(const std::string& query);

    /**
     * @brief 触发全双工毫秒级打断 (Barge-in)
     */
    void TriggerBargeIn();

    // 平台层音频推拉 (16kHz 麦克风输入，24kHz 扬声器输出)
    size_t PushMicPcm(const float* data, size_t count);
    size_t PullSpeakerPcm(float* dest, size_t count);
    size_t GetSpeakerAvailableSamples() const;

    // 手动持久化控制
    bool SaveMemory();
    bool LoadMemory();

    // 模块访问器
    std::shared_ptr<MemoryStore> GetMemoryStore() const { return memory_store_; }
    std::shared_ptr<audio_agent::AudioAgentPipeline> GetPipeline() const { return pipeline_; }
    std::shared_ptr<CloudBridge> GetCloudBridge() const { return cloud_bridge_; }
    std::shared_ptr<ConversationRouter> GetRouter() const { return router_; }
    std::shared_ptr<ExplicitMemoryHandler> GetMemoryHandler() const { return memory_handler_; }
    std::shared_ptr<SkillRegistry> GetSkillRegistry() const { return skill_registry_; }
    std::shared_ptr<CharacterRegistry> GetCharacterRegistry() const { return character_registry_; }
    std::shared_ptr<EvolutionWorker> GetEvolutionWorker() const { return evolution_worker_; }
    std::shared_ptr<PostSpeechClerk> GetPostSpeechClerk() const { return post_speech_clerk_; }
    std::shared_ptr<ReflectionWorker> GetReflectionWorker() const { return reflection_worker_; }

    /**
     * @brief 动态装配宿主灵魂与外挂技能复合 Prompt (Soul-as-Host, Skill-as-Plugin)
     */
    std::string AssembleCombinedPrompt(const std::string& query, bool is_edge_slm) const;

    /**
     * @brief Prompt Cache 友好的静态系统前缀 (Layer 0 + Layer 1)
     */
    std::string AssembleStaticSystemPrompt(bool is_edge_slm) const;

    /**
     * @brief 构建 Layer 3 瞬态轮次信封 (证据记忆、情绪状态、刚送达的工具结果、反思提示)
     */
    TurnEnvelope BuildTurnEnvelope(const std::string& query) const;

    void SetObserver(audio_agent::PipelineObserver observer);

private:
    std::shared_ptr<IFileSystem> fs_;
    std::shared_ptr<IHttpClient> http_;
    std::shared_ptr<audio_agent::AudioAgentPipeline> pipeline_;
    std::shared_ptr<IAudioDevice> audio_device_;

    std::shared_ptr<MemoryStore> memory_store_;
    std::shared_ptr<ExplicitMemoryHandler> memory_handler_;
    std::shared_ptr<CloudBridge> cloud_bridge_;
    std::shared_ptr<MemoryExtractor> memory_extractor_;
    std::shared_ptr<ConversationRouter> router_;
    std::shared_ptr<SkillRegistry> skill_registry_;
    std::shared_ptr<CharacterRegistry> character_registry_;
    std::shared_ptr<EvolutionWorker> evolution_worker_;
    std::shared_ptr<PostSpeechClerk> post_speech_clerk_;
    std::shared_ptr<ReflectionWorker> reflection_worker_;

    HarnessConfig config_;
    audio_agent::PipelineObserver observer_;
    std::atomic<bool> is_running_{false};
};

} // namespace avatar_harness
