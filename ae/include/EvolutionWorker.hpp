#pragma once

#include "MemoryStore.hpp"
#include "SkillRegistry.hpp"
#include "CloudBridge.hpp"
#include "EmotionTypes.hpp"
#include "ThreeTierMemory.hpp"

#include <string>
#include <vector>
#include <queue>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <memory>
#include <functional>

namespace avatar_harness {

struct EvolutionTurnRecord {
    std::string user_query;
    std::string assistant_response;
    bool was_interrupted{false};
    audio_agent::AffectiveState affect_start;
    audio_agent::AffectiveState affect_end;
    std::string active_skill_id;
    int64_t timestamp_ms{0};
};

/**
 * @brief 云端驱动异步自进化与情绪强化中枢 (EvolutionWorker - 对齐 Hermes background_review)
 * 
 * 核心机制：
 * 1. 后台守护工作线程，单轮对话结束后接收完整交互与情绪流转 (OnTurnCompleted)；
 * 2. 计算情绪效价增益 ΔValence，评估并记录当前技能收益（推动三振出局自动回滚）；
 * 3. 抽取启发式事实与情感画像（禁忌 anti_patterns、压力源 stressors、安抚锚点 soothing_anchors）；
 * 4. 判定是否达到自进化阈值（纠错、情绪跃迁、持续多轮复杂任务）；
 * 5. 执行云端/本地 Review 闭环，调用 SkillRegistry 进行原子补丁 (patch)、新建技能 (create) 或画像更新。
 */
class EvolutionWorker {
public:
    EvolutionWorker(
        std::shared_ptr<MemoryStore> store,
        std::shared_ptr<SkillRegistry> skill_registry,
        std::shared_ptr<CloudBridge> cloud_bridge = nullptr,
        std::function<void(const audio_agent::MemoryFact&)> on_fact_extracted = nullptr
    );
    ~EvolutionWorker();

    void Start();
    void Stop();

    /**
     * @brief 异步投递单轮对话记录至复盘队列
     */
    void EnqueueTurn(const EvolutionTurnRecord& record);

    void EnqueueTurn(
        std::string user_query,
        std::string assistant_response,
        bool was_interrupted = false,
        audio_agent::AffectiveState affect_start = {},
        audio_agent::AffectiveState affect_end = {},
        std::string active_skill_id = ""
    );

    /**
     * @brief 判定是否触发技能自进化
     */
    static bool ShouldTriggerSkillEvolution(const EvolutionTurnRecord& turn);

    /**
     * @brief 提取口语中的显式沟通禁忌与压力源
     */
    static void ExtractAffectiveHeuristics(
        const std::string& query,
        std::vector<std::string>& out_stressors,
        std::vector<std::string>& out_anti_patterns,
        std::vector<std::string>& out_soothing_anchors
    );

private:
    void WorkerLoop();
    void ProcessTurnLocked(const EvolutionTurnRecord& turn);
    void ExecuteCloudSkillReview(const EvolutionTurnRecord& turn);

private:
    std::shared_ptr<MemoryStore> store_;
    std::shared_ptr<SkillRegistry> skill_registry_;
    std::shared_ptr<CloudBridge> cloud_bridge_;
    std::function<void(const audio_agent::MemoryFact&)> on_fact_extracted_;

    std::atomic<bool> is_running_{false};
    std::mutex queue_mtx_;
    std::condition_variable queue_cv_;
    std::queue<EvolutionTurnRecord> queue_;
    std::thread worker_thread_;

    // 连续交互轮次统计
    int continuous_turns_{0};
};

} // namespace avatar_harness
