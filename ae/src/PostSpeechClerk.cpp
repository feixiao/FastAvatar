#include "PostSpeechClerk.hpp"
#include "MemoryStore.hpp"

#include <algorithm>

namespace avatar_harness {

PostSpeechClerk::~PostSpeechClerk() {
    Stop();
}

void PostSpeechClerk::Start() {
    if (is_running_.load(std::memory_order_acquire)) return;
    is_running_.store(true, std::memory_order_release);
    worker_thread_ = std::thread(&PostSpeechClerk::WorkerLoop, this);
}

void PostSpeechClerk::Stop() {
    if (!is_running_.load(std::memory_order_acquire)) return;
    is_running_.store(false, std::memory_order_release);
    cv_.notify_all();
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
}

void PostSpeechClerk::RegisterTool(const std::string& tool_name, ToolPolicy policy, ToolExecutorFn executor) {
    std::lock_guard<std::mutex> lock(mtx_);
    tools_[tool_name] = RegisteredTool{policy, std::move(executor)};
}

void PostSpeechClerk::SetExtractor(ExtractorFn extractor) {
    std::lock_guard<std::mutex> lock(mtx_);
    extractor_ = std::move(extractor);
}

void PostSpeechClerk::SetOnDeliveryReady(OnDeliveryReadyFn cb) {
    std::lock_guard<std::mutex> lock(mtx_);
    on_delivery_ready_ = std::move(cb);
}

void PostSpeechClerk::EnqueueTurn(ClerkTurnInput input) {
    if (input.was_interrupted || input.is_proactive || input.user_query.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mtx_);
        queue_.push(std::move(input));
    }
    cv_.notify_one();
}

size_t PostSpeechClerk::ProcessTurnSync(const ClerkTurnInput& input) {
    if (input.was_interrupted || input.is_proactive || input.user_query.empty()) {
        return 0;
    }

    ExtractorFn extractor;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        extractor = extractor_;
    }
    if (!extractor) {
        return 0;
    }

    auto requests = extractor(input.user_query, input.assistant_reply);
    size_t accepted = 0;

    for (const auto& req : requests) {
        // 原话引用强校验：防止大模型擅自发起用户未要求的工具调用
        if (!MemoryStore::VerifyRawQuote(input.user_query, req.user_quote)) {
            rejected_quote_count_.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        RegisteredTool reg;
        OnDeliveryReadyFn cb;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = tools_.find(req.tool_name);
            if (it == tools_.end()) continue;
            reg = it->second;
            cb = on_delivery_ready_;
        }

        if (reg.policy == ToolPolicy::DENY) {
            continue;
        }

        std::string job_id = "job-" + std::to_string(job_seq_.fetch_add(1, std::memory_order_relaxed) + 1);
        if (reg.policy == ToolPolicy::CONFIRM) {
            ToolDelivery delivery;
            delivery.job_id = job_id;
            delivery.tool_name = req.tool_name;
            delivery.needs_approval = true;
            delivery.result = "等待用户确认执行工具: " + req.tool_name;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                pending_approvals_[job_id] = PendingApproval{job_id, req.tool_name, req.args_json};
                deliveries_.push_back(delivery);
            }
            if (cb) cb(delivery);
            accepted++;
            continue;
        }

        // ToolPolicy::AUTO -> 执行工具并写入待传达列表
        std::string result = reg.executor ? reg.executor(req.args_json) : "";
        ToolDelivery delivery;
        delivery.job_id = job_id;
        delivery.tool_name = req.tool_name;
        delivery.result = std::move(result);
        delivery.needs_approval = false;
        delivery.delivered = false;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            deliveries_.push_back(delivery);
        }
        if (cb) cb(delivery);
        accepted++;
    }

    return accepted;
}

bool PostSpeechClerk::ApproveJob(const std::string& job_id, bool approved) {
    PendingApproval pending;
    RegisteredTool reg;
    OnDeliveryReadyFn cb;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = pending_approvals_.find(job_id);
        if (it == pending_approvals_.end()) return false;
        pending = it->second;
        pending_approvals_.erase(it);

        // 将原挂起提示标记为已处理
        for (auto& d : deliveries_) {
            if (d.job_id == job_id) {
                d.delivered = true;
                break;
            }
        }

        if (!approved) return true;
        auto tit = tools_.find(pending.tool_name);
        if (tit == tools_.end()) return false;
        reg = tit->second;
        cb = on_delivery_ready_;
    }

    std::string result = reg.executor ? reg.executor(pending.args_json) : "";
    ToolDelivery delivery;
    delivery.job_id = job_id + "-exec";
    delivery.tool_name = pending.tool_name;
    delivery.result = std::move(result);
    delivery.needs_approval = false;
    delivery.delivered = false;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        deliveries_.push_back(delivery);
    }
    if (cb) cb(delivery);
    return true;
}

std::vector<ToolDelivery> PostSpeechClerk::GetPendingDeliveries() const {
    std::lock_guard<std::mutex> lock(mtx_);
    std::vector<ToolDelivery> out;
    for (const auto& d : deliveries_) {
        if (!d.delivered) {
            out.push_back(d);
        }
    }
    return out;
}

void PostSpeechClerk::MarkDelivered(const std::string& job_id) {
    std::lock_guard<std::mutex> lock(mtx_);
    for (auto& d : deliveries_) {
        if (d.job_id == job_id) {
            d.delivered = true;
            break;
        }
    }
}

void PostSpeechClerk::WorkerLoop() {
    while (is_running_.load(std::memory_order_acquire)) {
        ClerkTurnInput input;
        bool has_item = false;
        {
            std::unique_lock<std::mutex> lock(mtx_);
            cv_.wait(lock, [this]() {
                return !queue_.empty() || !is_running_.load(std::memory_order_acquire);
            });
            if (!is_running_.load(std::memory_order_acquire)) break;
            if (!queue_.empty()) {
                input = std::move(queue_.front());
                queue_.pop();
                has_item = true;
            }
        }
        if (has_item) {
            ProcessTurnSync(input);
        }
    }
}

} // namespace avatar_harness
