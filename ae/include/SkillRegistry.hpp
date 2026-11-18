#pragma once

#include "CompanionPersona.hpp"
#include "platform/IFileSystem.hpp"
#include "EmotionTypes.hpp"

#include <string>
#include <vector>
#include <unordered_map>
#include <memory>
#include <mutex>

namespace avatar_harness {

/**
 * @brief 外部技能元数据清单定义 (Skill Manifest)
 */
struct SkillManifest {
    std::string id;                 ///< 技能唯一标识符 (例如 "goutoujunshi")
    std::string name;               ///< 显示名称 (例如 "狗头军师")
    std::string version{"1.0.0"};   ///< 版本号
    std::string author;             ///< 贡献者/社区维护者
    std::string description;        ///< 技能概述
    std::string voice_tag{"zh-CN-YunxiNeural"}; ///< 推荐发音音色
    float speech_rate{1.0f};        ///< 语速因子 (0.8 ~ 1.5)
    std::string confirmation_msg;   ///< 口语切换即时确认播报
    std::vector<std::string> triggers; ///< 口语唤醒与触发短语列表
    std::string system_prompt;      ///< 纯口语发音约束 System Prompt
    std::string edge_prompt;        ///< 专为端侧 3B 小模型深度蒸馏的极简 Prompt (<250 Tokens，含 Few-shot 样本)
    std::string knowledge_dir;      ///< 领域知识库相对路径 (例如 "references")
    std::string entry_file;         ///< 核心描述入口文件 (例如 "SKILL.md")
    std::string root_dir;           ///< 技能在宿主文件系统中的绝对根路径
    bool is_active{true};           ///< 是否激活
    bool is_evolved{false};           ///< 是否为运行时自主进化的动态技能
    std::string status{"active"};     ///< 状态 ("active", "stale", "archived")
    int version_num{1};               ///< 内部递增数字版本号
    int64_t last_used_timestamp_ms{0}; ///< 上次触发时间戳 (毫秒)
    int use_count{0};                 ///< 累计调用次数
    int consecutive_negative_count{0}; ///< 连续负反馈计数 (三振出局用)
    float avg_valence_delta{0.0f};    ///< 平均情绪效价增益 EMA
    std::vector<std::string> mood_triggers; ///< 情绪触发标签 (例如 "FRUSTRATED", "ANXIOUS")
};

/**
 * @brief 动态技能注册与知识注入中枢 (SkillRegistry)
 * 
 * 职责：
 * 1. 扫描与热加载指定目录下的技能包 (skill.json / SKILL.md)；
 * 2. 毫秒级匹配用户口语 query 中的技能触发词；
 * 3. 动态同步到 CompanionPersonaManager，使伴侣引擎可无缝感知外部技能；
 * 4. Progressive Disclosure: 结合用户提问与技能知识库 (references/)，按需组装精炼 Prompt；
 * 5. 支持热重载与生命周期管理，完全解耦 C++ 核心库与外部开源技能包。
 */
class SkillRegistry {
public:
    explicit SkillRegistry(std::shared_ptr<IFileSystem> fs = nullptr);
    ~SkillRegistry() = default;

    /**
     * @brief 扫描根目录下的所有子目录并批量加载技能包
     * @param skills_root_dir 包含技能包子文件夹的路径 (如 "assets/skills")
     * @return 成功加载并激活的技能数量
     */
    size_t DiscoverAndLoad(const std::string& skills_root_dir);

    /**
     * @brief 加载单个技能目录
     * @param dir_path 某个具体技能的目录路径 (如 "assets/skills/goutoujunshi")
     * @return 成功加载返回 true
     */
    bool LoadSkillFromDirectory(const std::string& dir_path);

    /**
     * @brief 手动显式注册技能对象
     */
    void RegisterSkill(const SkillManifest& manifest);

    /**
     * @brief 获取指定 ID 的技能清单
     */
    bool GetSkill(const std::string& id, SkillManifest& out_skill) const;

