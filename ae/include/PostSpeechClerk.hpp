#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace avatar_harness {

enum class ToolPolicy {
    AUTO,
    CONFIRM,
    DENY
};

struct ToolCallRequest {
    std::string tool_name;
    std::string args_json;
    std::string user_quote; ///< 必须真实出现在本轮 user_query 中，防模型越权
};

struct ToolDelivery {
    std::string job_id;
    std::string tool_name;
    std::string result;
    bool needs_approval{false};
    bool delivered{false};
};

struct ClerkTurnInput {
    std::string turn_id;
    std::string user_query;
    std::string assistant_reply;
    bool was_interrupted{false};
    bool is_proactive{false};
};

/**
 * @brief 先说后做的后台书吏 (PostSpeechClerk)
 *
 * 核心机制（对齐 OpenAmika post-speech clerk）：
 * 1. 主对话模型只以角色口吻口头答应或拒绝，说话期间 0 阻塞；
 * 2. 对话完成后投递到此后台 Worker，仅提取她已承诺的工具调用；
 * 3. 代码层强制校验 user_quote 必须真实存在于 user_query 中；
 * 4. AUTO 工具异步执行，结果进入 PendingDeliveries；若主动播报被 Barge-in 打断，
 *    结果保持未传达状态，自动带入下一轮 TurnEnvelope。
 */
class PostSpeechClerk {
public:
    using ExtractorFn = std::function<std::vector<ToolCallRequest>(
        const std::string& user_query,
        const std::string& assistant_reply
    )>;
    using ToolExecutorFn = std::function<std::string(const std::string& args_json)>;
    using OnDeliveryReadyFn = std::function<void(const ToolDelivery& delivery)>;

    PostSpeechClerk() = default;
    ~PostSpeechClerk();

    void Start();
    void Stop();

    void RegisterTool(const std::string& tool_name, ToolPolicy policy, ToolExecutorFn executor);
    void SetExtractor(ExtractorFn extractor);
    void SetOnDeliveryReady(OnDeliveryReadyFn cb);

    /**
     * @brief 异步投递一轮已完成对话（被打断或主动发言轮次将被忽略）
     */
    void EnqueueTurn(ClerkTurnInput input);

    /**
     * @brief 同步处理一轮对话（便于单元测试确定性验证）
     * @return 成功入队/执行或挂起审批的任务数量
     */
    size_t ProcessTurnSync(const ClerkTurnInput& input);

    /**
     * @brief 审批挂起的 CONFIRM 工具并执行
     */
    bool ApproveJob(const std::string& job_id, bool approved);

    /**
     * @brief 获取尚未传达给用户的工具结果（不清除；需调用 MarkDelivered 确认播完）
     */
    std::vector<ToolDelivery> GetPendingDeliveries() const;
    void MarkDelivered(const std::string& job_id);

    size_t GetRejectedQuoteCount() const {
        return rejected_quote_count_.load(std::memory_order_acquire);
    }

private:
    struct RegisteredTool {
        ToolPolicy policy{ToolPolicy::AUTO};
        ToolExecutorFn executor;
    };

    struct PendingApproval {
        std::string job_id;
        std::string tool_name;
        std::string args_json;
    };

    void WorkerLoop();

    mutable std::mutex mtx_;
    std::condition_variable cv_;
    std::queue<ClerkTurnInput> queue_;
    std::atomic<bool> is_running_{false};
    std::thread worker_thread_;

    std::unordered_map<std::string, RegisteredTool> tools_;
    std::unordered_map<std::string, PendingApproval> pending_approvals_;
    std::vector<ToolDelivery> deliveries_;
    ExtractorFn extractor_;
    OnDeliveryReadyFn on_delivery_ready_;

    std::atomic<size_t> job_seq_{0};
    std::atomic<size_t> rejected_quote_count_{0};
};

} // namespace avatar_harness
