#include "SkillRegistry.hpp"
#include "platform/PosixFileSystem.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <iostream>

namespace fs = std::filesystem;

namespace avatar_harness {

namespace {

std::string JsonUnescapeLocal(const std::string& str) {
    std::string out;
    out.reserve(str.size());
    for (size_t i = 0; i < str.size(); ++i) {
        if (str[i] == '\\' && i + 1 < str.size()) {
            char next = str[i + 1];
            if (next == '"') { out.push_back('"'); i++; }
            else if (next == '\\') { out.push_back('\\'); i++; }
            else if (next == 'n') { out.push_back('\n'); i++; }
            else if (next == 'r') { out.push_back('\r'); i++; }
            else if (next == 't') { out.push_back('\t'); i++; }
            else { out.push_back(next); i++; }
        } else {
            out.push_back(str[i]);
        }
    }
    return out;
}

std::string ExtractJsonStringLocal(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return "";

    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return "";

    pos = json.find('"', pos);
    if (pos == std::string::npos) return "";

    size_t start = pos + 1;
    size_t end = start;
    while (end < json.size()) {
        if (json[end] == '"' && json[end - 1] != '\\') {
            break;
        }
        end++;
    }
    if (end > json.size()) return "";
    return JsonUnescapeLocal(json.substr(start, end - start));
}

float ExtractJsonFloatLocal(const std::string& json, const std::string& key, float default_val) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return default_val;

    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return default_val;

    size_t start = json.find_first_of("0123456789.-", pos);
    if (start == std::string::npos) return default_val;

    size_t end = json.find_first_not_of("0123456789.-", start);
    std::string num_str = json.substr(start, (end == std::string::npos) ? std::string::npos : (end - start));
    try {
        return std::stof(num_str);
    } catch (...) {
        return default_val;
    }
}

size_t FindMatchingBracketLocal(const std::string& str, size_t start_bracket, char open_char, char close_char) {
    int depth = 0;
    bool in_str = false;
    for (size_t i = start_bracket; i < str.size(); ++i) {
        if (str[i] == '"' && (i == 0 || str[i - 1] != '\\')) {
            in_str = !in_str;
        } else if (!in_str) {
            if (str[i] == open_char) {
                depth++;
            } else if (str[i] == close_char) {
                depth--;
                if (depth == 0) return i;
            }
        }
    }
    return std::string::npos;
}

std::vector<std::string> ExtractJsonStringArrayLocal(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return {};

    size_t arr_start = json.find('[', pos + needle.size());
    if (arr_start == std::string::npos) return {};
    size_t arr_end = FindMatchingBracketLocal(json, arr_start, '[', ']');
    if (arr_end == std::string::npos) return {};

    std::vector<std::string> out;
    size_t cursor = arr_start + 1;
    while (cursor < arr_end) {
        size_t str_start = json.find('"', cursor);
        if (str_start == std::string::npos || str_start >= arr_end) break;
        size_t str_end = str_start + 1;
        while (str_end < arr_end) {
            if (json[str_end] == '"' && json[str_end - 1] != '\\') break;
            str_end++;
        }
        if (str_end >= arr_end) break;
        out.push_back(JsonUnescapeLocal(json.substr(str_start + 1, str_end - str_start - 1)));
        cursor = str_end + 1;
    }
    return out;
}

std::string Trim(const std::string& str) {
    auto start = str.find_first_not_of(" \t\n\r");
    if (start == std::string::npos) return "";
    auto end = str.find_last_not_of(" \t\n\r");
    return str.substr(start, end - start + 1);
}

} // namespace

SkillRegistry::SkillRegistry(std::shared_ptr<IFileSystem> fs)
    : fs_(std::move(fs)) {
    if (!fs_) {
        fs_ = std::make_shared<PosixFileSystem>();
    }
}

