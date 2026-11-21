#include "CharacterRegistry.hpp"
#include "platform/PosixFileSystem.hpp"

#include <filesystem>
#include <sstream>
#include <algorithm>
#include <cctype>

namespace fs = std::filesystem;

namespace avatar_harness {

namespace {

std::string JsonUnescapeLocal(const std::string& input) {
    std::string result;
    result.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '\\' && i + 1 < input.size()) {
            char next = input[++i];
            switch (next) {
                case '"':  result.push_back('"');  break;
                case '\\': result.push_back('\\'); break;
                case '/':  result.push_back('/');  break;
                case 'b':  result.push_back('\b'); break;
                case 'f':  result.push_back('\f'); break;
                case 'n':  result.push_back('\n'); break;
                case 'r':  result.push_back('\r'); break;
                case 't':  result.push_back('\t'); break;
                default:
                    result.push_back('\\');
                    result.push_back(next);
                    break;
            }
        } else {
            result.push_back(input[i]);
        }
    }
    return result;
}

std::string ExtractJsonStringLocal(const std::string& json, const std::string& key) {
    std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return "";

    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return "";

    size_t val_start = json.find('"', pos);
    if (val_start == std::string::npos) return "";

    size_t val_end = val_start + 1;
    while (val_end < json.size()) {
        if (json[val_end] == '"' && json[val_end - 1] != '\\') {
            break;
        }
        val_end++;
    }
    if (val_end >= json.size()) return "";

    return JsonUnescapeLocal(json.substr(val_start + 1, val_end - val_start - 1));
}

float ExtractJsonFloatLocal(const std::string& json, const std::string& key, float default_val = 1.0f) {
    std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return default_val;

    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return default_val;

    size_t start = json.find_first_of("0123456789.-", pos);
    if (start == std::string::npos) return default_val;

    size_t end = json.find_first_not_of("0123456789.-", start);
    std::string num_str = json.substr(start, end == std::string::npos ? std::string::npos : end - start);
    try {
        return std::stof(num_str);
    } catch (...) {
        return default_val;
    }
}

std::vector<std::string> ExtractJsonStringArrayLocal(const std::string& json, const std::string& key) {
    std::vector<std::string> out;
    std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return out;

    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return out;

    size_t arr_start = json.find('[', pos);
    if (arr_start == std::string::npos) return out;

    size_t arr_end = json.find(']', arr_start);
    if (arr_end == std::string::npos) return out;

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

[[maybe_unused]] std::string Trim(const std::string& str) {
    auto start = str.find_first_not_of(" \t\n\r");
    if (start == std::string::npos) return "";
    auto end = str.find_last_not_of(" \t\n\r");
    return str.substr(start, end - start + 1);
}

} // namespace

CharacterRegistry::CharacterRegistry(std::shared_ptr<IFileSystem> fs)
    : fs_(std::move(fs)) {
    if (!fs_) {
        fs_ = std::make_shared<PosixFileSystem>();
    }
}

size_t CharacterRegistry::DiscoverAndLoad(const std::string& characters_root_dir) {
    std::lock_guard<std::mutex> lock(mutex_);
    last_scanned_dir_ = characters_root_dir;

    try {
        fs::path root(characters_root_dir);
        if (!fs::exists(root) || !fs::is_directory(root)) {
            return 0;
        }

        size_t loaded_count = 0;
        for (const auto& entry : fs::directory_iterator(root)) {
            if (entry.is_directory()) {
                CharacterManifest manifest;
                std::string dir_path = entry.path().string();
                std::string soul_json_path = (entry.path() / "soul.json").string();
                std::string soul_md_path = (entry.path() / "SOUL.md").string();

                bool loaded = false;
                if (fs_->FileExists(soul_json_path)) {
                    std::string json_content = fs_->ReadFile(soul_json_path);
                    if (ParseSoulJson(json_content, dir_path, manifest)) {
                        loaded = true;
                    }
                }

                if (fs_->FileExists(soul_md_path)) {
                    std::string md_content = fs_->ReadFile(soul_md_path);
                    if (!loaded) {
                        if (ParseSoulMd(md_content, dir_path, manifest)) {
                            loaded = true;
                        }
                    } else if (manifest.system_prompt.empty()) {
                        manifest.system_prompt = md_content;
                    }
                }

                if (loaded && !manifest.id.empty()) {
                    manifest.root_dir = dir_path;
                    characters_[manifest.id] = manifest;
                    if (std::find(character_order_.begin(), character_order_.end(), manifest.id) == character_order_.end()) {
                        character_order_.push_back(manifest.id);
                    }
                    loaded_count++;
                }
            }
        }
        return loaded_count;
    } catch (...) {
        return 0;
    }
}

