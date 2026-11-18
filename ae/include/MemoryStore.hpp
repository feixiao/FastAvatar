#pragma once

#include "platform/IFileSystem.hpp"
#include "ThreeTierMemory.hpp"

#include <string>
#include <vector>
#include <mutex>
#include <memory>
#include <functional>

namespace avatar_harness {

/**
 * @brief 用户画像条目 (结构化偏好与身份标签)
 */
struct ProfileItem {
    std::string category;  ///< identity, preference, habit, work
    std::string key;       ///< name, coffee, wake_up_time, etc.
    std::string value;     ///< 张三, 美式咖啡, 07:30
    int64_t updated_at_ms{0};
};

/**
 * @brief 记忆事件/备忘条目
 */
struct EpisodeItem {
    std::string summary;
    std::vector<std::string> tags;
    int64_t created_at_ms{0};
};

/**
 * @brief 第四层：情感心智模型画像 (Affective User Profile - 对齐 Honcho)
 */
struct AffectiveProfile {
    std::vector<std::string> stressors;        ///< 压力源 / 情绪触发点 (Triggers)
    std::vector<std::string> anti_patterns;    ///< 沟通禁忌 (例如 "不要说你要冷静", "禁止客服腔")
    std::vector<std::string> soothing_anchors; ///< 安抚锚点 (例如 "喜欢聊宠物", "直接给第一步行动")
    std::string preferred_persona_on_sad{"companion"}; ///< 悲伤时偏好人设
};

/**
 * @brief 统一持久化记忆存储 (MemoryStore)
 * 
 * 职责：
 * 1. 管理用户长期事实 (Facts)、结构化画像 (Profiles)、情境事件 (Episodes)；
 * 2. 负责冷启动从磁盘加载并灌入 core::ThreeTierMemory L3；
 * 3. 监听 core 运行时的 L3 增量变更并原子写盘；
 * 4. 组装符合系统提示词注入规范的记忆上下文。
 */
class MemoryStore {
public:
    explicit MemoryStore(std::shared_ptr<IFileSystem> fs, std::string filename = "memory.json");
    ~MemoryStore() = default;

    // 持久化 I/O
    bool Load(const std::string& custom_path = "");
    bool Save(const std::string& custom_path = "");

    // 长期事实 (Facts - 与 core::ThreeTierMemory 对齐)
    void AddFact(const std::string& fact_text, int64_t timestamp_ms = 0);
    void InjectFacts(const std::vector<audio_agent::MemoryFact>& facts);
    bool RemoveFact(const std::string& fact_text);
    void ClearFacts();
    std::vector<audio_agent::MemoryFact> GetAllFacts() const;
    std::vector<std::string> GetAllFactTexts() const;

    // 结构化画像 (Profiles)
    void SetProfile(const std::string& category, const std::string& key, const std::string& value);
    std::string GetProfile(const std::string& category, const std::string& key) const;
    bool DeleteProfile(const std::string& category, const std::string& key);
    std::vector<ProfileItem> GetAllProfiles() const;

    // 事件备忘 (Episodes)
    void AddEpisode(const std::string& summary, const std::vector<std::string>& tags = {});
    std::vector<EpisodeItem> GetRecentEpisodes(size_t limit = 10) const;

    // 情感心智画像 (Affective Profile - Honcho Layer)
    AffectiveProfile GetAffectiveProfile() const;
    void SetAffectiveProfile(const AffectiveProfile& profile);
    void AddStressor(const std::string& stressor);
    void AddAntiPattern(const std::string& anti_pattern);
    void AddSoothingAnchor(const std::string& anchor);
    std::string FormatAffectivePrompt() const;

    // 提示词组装
    std::string FormatMemoryPrompt() const;

    // 序列化与反序列化
    std::string ToJson() const;
    bool FromJson(const std::string& json_str);

    // 变更观察者
    void SetOnChangedCallback(std::function<void()> cb) {
        std::lock_guard<std::mutex> lock(mtx_);
        on_changed_ = std::move(cb);
    }

private:
    std::shared_ptr<IFileSystem> fs_;
    std::string filename_;
    mutable std::mutex mtx_;
    std::mutex save_mtx_; // 串行化 Save()；顺序 save_mtx_ -> mtx_

    std::vector<audio_agent::MemoryFact> facts_;
    std::vector<ProfileItem> profiles_;
    std::vector<EpisodeItem> episodes_;

    std::function<void()> on_changed_;

    void NotifyChangedLocked();
    AffectiveProfile affective_profile_;
};

} // namespace avatar_harness