size_t SkillRegistry::DiscoverAndLoad(const std::string& skills_root_dir) {
    std::lock_guard<std::mutex> lock(mutex_);
    last_scanned_dir_ = skills_root_dir;

    try {
        fs::path root(skills_root_dir);
        if (!fs::exists(root) || !fs::is_directory(root)) {
            return 0;
        }

        size_t loaded_count = 0;
        for (const auto& entry : fs::directory_iterator(root)) {
            if (entry.is_directory()) {
                SkillManifest manifest;
                std::string dir_path = entry.path().string();
                std::string skill_json_path = (entry.path() / "skill.json").string();
                std::string skill_md_path = (entry.path() / "SKILL.md").string();

                bool loaded = false;
                if (fs_->FileExists(skill_json_path)) {
                    std::string json_content = fs_->ReadFile(skill_json_path);
                    if (ParseSkillJson(json_content, dir_path, manifest)) {
                        loaded = true;
                    }
                } else if (fs_->FileExists(skill_md_path)) {
                    std::string md_content = fs_->ReadFile(skill_md_path);
                    if (ParseSkillMarkdown(md_content, dir_path, manifest)) {
                        loaded = true;
                    }
                }

                if (loaded && !manifest.id.empty()) {
                    manifest.root_dir = dir_path;
                    skills_[manifest.id] = manifest;
                    loaded_count++;
                }
            }
        }
        return loaded_count;
    } catch (...) {
        return 0;
    }
}

bool SkillRegistry::LoadSkillFromDirectory(const std::string& dir_path) {
    std::lock_guard<std::mutex> lock(mutex_);
    try {
        fs::path p(dir_path);
        if (!fs::exists(p) || !fs::is_directory(p)) {
            return false;
        }

        SkillManifest manifest;
        std::string skill_json_path = (p / "skill.json").string();
        std::string skill_md_path = (p / "SKILL.md").string();

        bool loaded = false;
        if (fs_->FileExists(skill_json_path)) {
            std::string json_content = fs_->ReadFile(skill_json_path);
            loaded = ParseSkillJson(json_content, dir_path, manifest);
        } else if (fs_->FileExists(skill_md_path)) {
            std::string md_content = fs_->ReadFile(skill_md_path);
            loaded = ParseSkillMarkdown(md_content, dir_path, manifest);
        }

        if (loaded && !manifest.id.empty()) {
            manifest.root_dir = dir_path;
            skills_[manifest.id] = manifest;
            return true;
        }
        return false;
    } catch (...) {
        return false;
    }
}

void SkillRegistry::RegisterSkill(const SkillManifest& manifest) {
    if (manifest.id.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    skills_[manifest.id] = manifest;
}

bool SkillRegistry::GetSkill(const std::string& id, SkillManifest& out_skill) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = skills_.find(id);
    if (it != skills_.end()) {
        out_skill = it->second;
        return true;
    }
    return false;
}

std::vector<SkillManifest> SkillRegistry::GetAllSkills() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<SkillManifest> res;
    res.reserve(skills_.size());
    for (const auto& [_, s] : skills_) {
        res.push_back(s);
    }
    return res;
}

size_t SkillRegistry::GetSkillCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return skills_.size();
}

std::string SkillRegistry::MatchTrigger(const std::string& query) const {
    if (query.empty()) return "";
    std::lock_guard<std::mutex> lock(mutex_);

    for (const auto& [id, skill] : skills_) {
        if (!skill.is_active) continue;
        for (const auto& trig : skill.triggers) {
            if (!trig.empty() && query.find(trig) != std::string::npos) {
                return id;
            }
        }
        if (!skill.name.empty() && query.find(skill.name) != std::string::npos) {
            return id;
        }
    }
    return "";
}

std::string SkillRegistry::MatchTriggerWithMood(const std::string& query, const audio_agent::AffectiveState& affect) const {
    std::string direct_match = MatchTrigger(query);
    if (!direct_match.empty()) {
        return direct_match;
    }

    if (affect.mood != audio_agent::MoodTag::NEUTRAL && affect.mood != audio_agent::MoodTag::HAPPY) {
        std::string mood_str = audio_agent::MoodTagToString(affect.mood);
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& [id, skill] : skills_) {
            if (!skill.is_active || skill.status == "archived") continue;
            for (const auto& mt : skill.mood_triggers) {
                if (mt == mood_str) {
                    return id;
                }
            }
        }
    }
    return "";
}

std::string SkillRegistry::GetCompactCatalogPrompt() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (skills_.empty()) return "";

    std::string out = "[Available Skills]\n";
    for (const auto& [id, skill] : skills_) {
        if (!skill.is_active || skill.status == "archived" || skill.status == "stale") continue;
        out += "- " + skill.id + ": " + (skill.description.empty() ? skill.name : skill.description) + "\n";
    }
    return out;
}