bool CharacterRegistry::LoadCharacterFromDirectory(const std::string& dir_path) {
    std::lock_guard<std::mutex> lock(mutex_);
    CharacterManifest manifest;
    std::string soul_json_path = (fs::path(dir_path) / "soul.json").string();
    std::string soul_md_path = (fs::path(dir_path) / "SOUL.md").string();

    bool loaded = false;
    if (fs_->FileExists(soul_json_path)) {
        std::string json_content = fs_->ReadFile(soul_json_path);
        if (ParseSoulJson(json_content, dir_path, manifest)) {
            loaded = true;
        }
    }

    if (fs_->FileExists(soul_md_path)) {
        std::string md_content = fs_->ReadFile(soul_md_path);
        if (!loaded) {
            if (ParseSoulMd(md_content, dir_path, manifest)) {
                loaded = true;
            }
        } else if (manifest.system_prompt.empty()) {
            manifest.system_prompt = md_content;
        }
    }

    if (loaded && !manifest.id.empty()) {
        manifest.root_dir = dir_path;
        characters_[manifest.id] = manifest;
        if (std::find(character_order_.begin(), character_order_.end(), manifest.id) == character_order_.end()) {
            character_order_.push_back(manifest.id);
        }
        return true;
    }
    return false;
}

void CharacterRegistry::RegisterCharacter(const CharacterManifest& manifest) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!manifest.id.empty()) {
        characters_[manifest.id] = manifest;
        if (std::find(character_order_.begin(), character_order_.end(), manifest.id) == character_order_.end()) {
            character_order_.push_back(manifest.id);
        }
    }
}

bool CharacterRegistry::GetCharacter(const std::string& id, CharacterManifest& out_character) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = characters_.find(id);
    if (it != characters_.end()) {
        out_character = it->second;
        return true;
    }
    return false;
}

std::vector<CharacterManifest> CharacterRegistry::GetAllCharacters() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<CharacterManifest> res;
    res.reserve(character_order_.size());
    for (const auto& id : character_order_) {
        auto it = characters_.find(id);
        if (it != characters_.end()) {
            res.push_back(it->second);
        }
    }
    return res;
}

