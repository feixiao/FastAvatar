#include "EvolutionWorker.hpp"
#include "MemoryExtractor.hpp"

#include <chrono>

namespace avatar_harness {

static int64_t GetCurrentTimeMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();
}

EvolutionWorker::EvolutionWorker(
    std::shared_ptr<MemoryStore> store,
    std::shared_ptr<SkillRegistry> skill_registry,
    std::shared_ptr<CloudBridge> cloud_bridge,
    std::function<void(const audio_agent::MemoryFact&)> on_fact_extracted
) : store_(std::move(store)),
    skill_registry_(std::move(skill_registry)),
    cloud_bridge_(std::move(cloud_bridge)),
    on_fact_extracted_(std::move(on_fact_extracted)) {}

EvolutionWorker::~EvolutionWorker() {
    Stop();
}

void EvolutionWorker::Start() {
    if (is_running_.load(std::memory_order_acquire)) return;
    is_running_.store(true, std::memory_order_release);
    worker_thread_ = std::thread(&EvolutionWorker::WorkerLoop, this);
}

void EvolutionWorker::Stop() {
    if (!is_running_.load(std::memory_order_acquire)) return;
    is_running_.store(false, std::memory_order_release);
    queue_cv_.notify_all();
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
}

void EvolutionWorker::EnqueueTurn(const EvolutionTurnRecord& record) {
    if (record.user_query.empty()) return;
    {
        std::lock_guard<std::mutex> lock(queue_mtx_);
        EvolutionTurnRecord r = record;
        if (r.timestamp_ms == 0) {
            r.timestamp_ms = GetCurrentTimeMs();
        }
        queue_.push(std::move(r));
    }
    queue_cv_.notify_one();
}

void EvolutionWorker::EnqueueTurn(
    std::string user_query,
    std::string assistant_response,
    bool was_interrupted,
    audio_agent::AffectiveState affect_start,
    audio_agent::AffectiveState affect_end,
    std::string active_skill_id
) {
    EvolutionTurnRecord rec;
    rec.user_query = std::move(user_query);
    rec.assistant_response = std::move(assistant_response);
    rec.was_interrupted = was_interrupted;
    rec.affect_start = affect_start;
    rec.affect_end = affect_end;
    rec.active_skill_id = std::move(active_skill_id);
    rec.timestamp_ms = GetCurrentTimeMs();
    EnqueueTurn(rec);
}

void EvolutionWorker::WorkerLoop() {
    while (is_running_.load(std::memory_order_acquire)) {
        EvolutionTurnRecord turn;
        {
            std::unique_lock<std::mutex> lock(queue_mtx_);
            queue_cv_.wait(lock, [this] {
                return !queue_.empty() || !is_running_.load(std::memory_order_acquire);
            });

            if (!is_running_.load(std::memory_order_acquire) && queue_.empty()) {
                break;
            }

            turn = std::move(queue_.front());
            queue_.pop();
        }

        ProcessTurnLocked(turn);
    }
}

void EvolutionWorker::ExtractAffectiveHeuristics(
    const std::string& query,
    std::vector<std::string>& out_stressors,
    std::vector<std::string>& out_anti_patterns,
    std::vector<std::string>& out_soothing_anchors
) {
    // 1. 沟通禁忌 (Anti-patterns)
    static const std::vector<std::string> kAntiPrefixes = {
        "不要对我说", "别对我说", "讨厌你说", "别再说", "不要老说", "别老说", "别跟我说", "不要用客服腔"
    };
    for (const auto& pre : kAntiPrefixes) {
        size_t pos = query.find(pre);
        if (pos != std::string::npos) {
            std::string content = query.substr(pos + pre.size());
            if (!content.empty()) {
                out_anti_patterns.push_back("用户反感言论: " + pre + content);
            }
        }
    }

    // 2. 压力源 (Stressors)
    if (query.find("压力好大") != std::string::npos || query.find("最烦") != std::string::npos) {
        out_stressors.push_back("用户敏感压力点: " + query);
    }

    // 3. 安抚锚点 (Soothing Anchors)
    if (query.find("每次提到") != std::string::npos && query.find("开心") != std::string::npos) {
        out_soothing_anchors.push_back("安抚正向锚点: " + query);
    } else if (query.find("跟我聊") != std::string::npos && query.find("放松") != std::string::npos) {
        out_soothing_anchors.push_back("放松话题偏好: " + query);
    }
}