bool SkillRegistry::ApplySkillPatch(
    const std::string& skill_id,
    const std::string& find_block,
    const std::string& replace_block,
    const std::string& distilled_edge_prompt
) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = skills_.find(skill_id);
    if (it == skills_.end()) return false;

    SkillManifest& manifest = it->second;
    std::string skill_md_path = manifest.root_dir + "/SKILL.md";
    if (!fs_->FileExists(skill_md_path) && !manifest.entry_file.empty()) {
        skill_md_path = manifest.root_dir + "/" + manifest.entry_file;
    }
    if (!fs_->FileExists(skill_md_path)) {
        return false;
    }

    std::string content = fs_->ReadFile(skill_md_path);

    // 1. 备份原文件 (SKILL.md.bak)
    std::string bak_path = skill_md_path + ".bak";
    fs_->WriteFile(bak_path, content);

    // 2. 替换或追加
    if (!find_block.empty() && content.find(find_block) != std::string::npos) {
        size_t pos = content.find(find_block);
        content.replace(pos, find_block.length(), replace_block);
    } else if (find_block.empty() && !replace_block.empty()) {
        content += "\n\n" + replace_block;
    } else {
        return false;
    }

    // 3. 落盘
    if (!fs_->WriteFile(skill_md_path, content)) {
        return false;
    }

    // 4. 更新内存
    manifest.version_num++;
    manifest.version = std::to_string(manifest.version_num) + ".0.0";
    if (!distilled_edge_prompt.empty()) {
        manifest.edge_prompt = distilled_edge_prompt;
    }
    manifest.is_evolved = true;
    manifest.consecutive_negative_count = 0;

    return true;
}

bool SkillRegistry::CreateEvolvedSkill(const SkillManifest& manifest, const std::string& skill_md_content) {
    if (manifest.id.empty()) return false;

    std::string base_dir = last_scanned_dir_.empty() ? "assets/skills" : last_scanned_dir_;
    std::string evolved_root = base_dir + "/evolved/" + manifest.id;
    fs_->CreateDirectories(evolved_root);

    std::string skill_md_path = evolved_root + "/SKILL.md";
    if (!fs_->WriteFile(skill_md_path, skill_md_content)) {
        return false;
    }

    SkillManifest m = manifest;
    m.root_dir = evolved_root;
    m.entry_file = "SKILL.md";
    m.is_evolved = true;
    m.is_active = true;
    m.status = "active";
    m.version_num = 1;
    m.version = "1.0.0";
    m.consecutive_negative_count = 0;

    std::lock_guard<std::mutex> lock(mutex_);
    skills_[m.id] = m;
    return true;
}

bool SkillRegistry::RollbackSkill(const std::string& skill_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = skills_.find(skill_id);
    if (it == skills_.end()) return false;

    SkillManifest& manifest = it->second;
    std::string skill_md_path = manifest.root_dir + "/SKILL.md";
    std::string bak_path = skill_md_path + ".bak";

    if (fs_->FileExists(bak_path)) {
        std::string bak_content = fs_->ReadFile(bak_path);
        fs_->WriteFile(skill_md_path, bak_content);
        ParseSkillMarkdown(bak_content, manifest.root_dir, manifest);
        manifest.consecutive_negative_count = 0;
        return true;
    } else {
        if (manifest.is_evolved) {
            manifest.status = "archived";
            manifest.is_active = false;
            return true;
        }
    }
    return false;
}

bool SkillRegistry::RecordSkillOutcome(const std::string& skill_id, float valence_delta, bool was_interrupted) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = skills_.find(skill_id);
    if (it == skills_.end()) return false;

    SkillManifest& manifest = it->second;
    manifest.use_count++;
    manifest.avg_valence_delta = 0.7f * manifest.avg_valence_delta + 0.3f * valence_delta;

    if (was_interrupted || valence_delta < -0.30f) {
        manifest.consecutive_negative_count++;
        if (manifest.consecutive_negative_count >= 3) {
            std::string skill_md_path = manifest.root_dir + "/SKILL.md";
            std::string bak_path = skill_md_path + ".bak";
            if (fs_->FileExists(bak_path)) {
                std::string bak_content = fs_->ReadFile(bak_path);
                fs_->WriteFile(skill_md_path, bak_content);
                ParseSkillMarkdown(bak_content, manifest.root_dir, manifest);
            } else if (manifest.is_evolved) {
                manifest.status = "archived";
                manifest.is_active = false;
            }
            manifest.consecutive_negative_count = 0;
            return true;
        }
    } else {
        manifest.consecutive_negative_count = 0;
    }
    return false;
}

