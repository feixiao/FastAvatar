#include "MemoryExtractor.hpp"

#include <chrono>
#include <utility>

namespace avatar_harness {

static int64_t GetCurrentTimeMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();
}

MemoryExtractor::MemoryExtractor(
    std::shared_ptr<MemoryStore> store,
    std::function<void(const audio_agent::MemoryFact&)> on_fact_extracted
) : store_(std::move(store)), on_fact_extracted_(std::move(on_fact_extracted)) {}

MemoryExtractor::~MemoryExtractor() {
    Stop();
}

void MemoryExtractor::Start() {
    if (is_running_.load(std::memory_order_acquire)) return;
    is_running_.store(true, std::memory_order_release);
    worker_thread_ = std::thread(&MemoryExtractor::WorkerLoop, this);
}

void MemoryExtractor::Stop() {
    if (!is_running_.load(std::memory_order_acquire)) return;
    is_running_.store(false, std::memory_order_release);
    queue_cv_.notify_all();
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
}

void MemoryExtractor::EnqueueTurn(std::string user_query, std::string assistant_response, bool was_interrupted) {
    if (user_query.empty()) return;
    {
        std::lock_guard<std::mutex> lock(queue_mtx_);
        queue_.push(TurnData{std::move(user_query), std::move(assistant_response), was_interrupted});
    }
    queue_cv_.notify_one();
}

std::vector<std::pair<std::string, std::string>> MemoryExtractor::ExtractHeuristicFacts(const std::string& query) {
    std::vector<std::pair<std::string, std::string>> facts;

    // 1. 音乐喜好
    if (query.find("最喜欢听") != std::string::npos) {
        size_t pos = query.find("最喜欢听");
        std::string music = query.substr(pos + std::string("最喜欢听").size());
        if (!music.empty()) {
            facts.emplace_back("preference.music", "用户最喜欢听：" + music);
        }
    } else if (query.find("喜欢听") != std::string::npos) {
        size_t pos = query.find("喜欢听");
        std::string music = query.substr(pos + std::string("喜欢听").size());
        if (!music.empty()) {
            facts.emplace_back("preference.music", "用户喜欢听：" + music);
        }
    }

    // 2. 饮品/食物
    if (query.find("常喝") != std::string::npos) {
        size_t pos = query.find("常喝");
        std::string drink = query.substr(pos + std::string("常喝").size());
        if (!drink.empty()) {
            facts.emplace_back("preference.drink", "用户常喝：" + drink);
        }
    }

    // 3. 居住/城市
    if (query.find("我住在") != std::string::npos) {
        size_t pos = query.find("我住在");
        std::string loc = query.substr(pos + std::string("我住在").size());
        if (!loc.empty()) {
            facts.emplace_back("identity.location", "用户居住在：" + loc);
        }
    }

    // 4. 职业
    if (query.find("我是做") != std::string::npos && query.find("的") != std::string::npos) {
        size_t pos = query.find("我是做");
        size_t end = query.find("的", pos);
        if (end > pos) {
            std::string job = query.substr(pos + std::string("我是做").size(), end - (pos + std::string("我是做").size()));
            if (!job.empty()) {
                facts.emplace_back("work.occupation", "用户职业：" + job);
            }
        }
    }

    return facts;
}

std::vector<EvidenceItem> MemoryExtractor::ExtractHeuristicEvidences(const std::string& query) {
    std::vector<EvidenceItem> out;
    auto facts = ExtractHeuristicFacts(query);
    for (const auto& kv : facts) {
        EvidenceItem ev;
        ev.claim = kv.second;
        // 抽取严格来自 query 的原话切片（校验通过才入库）
        ev.raw_quote = query;
        ev.tags.push_back(kv.first);
        out.push_back(std::move(ev));
    }
    return out;
}

void MemoryExtractor::RequestSave() {
    {
        std::lock_guard<std::mutex> lock(queue_mtx_);
        save_requested_ = true;
    }
    queue_cv_.notify_one();
}

void MemoryExtractor::WorkerLoop() {
    while (is_running_.load(std::memory_order_acquire)) {
        TurnData turn;
        bool has_turn = false;
        {
            std::unique_lock<std::mutex> lock(queue_mtx_);
            queue_cv_.wait(lock, [this]() {
                return !queue_.empty() || save_requested_ || !is_running_.load(std::memory_order_acquire);
            });
            if (!is_running_.load(std::memory_order_acquire)) break;
            if (!queue_.empty()) {
                turn = std::move(queue_.front());
                queue_.pop();
                has_turn = true;
            }
        }

        bool updated = false;
        if (has_turn) {
            EvidenceExtractorFunc custom_fn;
            {
                std::lock_guard<std::mutex> lock(queue_mtx_);
                custom_fn = custom_evidence_extractor_;
            }

            if (custom_fn) {
                std::vector<EvidenceItem> extracted;
                if (custom_fn(turn, extracted)) {
                    for (auto& ev : extracted) {
                        if (store_ && store_->AddEvidence(ev, turn.user_query)) {
                            updated = true;
                        }
                    }
                } else {
                    // 瞬态失败：指数退避重试 (60s -> 300s -> 1200s)，最多 3 次
                    static constexpr int64_t kBackoffMs[3] = {60000, 300000, 1200000};
                    turn.attempts += 1;
                    if (turn.attempts <= 3) {
                        turn.next_retry_at_ms = GetCurrentTimeMs() + kBackoffMs[turn.attempts - 1];
                        std::lock_guard<std::mutex> lock(queue_mtx_);
                        retry_queue_.push_back(std::move(turn));
                    } else {
                        failed_jobs_.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            } else {
                // 内置启发式抽取：同时写入兼容 Fact 与无摘要 Evidence
                for (const auto& item : ExtractHeuristicFacts(turn.user_query)) {
                    if (store_) {
                        store_->AddFact(item.second);
                        EvidenceItem ev;
                        ev.claim = item.second;
                        ev.raw_quote = turn.user_query;
                        ev.tags.push_back(item.first);
                        store_->AddEvidence(std::move(ev), turn.user_query);
                        updated = true;
                    }
                    if (on_fact_extracted_) {
                        audio_agent::MemoryFact mf;
                        mf.fact_text = item.second;
                        mf.created_at_ms = GetCurrentTimeMs();
                        on_fact_extracted_(mf);
                    }
                }
            }
        }

        // 检查到期重试任务
        {
            int64_t now_ms = GetCurrentTimeMs();
            std::lock_guard<std::mutex> lock(queue_mtx_);
            for (auto it = retry_queue_.begin(); it != retry_queue_.end();) {
                if (it->next_retry_at_ms <= now_ms) {
                    queue_.push(std::move(*it));
                    it = retry_queue_.erase(it);
                } else {
                    ++it;
                }
            }
        }

        // 合并本轮抽取与 RequestSave()（含 on_fact_extracted_ 回流触发的请求），只写一次盘
        {
            std::lock_guard<std::mutex> lock(queue_mtx_);
            updated = std::exchange(save_requested_, false) || updated;
        }
        if (updated && store_) {
            store_->Save();
        }
    }
}

} // namespace avatar_harness
