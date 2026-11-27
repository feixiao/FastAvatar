#pragma once

#include "MemoryStore.hpp"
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

/**
 * @brief 异步记忆抽取器 (MemoryExtractor)
 * 
 * 核心设计：
 * 1. 独立低优先级后台工作线程，不抢占主对话循环与音频采播；
 * 2. 接收每轮完成的对话 (OnTurnCompleted)，自动分析识别用户在对话中无意流露出的长期事实与偏好；
 * 3. 抽取结果立即同步持久化至 MemoryStore，并即时注入 core::ThreeTierMemory L3。
 */
class MemoryExtractor {
public:
    struct TurnData {
        std::string user_query;
        std::string assistant_response;
        bool was_interrupted{false};
        int attempts{0};
        int64_t next_retry_at_ms{0};
    };

    using EvidenceExtractorFunc = std::function<bool(const TurnData& turn, std::vector<EvidenceItem>& out_evidences)>;

    explicit MemoryExtractor(
        std::shared_ptr<MemoryStore> store,
        std::function<void(const audio_agent::MemoryFact&)> on_fact_extracted = nullptr
    );
    ~MemoryExtractor();

    void Start();
    void Stop();

    /**
     * @brief 异步投递对话轮次等待分析提取
     */
    void EnqueueTurn(std::string user_query, std::string assistant_response, bool was_interrupted = false);

    /**
     * @brief 请求在后台线程执行一次 MemoryStore::Save()（多次请求合并为一次写盘）
     * 供 core 线程回调使用，调用方不做任何文件 I/O。Stop() 后的未决请求不再执行，由 Harness::Stop 兜底落盘。
     */
    void RequestSave();

    /**
     * @brief 纯规则极速启发式抽取 (耗时 < 0.1ms，零 API 开销)
     * @return 抽取的偏好/事实列表
     */
    static std::vector<std::pair<std::string, std::string>> ExtractHeuristicFacts(const std::string& user_query);

    /**
     * @brief 无摘要证据抽取：同时产出结构化 claim 与严格来自 user_query 的 raw_quote
     */
    static std::vector<EvidenceItem> ExtractHeuristicEvidences(const std::string& user_query);

    void SetCustomEvidenceExtractor(EvidenceExtractorFunc fn) {
        std::lock_guard<std::mutex> lock(queue_mtx_);
        custom_evidence_extractor_ = std::move(fn);
    }

    size_t GetRetryQueueSize() const {
        std::lock_guard<std::mutex> lock(queue_mtx_);
        return retry_queue_.size();
    }

    size_t GetFailedJobCount() const {
        return failed_jobs_.load(std::memory_order_acquire);
    }

private:
    void WorkerLoop();

    std::shared_ptr<MemoryStore> store_;
    std::function<void(const audio_agent::MemoryFact&)> on_fact_extracted_;

    std::atomic<bool> is_running_{false};
    mutable std::mutex queue_mtx_;
    std::condition_variable queue_cv_;
    std::queue<TurnData> queue_;
    std::vector<TurnData> retry_queue_;
    EvidenceExtractorFunc custom_evidence_extractor_;
    std::atomic<size_t> failed_jobs_{0};
    bool save_requested_{false}; // guarded by queue_mtx_
    std::thread worker_thread_;
};

} // namespace avatar_harness