size_t SkillRegistry::RunCuratorMaintenance(int64_t current_time_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t changes = 0;
    constexpr int64_t k14DaysMs = 14LL * 24 * 3600 * 1000;
    constexpr int64_t k30DaysMs = 30LL * 24 * 3600 * 1000;

    for (auto& [id, skill] : skills_) {
        if (!skill.is_evolved) continue;
        if (skill.last_used_timestamp_ms == 0) continue;

        int64_t idle_ms = current_time_ms - skill.last_used_timestamp_ms;
        if (idle_ms > k30DaysMs && skill.status != "archived") {
            skill.status = "archived";
            skill.is_active = false;
            changes++;
        } else if (idle_ms > k14DaysMs && skill.status == "active") {
            skill.status = "stale";
            changes++;
        }
    }
    return changes;
}

std::string SkillRegistry::ExtractSkillAdvice(
    const std::string& skill_id,
    const std::string& query,
    size_t max_knowledge_chars,
    bool is_edge_slm
) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = skills_.find(skill_id);
    if (it == skills_.end() || query.empty()) return "";

    const auto& skill = it->second;

    if (is_edge_slm) {
        if (skill_id == "serenechat") {
            if (query.find("累") != std::string::npos || query.find("加班") != std::string::npos || query.find("困") != std::string::npos) {
                return "【女友贴心】：给温柔安慰，提醒对方歇会儿，主动递关怀。";
            } else if (query.find("开心") != std::string::npos || query.find("棒") != std::string::npos || query.find("好消息") != std::string::npos) {
                return "【女友贴心】：真诚替对方开心鼓劲，约定吃好吃的犒劳。";
            } else if (query.find("难受") != std::string::npos || query.find("委屈") != std::string::npos || query.find("伤心") != std::string::npos) {
                return "【女友贴心】：耐心陪伴倾听，温柔安抚，表达一直在身边。";
            } else if (query.find("晚安") != std::string::npos || query.find("睡") != std::string::npos) {
                return "【女友贴心】：轻声说晚安，提醒放下手机，温馨哄睡。";
            } else if (query.find("早") != std::string::npos) {
                return "【女友贴心】：元气问早，提醒吃早餐，开启美好一天。";
            }
        } else {
            if (query.find("吵架") != std::string::npos || query.find("矛盾") != std::string::npos || query.find("生气") != std::string::npos) {
                return "【微锦囊】：先认对方情绪，不反驳细节，给出一句台阶让气氛降温。";
            } else if (query.find("冷淡") != std::string::npos || query.find("敷衍") != std::string::npos || query.find("不理") != std::string::npos || query.find("哦") != std::string::npos) {
                return "【微锦囊】：降低回复频率，不发连珠炮追问，以轻松开放句收尾。";
            } else if (query.find("约会") != std::string::npos || query.find("见面") != std::string::npos || query.find("吃饭") != std::string::npos || query.find("看电影") != std::string::npos) {
                return "【微锦囊】：由模糊试探转为具体时间地点，理由日常化，留出退路。";
            } else if (query.find("夸") != std::string::npos || query.find("好感") != std::string::npos || query.find("破冰") != std::string::npos) {
                return "【微锦囊】：夸具体审美或细节，不夸泛泛长相，带幽默互动。";
            } else if (query.find("分手") != std::string::npos || query.find("内耗") != std::string::npos || query.find("纠结") != std::string::npos || query.find("情感问题") != std::string::npos || query.find("感情问题") != std::string::npos) {
                return "【微锦囊】：先接纳情绪，梳理真实诉求与边界，不把得到某人当唯一胜利。";
            }
        }
        return "";
    }

    if (skill.knowledge_dir.empty() || skill.root_dir.empty()) {
        return "";
    }

    try {
        fs::path knowledge_path = fs::path(skill.root_dir) / skill.knowledge_dir;
        if (!fs::exists(knowledge_path) || !fs::is_directory(knowledge_path)) {
            return "";
        }

        std::vector<std::pair<std::string, std::string>> matched_docs;
        size_t accumulated_chars = 0;

        for (const auto& entry : fs::recursive_directory_iterator(knowledge_path)) {
            if (entry.is_regular_file() && entry.path().extension() == ".md") {
                std::string filename = entry.path().stem().string();

                static const std::vector<std::string> kDomainKeywords = {
                    "聊天", "吵架", "夸人", "接话", "冲突", "分手", "冷淡", "约会", "礼物", "追求", "MBTI", "依恋", "拒绝", "气场", "办事", "逻辑"
                };

                bool match = false;
                for (const auto& kw : kDomainKeywords) {
                    if (query.find(kw) != std::string::npos && filename.find(kw) != std::string::npos) {
                        match = true;
                        break;
                    }
                }

                if (match) {
                    std::string content = fs_->ReadFile(entry.path().string());
                    if (!content.empty()) {
                        if (content.size() > 800) {
                            content = content.substr(0, 800) + "\n...[已截断]...";
                        }
                        matched_docs.push_back({filename, content});
                        accumulated_chars += content.size();
                        if (accumulated_chars >= max_knowledge_chars || matched_docs.size() >= 2) {
                            break;
                        }
                    }
                }
            }
        }

        if (!matched_docs.empty()) {
            std::string advice = "【领域参考知识与应对原则 (按需检索)】:";
            for (const auto& [fname, doc] : matched_docs) {
                advice += "\n\n--- 策略依据: " + fname + " ---\n" + doc;
            }
            return advice;
        }
    } catch (...) {
        // 容错降级
    }

    return "";
}