    /**
     * @brief 获取所有已注册的技能列表
     */
    std::vector<SkillManifest> GetAllSkills() const;

    /**
     * @brief 获取已注册的技能总数
     */
    size_t GetSkillCount() const;

    /**
     * @brief 匹配用户口语中是否包含某个技能的触发词
     * @param query 用户输入的口语转写文本
     * @return 匹配到的技能 ID，若无匹配返回空字符串
     */
    std::string MatchTrigger(const std::string& query) const;

    /**
     * @brief 结合用户口语与多模态情绪状态匹配技能 (支持意图或情绪触发)
     */
    std::string MatchTriggerWithMood(const std::string& query, const audio_agent::AffectiveState& affect) const;

    /**
     * @brief 获取用于 Stable Prefix 注入的极简技能目录索引 (<100 Tokens)
     */
    std::string GetCompactCatalogPrompt() const;

    /**
     * @brief 对已存在的技能应用增量补丁 (Patch) 并自动备份快照 (.bak)
     */
    bool ApplySkillPatch(
        const std::string& skill_id,
        const std::string& find_block,
        const std::string& replace_block,
        const std::string& distilled_edge_prompt = ""
    );

    /**
     * @brief 创建全新的自主进化技能并落盘
     */
    bool CreateEvolvedSkill(const SkillManifest& manifest, const std::string& skill_md_content);

    /**
     * @brief 将技能回滚到上一版本快照 (.bak) 或归档废弃
     */
    bool RollbackSkill(const std::string& skill_id);

    /**
     * @brief 记录技能单次交互结果，驱动三振出局自动回滚
     * @return 若触发了自动回滚返回 true
     */
    bool RecordSkillOutcome(const std::string& skill_id, float valence_delta, bool was_interrupted);

    /**
     * @brief 运行防劣化策展器 (14天降级 Stale，30天冷置归档 Archived)
     */
    size_t RunCuratorMaintenance(int64_t current_time_ms);

    /**
     * @brief 为当前技能和用户提问动态组装包含相关知识切片的 System Prompt
     * @param skill_id 技能 ID
     * @param query 当前用户问题 (用于知识库相关度初筛)
     * @param max_knowledge_chars 知识切片最大字符预算 (防爆上下文)
     * @param is_edge_slm 是否面向端侧 3B 极速小模型运行 (为 true 时激活极致蒸馏模式与微规则)
     */
    std::string AssembleSkillPrompt(
        const std::string& skill_id,
        const std::string& query = "",
        size_t max_knowledge_chars = 1500,
        bool is_edge_slm = false
    ) const;

    /**
     * @brief 提取纯技能领域知识或微规则切片 (不含技能自身角色设定，专供宿主 Soul 外挂插件叠加)
     */
    std::string ExtractSkillAdvice(
        const std::string& skill_id,
        const std::string& query = "",
        size_t max_knowledge_chars = 1500,
        bool is_edge_slm = false
    ) const;

    /**
     * @brief 将已加载的技能批量同步注册到伴侣人格中枢
     */
    void SyncToPersonaManager(audio_agent::CompanionPersonaManager& persona_mgr);

    /**
     * @brief 重新扫描并热重载技能
     */
    size_t Reload();

    /**
     * @brief 卸载指定技能
     */
    bool UnloadSkill(const std::string& skill_id);

    /**
     * @brief 检查技能是否存在
     */
    bool HasSkill(const std::string& skill_id) const;

private:
    bool ParseSkillJson(const std::string& json_content, const std::string& dir_path, SkillManifest& out_manifest);
    bool ParseSkillMarkdown(const std::string& md_content, const std::string& dir_path, SkillManifest& out_manifest);

    std::shared_ptr<IFileSystem> fs_;
    std::string last_scanned_dir_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, SkillManifest> skills_;
};

} // namespace avatar_harness