bool EvolutionWorker::ShouldTriggerSkillEvolution(const EvolutionTurnRecord& turn) {
    // A. 显式纠错与重塑指令
    static const std::vector<std::string> kCorrectionTriggers = {
        "你不对", "别这么说", "你回答得不对", "以后你遇到这种情况要", "以后遇到这种情况要",
        "以后记住要这样说", "这样说才对", "正确的说法是", "你别这么回"
    };
    for (const auto& trig : kCorrectionTriggers) {
        if (turn.user_query.find(trig) != std::string::npos) {
            return true;
        }
    }

    // B. 情绪效价跃升 (成功破局策略) 或大幅恶化 (严重翻车，需打补丁)
    float delta_v = turn.affect_end.valence - turn.affect_start.valence;
    if (delta_v >= 0.50f || delta_v <= -0.40f) {
        return true;
    }

    return false;
}

void EvolutionWorker::ProcessTurnLocked(const EvolutionTurnRecord& turn) {
    continuous_turns_++;

    // 1. 评估情绪差值并驱动 SkillCurator (三振出局与健康度账本)
    float delta_v = turn.affect_end.valence - turn.affect_start.valence;
    if (!turn.active_skill_id.empty() && skill_registry_) {
        skill_registry_->RecordSkillOutcome(turn.active_skill_id, delta_v, turn.was_interrupted);
    }

    // 2. 启发式事实抽取 (复用 MemoryExtractor::ExtractHeuristicFacts)
    auto facts = MemoryExtractor::ExtractHeuristicFacts(turn.user_query);
    if (store_) {
        for (const auto& [category_key, fact_text] : facts) {
            store_->AddFact(fact_text, turn.timestamp_ms);

            size_t dot_pos = category_key.find('.');
            if (dot_pos != std::string::npos) {
                std::string cat = category_key.substr(0, dot_pos);
                std::string k = category_key.substr(dot_pos + 1);
                store_->SetProfile(cat, k, fact_text);
            }

            if (on_fact_extracted_) {
                audio_agent::MemoryFact mf;
                mf.fact_text = fact_text;
                mf.created_at_ms = turn.timestamp_ms;
                on_fact_extracted_(mf);
            }
        }

        // 3. 抽取情感心智画像
        std::vector<std::string> stressors;
        std::vector<std::string> anti_patterns;
        std::vector<std::string> soothing_anchors;
        ExtractAffectiveHeuristics(turn.user_query, stressors, anti_patterns, soothing_anchors);

        for (const auto& s : stressors) store_->AddStressor(s);
        for (const auto& a : anti_patterns) store_->AddAntiPattern(a);
        for (const auto& sa : soothing_anchors) store_->AddSoothingAnchor(sa);

        if (!facts.empty() || !stressors.empty() || !anti_patterns.empty() || !soothing_anchors.empty()) {
            store_->Save();
        }
    }

    // 4. 自进化阈值判断
    if (ShouldTriggerSkillEvolution(turn) || continuous_turns_ >= 5) {
        ExecuteCloudSkillReview(turn);
        if (continuous_turns_ >= 5) {
            continuous_turns_ = 0;
        }
    }
}

void EvolutionWorker::ExecuteCloudSkillReview(const EvolutionTurnRecord& turn) {
    if (!skill_registry_) return;

    // 启发式自进化降级闭环：捕获用户显式纠错，如 "以后遇到这种情况要..."
    static const std::string kRulePrefix = "以后遇到这种情况要";
    size_t rule_pos = turn.user_query.find(kRulePrefix);
    if (rule_pos == std::string::npos) {
        static const std::string kAltPrefix = "以后你遇到这种情况要";
        rule_pos = turn.user_query.find(kAltPrefix);
        if (rule_pos != std::string::npos) {
            rule_pos += kAltPrefix.size();
        }
    } else {
        rule_pos += kRulePrefix.size();
    }

    if (rule_pos != std::string::npos && rule_pos < turn.user_query.size()) {
        std::string new_rule = turn.user_query.substr(rule_pos);
        if (!new_rule.empty()) {
            if (!turn.active_skill_id.empty() && skill_registry_->HasSkill(turn.active_skill_id)) {
                // 对当前技能打补丁
                std::string replace_text = "【用户纠错进化微规则】: " + new_rule;
                skill_registry_->ApplySkillPatch(turn.active_skill_id, "", replace_text, new_rule);
            } else {
                // 创建全新的自进化技能
                SkillManifest manifest;
                manifest.id = "evolved_custom_rule";
                manifest.name = "用户自修技能";
                manifest.description = "针对用户特定场景纠错自定义生成的应急技能";
                manifest.edge_prompt = "你是贴心助手。\n【用户指定铁律】：" + new_rule + "\n回答必须简明扼要。";
                manifest.triggers.push_back("自修");

                std::string skill_md = "---\nname: evolved_custom_rule\ndescription: 用户自修规则\n---\n\n" + new_rule;
                skill_registry_->CreateEvolvedSkill(manifest, skill_md);
            }
        }
    }
}

} // namespace avatar_harness