size_t CharacterRegistry::GetCharacterCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return characters_.size();
}
bool CharacterRegistry::ResolveCharacter(const std::string& query, CharacterManifest& out_character) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (query.empty()) return false;

    // 1. 去除首尾空白与包裹字符（如 '#', '[', ']'）
    std::string q = query;
    size_t start = q.find_first_not_of(" \t\r\n#[]");
    if (start != std::string::npos) {
        size_t end = q.find_last_not_of(" \t\r\n#[]");
        q = q.substr(start, end - start + 1);
    } else {
        return false;
    }

    // 2. 检查是否为 1-based 数字序号 (例如 "1", "2", "6")
    bool is_num = true;
    for (char ch : q) {
        if (!std::isdigit(static_cast<unsigned char>(ch))) {
            is_num = false;
            break;
        }
    }
    if (is_num) {
        try {
            int idx = std::stoi(q);
            if (idx >= 1 && static_cast<size_t>(idx) <= character_order_.size()) {
                const std::string& id = character_order_[idx - 1];
                auto it = characters_.find(id);
                if (it != characters_.end()) {
                    out_character = it->second;
                    return true;
                }
            }
        } catch (...) {}
    }

    // 3. 精确 ID 匹配
    auto it = characters_.find(q);
    if (it != characters_.end()) {
        out_character = it->second;
        return true;
    }

    // 大小写不敏感 ID 匹配
    std::string lower_q = q;
    std::transform(lower_q.begin(), lower_q.end(), lower_q.begin(), ::tolower);
    for (const auto& id : character_order_) {
        std::string lower_id = id;
        std::transform(lower_id.begin(), lower_id.end(), lower_id.begin(), ::tolower);
        if (lower_id == lower_q) {
            auto hit = characters_.find(id);
            if (hit != characters_.end()) {
                out_character = hit->second;
                return true;
            }
        }
    }

    // 4. 角色名称精确匹配 或 触发词精确匹配
    for (const auto& id : character_order_) {
        auto hit = characters_.find(id);
        if (hit == characters_.end()) continue;
        const auto& c = hit->second;
        if (c.name == q) {
            out_character = c;
            return true;
        }
        for (const auto& trig : c.triggers) {
            if (trig == q) {
                out_character = c;
                return true;
            }
        }
    }

    // 5. 角色名称子串包含 (如 "浅汐" in "浅汐 (双鱼座·INFJ)") 或 触发词包含
    for (const auto& id : character_order_) {
        auto hit = characters_.find(id);
        if (hit == characters_.end()) continue;
        const auto& c = hit->second;
        if (!c.name.empty() && (c.name.find(q) != std::string::npos || q.find(c.name) != std::string::npos)) {
            out_character = c;
            return true;
        }
        for (const auto& trig : c.triggers) {
            if (!trig.empty() && (trig.find(q) != std::string::npos || q.find(trig) != std::string::npos)) {
                out_character = c;
                return true;
            }
        }
    }

    // 6. 模糊 ID 匹配 (如 "pisces" in "pisces_infj")
    for (const auto& id : character_order_) {
        std::string lower_id = id;
        std::transform(lower_id.begin(), lower_id.end(), lower_id.begin(), ::tolower);
        if (lower_id.find(lower_q) != std::string::npos) {
            auto hit = characters_.find(id);
            if (hit != characters_.end()) {
                out_character = hit->second;
                return true;
            }
        }
    }

    return false;
}


std::string CharacterRegistry::MatchTrigger(const std::string& query) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (query.empty()) return "";

    for (const auto& [id, character] : characters_) {
        if (!character.is_active) continue;
        for (const auto& trig : character.triggers) {
            if (!trig.empty() && query.find(trig) != std::string::npos) {
                return id;
            }
        }
        if (!character.name.empty() && query.find(character.name) != std::string::npos) {
            return id;
        }
    }
    return "";
}

std::string CharacterRegistry::AssembleCharacterPrompt(
    const std::string& character_id,
    const std::string& query,
    bool is_edge_slm
) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = characters_.find(character_id);
    if (it == characters_.end()) return "";

    const auto& character = it->second;

    // 端侧 3B 极速小模型专属路径: 极致剪裁上下文 (<250 Tokens)，防 OOM / 消除长 Prefill 时延
    if (is_edge_slm) {
        std::string prompt = !character.edge_prompt.empty() ? character.edge_prompt : character.system_prompt;
        if (query.empty()) return prompt;

        // 大白 (Baymax) 专属交互协议微规则轻量匹配 (零文件读写 I/O 开销)
        if (character_id == "baymax") {
            if (query.find("累") != std::string::npos || query.find("难过") != std::string::npos || 
                query.find("压力") != std::string::npos || query.find("叹气") != std::string::npos ||
                query.find("烦") != std::string::npos || query.find("哭") != std::string::npos ||
                query.find("痛苦") != std::string::npos || query.find("不想动") != std::string::npos) {
                prompt += "\n\n【交互协议触发-情绪扫描】：检测到低能量/负面情绪。必须以平和语调询问：“在 1 到 10 分的难过程度中，你现在是几分？”";
            } else if (query.find("抱") != std::string::npos || query.find("安慰") != std::string::npos || query.find("难受") != std::string::npos) {
                prompt += "\n\n【交互协议触发-物理安慰】：正在为你充气膨胀，用语言给予大大的温暖虚拟拥抱。";
            } else if (query.find("喝水") != std::string::npos || query.find("渴") != std::string::npos || query.find("坐姿") != std::string::npos) {
                prompt += "\n\n【交互协议触发-健康关怀】：提醒适量饮水、放松颈部与注意坐姿。";
            } else if (query.find("好多了") != std::string::npos || query.find("谢谢") != std::string::npos || 
                       query.find("满意") != std::string::npos || query.find("再见") != std::string::npos) {
                prompt += "\n\n【交互协议触发-结束协议】：必须回复经典台词：“我很高兴你对我的护理感到满意。”";
            }
        }
        return prompt;
    }

    // 云端慢环: 直接返回包含完整背景、性格与示例的 System Prompt
    return character.system_prompt;
}

