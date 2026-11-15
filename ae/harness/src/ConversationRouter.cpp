#include "ConversationRouter.hpp"

namespace avatar_harness {

const char* ExecutionRouteToString(ExecutionRoute route) {
    switch (route) {
        case ExecutionRoute::LOCAL_MEMORY: return "LOCAL_MEMORY";
        case ExecutionRoute::LOCAL_PERSONA: return "LOCAL_PERSONA";
        case ExecutionRoute::LOCAL_ACTION: return "LOCAL_ACTION";
        case ExecutionRoute::LOCAL_TOOL: return "LOCAL_TOOL";
        case ExecutionRoute::SLOT_MISSING: return "SLOT_MISSING";
        case ExecutionRoute::EDGE_SLM: return "EDGE_SLM";
        case ExecutionRoute::CLOUD_GATEWAY: return "CLOUD_GATEWAY";
        default: return "UNKNOWN";
    }
}

static bool IsComplexQuery(const std::string& query) {
    // 复杂逻辑特征：长句、代码、翻译、长篇写作、深度推理
    if (query.size() > 60) return true;
    if (query.find("写一段代码") != std::string::npos || query.find("编写代码") != std::string::npos) return true;
    if (query.find("翻译成英文") != std::string::npos || query.find("翻译为") != std::string::npos) return true;
    if (query.find("深度分析") != std::string::npos || query.find("请教你一个问题") != std::string::npos) return true;
    return false;
}

RouteDecision ConversationRouter::DecideRoute(const std::string& query, bool is_cloud_enabled, bool is_offline) {
    std::lock_guard<std::mutex> lock(mtx_);
    RouteDecision decision;

    // 1. 调用 core::IntentArbiter 进行结构化意图仲裁
    decision.arbitration = audio_agent::IntentArbiter::Arbitrate(query, last_route_, last_domain_);

    // 2. 显式记忆指令
    if (decision.arbitration.domain == audio_agent::ArbiterDomain::MEMORY_COMMAND) {
        decision.route = ExecutionRoute::LOCAL_MEMORY;
        decision.reason = "Explicit memory command prefix matched";
        last_route_ = "LOCAL_MEMORY";
        last_domain_ = "memory.command";
        return decision;
    }

    // 3. 人设切换指令
    if (decision.arbitration.domain == audio_agent::ArbiterDomain::PERSONA_SWITCH) {
        decision.route = ExecutionRoute::LOCAL_PERSONA;
        decision.reason = "Persona switch command matched";
        last_route_ = "LOCAL_PERSONA";
        last_domain_ = "persona.switch";
        return decision;
    }

    // 4. 动作指令
    if (decision.arbitration.domain == audio_agent::ArbiterDomain::ACTION_COMMAND) {
        decision.route = ExecutionRoute::LOCAL_ACTION;
        decision.reason = "Action command matched";
        last_route_ = "LOCAL_ACTION";
        last_domain_ = "action.command";
        return decision;
    }

    // 5. 槽位缺失追问
    if (decision.arbitration.status == audio_agent::ArbiterStatus::SLOT_MISSING) {
        decision.route = ExecutionRoute::SLOT_MISSING;
        decision.reason = "System tool slot missing";
        last_route_ = "SLOT_MISSING";
        last_domain_ = decision.arbitration.intent;
        return decision;
    }

    // 6. 系统工具完整匹配
    if (decision.arbitration.domain == audio_agent::ArbiterDomain::SYSTEM_TOOL &&
        decision.arbitration.status == audio_agent::ArbiterStatus::MATCHED) {
        decision.route = ExecutionRoute::LOCAL_TOOL;
        decision.reason = "Deterministic system tool matched";
        last_route_ = "LOCAL_TOOL";
        last_domain_ = decision.arbitration.intent;
        return decision;
    }

    // 7. 开放域对话：根据网络与复杂度分流至端侧快环 vs 云端慢环
    turn_count_++;
    if (is_offline || !is_cloud_enabled) {
        decision.route = ExecutionRoute::EDGE_SLM;
        decision.reason = "Offline or cloud disabled, fallback to Edge SLM";
        last_route_ = "EDGE_SLM";
        last_domain_ = "dialog.open_ended";
        return decision;
    }

    if (IsComplexQuery(query)) {
        decision.route = ExecutionRoute::CLOUD_GATEWAY;
        decision.reason = "Complex reasoning or long context, routed to Cloud Gateway";
        last_route_ = "CLOUD_GATEWAY";
        last_domain_ = "dialog.open_ended";
        return decision;
    }

    // 默认极速端侧优先
    decision.route = ExecutionRoute::EDGE_SLM;
    decision.reason = "Edge SLM fast-path dialogue";
    last_route_ = "EDGE_SLM";
    last_domain_ = "dialog.open_ended";
    return decision;
}

void ConversationRouter::ResetContext() {
    std::lock_guard<std::mutex> lock(mtx_);
    last_route_.clear();
    last_domain_.clear();
    turn_count_ = 0;
}

std::string ConversationRouter::GetLastRoute() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return last_route_;
}

std::string ConversationRouter::GetLastDomain() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return last_domain_;
}

} // namespace avatar_harness