std::string SkillRegistry::AssembleSkillPrompt(
    const std::string& skill_id,
    const std::string& query,
    size_t max_knowledge_chars,
    bool is_edge_slm
) const {
    std::string base_prompt;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = skills_.find(skill_id);
        if (it == skills_.end()) return "";
        base_prompt = is_edge_slm ? 
            (!it->second.edge_prompt.empty() ? it->second.edge_prompt : it->second.system_prompt) : 
            it->second.system_prompt;
    }
    std::string advice = ExtractSkillAdvice(skill_id, query, max_knowledge_chars, is_edge_slm);
    if (!advice.empty()) {
        base_prompt += "\n\n" + advice;
    }
    return base_prompt;
}

void SkillRegistry::SyncToPersonaManager(audio_agent::CompanionPersonaManager& persona_mgr) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& [_, skill] : skills_) {
        if (!skill.is_active) continue;

        audio_agent::PersonaSlot slot;
        slot.id = skill.id;
        slot.name = skill.name;
        slot.system_prompt = skill.system_prompt;
        slot.voice_tag = skill.voice_tag;
        slot.speech_rate = skill.speech_rate;
        slot.confirmation_msg = skill.confirmation_msg.empty() ? 
            ("好的，已切换至" + skill.name + "模式。") : skill.confirmation_msg;
        slot.triggers = skill.triggers;

        persona_mgr.RegisterSlot(slot);
    }
}

size_t SkillRegistry::Reload() {
    if (last_scanned_dir_.empty()) {
        return skills_.size();
    }
    return DiscoverAndLoad(last_scanned_dir_);
}

bool SkillRegistry::UnloadSkill(const std::string& skill_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return skills_.erase(skill_id) > 0;
}

bool SkillRegistry::HasSkill(const std::string& skill_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return skills_.find(skill_id) != skills_.end();
}