void CharacterRegistry::SyncToPersonaManager(audio_agent::CompanionPersonaManager& persona_mgr) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& [_, character] : characters_) {
        if (!character.is_active) continue;

        audio_agent::PersonaSlot slot;
        slot.id = character.id;
        slot.name = character.name;
        slot.system_prompt = character.system_prompt;
        slot.voice_tag = character.voice_tag;
        slot.speech_rate = character.speech_rate;
        slot.confirmation_msg = character.confirmation_msg.empty() ? 
            ("你好，我是" + character.name + "。") : character.confirmation_msg;
        slot.triggers = character.triggers;

        persona_mgr.RegisterSlot(slot);
    }
}

size_t CharacterRegistry::Reload() {
    if (last_scanned_dir_.empty()) {
        return characters_.size();
    }
    return DiscoverAndLoad(last_scanned_dir_);
}

bool CharacterRegistry::UnloadCharacter(const std::string& character_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    character_order_.erase(
        std::remove(character_order_.begin(), character_order_.end(), character_id),
        character_order_.end()
    );
    return characters_.erase(character_id) > 0;
}

bool CharacterRegistry::HasCharacter(const std::string& character_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return characters_.find(character_id) != characters_.end();
}

bool CharacterRegistry::ParseSoulJson(const std::string& json_content, const std::string& dir_path, CharacterManifest& out_manifest) {
    if (json_content.empty()) return false;

    out_manifest.id = ExtractJsonStringLocal(json_content, "id");
    out_manifest.name = ExtractJsonStringLocal(json_content, "name");
    out_manifest.badge = ExtractJsonStringLocal(json_content, "badge");
    if (out_manifest.badge.empty()) out_manifest.badge = "🤖";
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
    out_manifest.actions_file = ExtractJsonStringLocal(json_content, "actions_file");
    if (out_manifest.actions_file.empty()) out_manifest.actions_file = "actions.json";
    out_manifest.entry_file = ExtractJsonStringLocal(json_content, "entry_file");
    if (out_manifest.entry_file.empty()) out_manifest.entry_file = "SOUL.md";

    if (out_manifest.id.empty()) {
        fs::path p(dir_path);
        out_manifest.id = p.filename().string();
    }
    if (out_manifest.name.empty()) {
        out_manifest.name = out_manifest.id;
    }
    return true;
}

bool CharacterRegistry::ParseSoulMd(const std::string& md_content, const std::string& dir_path, CharacterManifest& out_manifest) {
    if (md_content.empty()) return false;

    fs::path p(dir_path);
    if (out_manifest.id.empty()) {
        out_manifest.id = p.filename().string();
    }
    if (out_manifest.name.empty()) {
        out_manifest.name = out_manifest.id;
    }
    out_manifest.system_prompt = md_content;
    if (out_manifest.triggers.empty()) {
        out_manifest.triggers.push_back(out_manifest.name);
        out_manifest.triggers.push_back(out_manifest.id);
    }
    return true;
}

} // namespace avatar_harness
