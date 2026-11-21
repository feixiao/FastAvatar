#pragma once

#include "CompanionPersona.hpp"
#include "platform/IFileSystem.hpp"

#include <string>
#include <vector>
#include <unordered_map>
#include <memory>
#include <mutex>

namespace avatar_harness {

/**
 * @brief 角色灵魂元数据清单定义 (Character / Soul Manifest)
 */
struct CharacterManifest {
    std::string id;                 ///< 角色唯一标识符 (例如 "baymax", "whale")
    std::string name;               ///< 显示名称 (例如 "大白 (Baymax)")
    std::string badge{"🤖"};        ///< 角色徽标/Emoji
    std::string version{"1.0.0"};   ///< 版本号
    std::string author;             ///< 贡献者/作者
    std::string description;        ///< 角色概述与背景
    std::string voice_tag{"zh-CN-YunxiNeural"}; ///< 推荐发音音色
    float speech_rate{1.0f};        ///< 语速因子 (0.8 ~ 1.5)
    std::string confirmation_msg;   ///< 口语切换即时确认播报
    std::vector<std::string> triggers; ///< 口语唤醒与触发短语列表 (如 "大白", "baymax")
    std::string system_prompt;      ///< 纯口语发音约束 System Prompt (来自 SOUL.md 或 soul.json)
    std::string edge_prompt;        ///< 专为端侧 3B 小模型深度蒸馏的极简 Prompt (<250 Tokens，含 Few-shot 样本)
    std::string actions_file{"actions.json"}; ///< 桌宠骨骼动作映射文件相对路径
    std::string entry_file{"SOUL.md"};       ///< 核心灵魂描述入口文件
    std::string root_dir;           ///< 角色在宿主文件系统中的绝对根路径
    bool is_active{true};           ///< 是否激活
};

/**
 * @brief 角色灵魂注册中枢 (CharacterRegistry / SoulRegistry)
 * 
 * 职责：
 * 1. 扫描与热加载指定目录下的角色灵魂包 (soul.json / SOUL.md / actions.json)；
 * 2. 毫秒级匹配用户口语 query 中的角色唤醒与触发词；
 * 3. 动态同步到 CompanionPersonaManager，使伴侣引擎可无缝感知并切换角色；
 * 4. 为云端与端侧 3B 模型提供双模态 Prompt 动态装配（含专属交互协议微规则）；
 * 5. 支持热重载与生命周期管理，完全解耦 C++ 核心库与具体角色台词资产。
 */
class CharacterRegistry {
public:
    explicit CharacterRegistry(std::shared_ptr<IFileSystem> fs = nullptr);
    ~CharacterRegistry() = default;

    /**
     * @brief 扫描根目录下的所有子目录并批量加载角色包
     * @param characters_root_dir 包含角色子文件夹的路径 (如 "assets/characters")
     * @return 成功加载并激活的角色数量
     */
    size_t DiscoverAndLoad(const std::string& characters_root_dir);

    /**
     * @brief 加载单个角色目录
     * @param dir_path 某个具体角色的目录路径 (如 "assets/characters/baymax")
     * @return 成功加载返回 true
     */
    bool LoadCharacterFromDirectory(const std::string& dir_path);

    /**
     * @brief 手动显式注册角色对象
     */
    void RegisterCharacter(const CharacterManifest& manifest);

    /**
     * @brief 获取指定 ID 的角色清单
     */
    bool GetCharacter(const std::string& id, CharacterManifest& out_character) const;

    /**
     * @brief 获取所有已注册的角色列表
     */
    std::vector<CharacterManifest> GetAllCharacters() const;

    /**
     * @brief 获取已注册的角色总数
     */
    size_t GetCharacterCount() const;
    /**
     * @brief 智能解析用户指定的角色（支持 1-based 序号、精确 ID、全名、别名/触发词或子串模糊匹配）
     * @param query 用户输入的字符串 (如 "2", "浅汐", "双鱼", "pisces_infj")
     * @param out_character 成功匹配时输出角色元数据
     * @return 成功解析返回 true，否则返回 false
     */
    bool ResolveCharacter(const std::string& query, CharacterManifest& out_character) const;


    /**
     * @brief 匹配用户口语中是否包含某个角色的触发词
     * @param query 用户输入的口语转写文本
     * @return 匹配到的角色 ID，若无匹配返回空字符串
     */
    std::string MatchTrigger(const std::string& query) const;

    /**
     * @brief 为当前角色和用户提问动态组装 System Prompt (含 3B 专属交互协议微规则)
     * @param character_id 角色 ID
     * @param query 当前用户问题 (用于触发特定微规则，如大白情绪扫描协议)
     * @param is_edge_slm 是否面向端侧 3B 极速小模型运行
     */
    std::string AssembleCharacterPrompt(
        const std::string& character_id,
        const std::string& query = "",
        bool is_edge_slm = false
    ) const;

    /**
     * @brief 将已加载的角色批量同步注册到伴侣人格中枢
     */
    void SyncToPersonaManager(audio_agent::CompanionPersonaManager& persona_mgr);

    /**
     * @brief 热重载最近一次扫描的角色目录
     */
    size_t Reload();

    /**
     * @brief 卸载指定角色
     */
    bool UnloadCharacter(const std::string& character_id);

    /**
     * @brief 检查指定角色是否已注册
     */
    bool HasCharacter(const std::string& character_id) const;

private:
    bool ParseSoulJson(const std::string& json_content, const std::string& dir_path, CharacterManifest& out_manifest);
    bool ParseSoulMd(const std::string& md_content, const std::string& dir_path, CharacterManifest& out_manifest);

    mutable std::mutex mutex_;
    std::shared_ptr<IFileSystem> fs_;
    std::unordered_map<std::string, CharacterManifest> characters_;
    std::vector<std::string> character_order_;
    std::string last_scanned_dir_;
};

} // namespace avatar_harness