bool SkillRegistry::ParseSkillJson(const std::string& json_content, const std::string& dir_path, SkillManifest& out_manifest) {
    if (json_content.empty()) return false;

    out_manifest.id = ExtractJsonStringLocal(json_content, "id");
    out_manifest.name = ExtractJsonStringLocal(json_content, "name");
    out_manifest.version = ExtractJsonStringLocal(json_content, "version");
    if (out_manifest.version.empty()) out_manifest.version = "1.0.0";
    out_manifest.author = ExtractJsonStringLocal(json_content, "author");
    out_manifest.description = ExtractJsonStringLocal(json_content, "description");
    out_manifest.voice_tag = ExtractJsonStringLocal(json_content, "voice_tag");
    if (out_manifest.voice_tag.empty()) out_manifest.voice_tag = "zh-CN-YunxiNeural";
    out_manifest.speech_rate = ExtractJsonFloatLocal(json_content, "speech_rate", 1.0f);
    out_manifest.confirmation_msg = ExtractJsonStringLocal(json_content, "confirmation_msg");
    out_manifest.triggers = ExtractJsonStringArrayLocal(json_content, "triggers");
    out_manifest.system_prompt = ExtractJsonStringLocal(json_content, "system_prompt");
    out_manifest.edge_prompt = ExtractJsonStringLocal(json_content, "edge_prompt");
    out_manifest.knowledge_dir = ExtractJsonStringLocal(json_content, "knowledge_dir");
    out_manifest.entry_file = ExtractJsonStringLocal(json_content, "entry_file");
    if (out_manifest.entry_file.empty()) out_manifest.entry_file = "SKILL.md";
    out_manifest.mood_triggers = ExtractJsonStringArrayLocal(json_content, "mood_triggers");
    out_manifest.status = ExtractJsonStringLocal(json_content, "status");
    if (out_manifest.status.empty()) out_manifest.status = "active";


    if (out_manifest.id.empty()) {
        fs::path p(dir_path);
        out_manifest.id = p.filename().string();
    }
    if (out_manifest.name.empty()) {
        out_manifest.name = out_manifest.id;
    }

    return !out_manifest.id.empty();
}

bool SkillRegistry::ParseSkillMarkdown(const std::string& md_content, const std::string& dir_path, SkillManifest& out_manifest) {
    if (md_content.empty()) return false;

    // 解析 YAML frontmatter
    size_t first_delim = md_content.find("---");
    if (first_delim == std::string::npos) return false;
    size_t second_delim = md_content.find("---", first_delim + 3);
    if (second_delim == std::string::npos) return false;

    std::string frontmatter = md_content.substr(first_delim + 3, second_delim - first_delim - 3);

    // 逐行抽取 name: 与 description:
    std::istringstream iss(frontmatter);
    std::string line;
    while (std::getline(iss, line)) {
        line = Trim(line);
        if (line.rfind("name:", 0) == 0) {
            out_manifest.id = Trim(line.substr(5));
            out_manifest.name = out_manifest.id;
        } else if (line.rfind("description:", 0) == 0) {
            out_manifest.description = Trim(line.substr(12));
        } else if (line.rfind("version:", 0) == 0) {
            out_manifest.version = Trim(line.substr(8));
        } else if (line.rfind("mood_triggers:", 0) == 0) {
            std::string triggers_str = Trim(line.substr(14));
            std::stringstream ss(triggers_str);
            std::string item;
            while (std::getline(ss, item, ',')) {
                item = Trim(item);
                if (!item.empty() && item.front() == '[') item = Trim(item.substr(1));
                if (!item.empty() && item.back() == ']') item = Trim(item.substr(0, item.size() - 1));
                if (!item.empty() && item.front() == '"') item = Trim(item.substr(1));
                if (!item.empty() && item.back() == '"') item = Trim(item.substr(0, item.size() - 1));
                if (!item.empty()) out_manifest.mood_triggers.push_back(item);
            }
        }
    }
    if (out_manifest.id.empty()) {
        fs::path p(dir_path);
        out_manifest.id = p.filename().string();
        out_manifest.name = out_manifest.id;
    }

    // 默认触发词与发音约束
    out_manifest.triggers.push_back(out_manifest.name);
    out_manifest.triggers.push_back(out_manifest.id);
    out_manifest.confirmation_msg = "好的，已加载" + out_manifest.name + "技能。";
    out_manifest.system_prompt = "你是" + out_manifest.name + "。\n【核心原则】：" + out_manifest.description + 
        "\n【发音约束】：当前处于纯语音对话场景，回答必须口语化，严禁使用 Markdown 表格或代码块，精炼在3句话以内。";
    out_manifest.edge_prompt = "你是随身" + out_manifest.name + "。\n【铁律】：纯口语，禁止Markdown。每次严格回答两句：第一句建议，第二句理由。50字内。\n示范：用户说冷淡，回“别秒回，过半小时再回”，保持松弛感。";
    out_manifest.knowledge_dir = "references";
    out_manifest.entry_file = "SKILL.md";

    return true;
}

} // namespace avatar_harness
