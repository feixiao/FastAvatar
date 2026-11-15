#pragma once

#include "IntentArbiter.hpp"
#include <string>
#include <mutex>

namespace avatar_harness {

enum class ExecutionRoute : uint8_t {
    LOCAL_MEMORY = 0,    ///< 显式口语记忆指令 (由 ExplicitMemoryHandler 拦截)
    LOCAL_PERSONA = 1,   ///< 伴侣人设切换 (由 CompanionPersonaManager 拦截)
    LOCAL_ACTION = 2,    ///< 运动学/桌面宠物动作指令 (由 ActionCommand 执行)
    LOCAL_TOOL = 3,      ///< 确定性工具调用 (闹钟/天气/电话/音乐)
    SLOT_MISSING = 4,    ///< 关键槽位缺失追问
    EDGE_SLM = 5,        ///< 端侧轻量小模型 (快环)
    CLOUD_GATEWAY = 6    ///< 云端大模型流式推理 (慢环，携带多轮上下文)
};

const char* ExecutionRouteToString(ExecutionRoute route);

struct RouteDecision {
    ExecutionRoute route{ExecutionRoute::EDGE_SLM};
    audio_agent::ArbitrationResult arbitration;
    std::string reason;
};

/**
 * @brief 对话路由与状态机中枢 (ConversationRouter)
 * 
 * 职责：
 * 1. 维护多轮对话状态跟踪 (Dialog State Tracking, DST)，保存 last_route 与 last_domain；
 * 2. 结合 IntentArbiter 与端云网络状态，决策是走端侧快环、显式记忆拦截、还是云端慢环多轮。
 */
class ConversationRouter {
public:
    ConversationRouter() = default;
    ~ConversationRouter() = default;

    /**
     * @brief 决策用户提问的执行路由
     */
    RouteDecision DecideRoute(const std::string& query, bool is_cloud_enabled = true, bool is_offline = false);

    /**
     * @brief 重置对话跟踪状态 (如用户说"开启新话题")
     */
    void ResetContext();

    std::string GetLastRoute() const;
    std::string GetLastDomain() const;

private:
    mutable std::mutex mtx_;
    std::string last_route_;
    std::string last_domain_;
    int turn_count_{0};
};

} // namespace avatar_harness
