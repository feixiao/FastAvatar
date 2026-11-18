#include "MemoryStore.hpp"

#include <chrono>
#include <sstream>
#include <algorithm>

namespace avatar_harness {

static int64_t GetCurrentTimeMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();
}

static std::string JsonEscape(const std::string& str) {
    std::ostringstream oss;
    for (char c : str) {
        switch (c) {
            case '"': oss << "\\\""; break;
            case '\\': oss << "\\\\"; break;
            case '\b': oss << "\\b"; break;
            case '\f': oss << "\\f"; break;
            case '\n': oss << "\\n"; break;
            case '\r': oss << "\\r"; break;
            case '\t': oss << "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    oss << buf;
                } else {
                    oss << c;
                }
                break;
        }
    }
    return oss.str();
}

static std::string JsonUnescape(const std::string& str) {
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

static std::string ExtractJsonString(const std::string& json, const std::string& key) {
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
    return JsonUnescape(json.substr(start, end - start));
}

static size_t FindMatchingBracket(const std::string& str, size_t start_bracket, char open_char, char close_char) {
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

static std::vector<std::string> ExtractJsonStringArray(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return {};

    size_t arr_start = json.find('[', pos + needle.size());
    if (arr_start == std::string::npos) return {};
    size_t arr_end = FindMatchingBracket(json, arr_start, '[', ']');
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
        out.push_back(JsonUnescape(json.substr(str_start + 1, str_end - str_start - 1)));
        cursor = str_end + 1;
    }
    return out;
}

static int64_t ExtractJsonInt64(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return 0;

    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return 0;

    while (pos < json.size() && (json[pos] == ' ' || json[pos] == ':')) {
        pos++;
    }
    size_t start = pos;
    while (pos < json.size() && (std::isdigit(json[pos]) || json[pos] == '-')) {
        pos++;
    }
    if (start == pos) return 0;
    try {
        return std::stoll(json.substr(start, pos - start));
    } catch (...) {
        return 0;
    }
}

MemoryStore::MemoryStore(std::shared_ptr<IFileSystem> fs, std::string filename)
    : fs_(std::move(fs)), filename_(std::move(filename)) {}

void MemoryStore::NotifyChangedLocked() {
    if (on_changed_) {
        on_changed_();
    }
}

bool MemoryStore::Load(const std::string& custom_path) {
    if (!fs_) return false;
    std::string path = custom_path.empty() ? (fs_->GetAppDataDir() + "/" + filename_) : custom_path;
    if (!fs_->FileExists(path)) {
        return false;
    }
    std::string content = fs_->ReadFile(path);
    if (content.empty()) {
        return false;
    }
    return FromJson(content);
}

bool MemoryStore::Save(const std::string& custom_path) {
    if (!fs_) return false;
    std::string path = custom_path.empty() ? (fs_->GetAppDataDir() + "/" + filename_) : custom_path;
    // 快照与写盘在同一把锁内：多个写者按序落盘，后写者的快照一定不旧于先写者
    std::lock_guard<std::mutex> save_lock(save_mtx_);
    std::string json_data = ToJson();
    return fs_->WriteFile(path, json_data);
}

void MemoryStore::AddFact(const std::string& fact_text, int64_t timestamp_ms) {
    if (fact_text.empty()) return;
    std::lock_guard<std::mutex> lock(mtx_);
    for (const auto& f : facts_) {
        if (f.fact_text == fact_text) return; // 避免重复事实
    }
    audio_agent::MemoryFact mf;
    mf.fact_text = fact_text;
    mf.created_at_ms = timestamp_ms > 0 ? timestamp_ms : GetCurrentTimeMs();
    facts_.push_back(std::move(mf));
    NotifyChangedLocked();
}

void MemoryStore::InjectFacts(const std::vector<audio_agent::MemoryFact>& facts) {
    std::lock_guard<std::mutex> lock(mtx_);
    for (const auto& incoming : facts) {
        bool exists = false;
        for (const auto& f : facts_) {
            if (f.fact_text == incoming.fact_text) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            facts_.push_back(incoming);
        }
    }
    NotifyChangedLocked();
}

bool MemoryStore::RemoveFact(const std::string& fact_text) {
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = std::remove_if(facts_.begin(), facts_.end(), [&](const audio_agent::MemoryFact& f) {
        return f.fact_text == fact_text || f.fact_text.find(fact_text) != std::string::npos;
    });
    if (it != facts_.end()) {
        facts_.erase(it, facts_.end());
        NotifyChangedLocked();
        return true;
    }
    return false;
}

void MemoryStore::ClearFacts() {
    std::lock_guard<std::mutex> lock(mtx_);
    facts_.clear();
    NotifyChangedLocked();
}

std::vector<audio_agent::MemoryFact> MemoryStore::GetAllFacts() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return facts_;
}

std::vector<std::string> MemoryStore::GetAllFactTexts() const {
    std::lock_guard<std::mutex> lock(mtx_);
    std::vector<std::string> out;
    out.reserve(facts_.size());
    for (const auto& f : facts_) {
        out.push_back(f.fact_text);
    }
    return out;
}

void MemoryStore::SetProfile(const std::string& category, const std::string& key, const std::string& value) {
    if (category.empty() || key.empty()) return;
    std::lock_guard<std::mutex> lock(mtx_);
    for (auto& p : profiles_) {
        if (p.category == category && p.key == key) {
            p.value = value;
            p.updated_at_ms = GetCurrentTimeMs();
            NotifyChangedLocked();
            return;
        }
    }
    ProfileItem pi;
    pi.category = category;
    pi.key = key;
    pi.value = value;
    pi.updated_at_ms = GetCurrentTimeMs();
    profiles_.push_back(std::move(pi));
    NotifyChangedLocked();
}

std::string MemoryStore::GetProfile(const std::string& category, const std::string& key) const {
    std::lock_guard<std::mutex> lock(mtx_);
    for (const auto& p : profiles_) {
        if (p.category == category && p.key == key) {
            return p.value;
        }
    }
    return "";
}

bool MemoryStore::DeleteProfile(const std::string& category, const std::string& key) {
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = std::remove_if(profiles_.begin(), profiles_.end(), [&](const ProfileItem& p) {
        return p.category == category && (key.empty() || p.key == key);
    });
    if (it != profiles_.end()) {
        profiles_.erase(it, profiles_.end());
        NotifyChangedLocked();
        return true;
    }
    return false;
}

std::vector<ProfileItem> MemoryStore::GetAllProfiles() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return profiles_;
}

void MemoryStore::AddEpisode(const std::string& summary, const std::vector<std::string>& tags) {
    if (summary.empty()) return;
    std::lock_guard<std::mutex> lock(mtx_);
    EpisodeItem ei;
    ei.summary = summary;
    ei.tags = tags;
    ei.created_at_ms = GetCurrentTimeMs();
    episodes_.push_back(std::move(ei));
    NotifyChangedLocked();
}

std::vector<EpisodeItem> MemoryStore::GetRecentEpisodes(size_t limit) const {
    std::lock_guard<std::mutex> lock(mtx_);
    if (episodes_.empty()) return {};
    size_t count = std::min(limit, episodes_.size());
    std::vector<EpisodeItem> out;
    out.reserve(count);
    for (size_t i = episodes_.size() - count; i < episodes_.size(); ++i) {
        out.push_back(episodes_[i]);
    }
    return out;
}
AffectiveProfile MemoryStore::GetAffectiveProfile() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return affective_profile_;
}

void MemoryStore::SetAffectiveProfile(const AffectiveProfile& profile) {
    std::lock_guard<std::mutex> lock(mtx_);
    affective_profile_ = profile;
    NotifyChangedLocked();
}

void MemoryStore::AddStressor(const std::string& stressor) {
    if (stressor.empty()) return;
    std::lock_guard<std::mutex> lock(mtx_);
    for (const auto& s : affective_profile_.stressors) {
        if (s == stressor) return;
    }
    affective_profile_.stressors.push_back(stressor);
    NotifyChangedLocked();
}

void MemoryStore::AddAntiPattern(const std::string& anti_pattern) {
    if (anti_pattern.empty()) return;
    std::lock_guard<std::mutex> lock(mtx_);
    for (const auto& a : affective_profile_.anti_patterns) {
        if (a == anti_pattern) return;
    }
    affective_profile_.anti_patterns.push_back(anti_pattern);
    NotifyChangedLocked();
}

void MemoryStore::AddSoothingAnchor(const std::string& anchor) {
    if (anchor.empty()) return;
    std::lock_guard<std::mutex> lock(mtx_);
    for (const auto& a : affective_profile_.soothing_anchors) {
        if (a == anchor) return;
    }
    affective_profile_.soothing_anchors.push_back(anchor);
    NotifyChangedLocked();
}

std::string MemoryStore::FormatAffectivePrompt() const {
    std::lock_guard<std::mutex> lock(mtx_);
    if (affective_profile_.stressors.empty() &&
        affective_profile_.anti_patterns.empty() &&
        affective_profile_.soothing_anchors.empty()) {
        return "";
    }
    std::ostringstream oss;
    oss << "\n【用户情感心智画像与沟通策略】:\n";
    if (!affective_profile_.anti_patterns.empty()) {
        oss << "- 沟通禁忌: ";
        for (size_t i = 0; i < affective_profile_.anti_patterns.size(); ++i) {
            oss << affective_profile_.anti_patterns[i];
            if (i + 1 < affective_profile_.anti_patterns.size()) oss << "；";
        }
        oss << "\n";
    }
    if (!affective_profile_.stressors.empty()) {
        oss << "- 敏感压力源: ";
        for (size_t i = 0; i < affective_profile_.stressors.size(); ++i) {
            oss << affective_profile_.stressors[i];
            if (i + 1 < affective_profile_.stressors.size()) oss << "；";
        }
        oss << "\n";
    }
    if (!affective_profile_.soothing_anchors.empty()) {
        oss << "- 有效安抚锚点: ";
        for (size_t i = 0; i < affective_profile_.soothing_anchors.size(); ++i) {
            oss << affective_profile_.soothing_anchors[i];
            if (i + 1 < affective_profile_.soothing_anchors.size()) oss << "；";
        }
        oss << "\n";
    }
    return oss.str();
}


std::string MemoryStore::FormatMemoryPrompt() const {
    std::lock_guard<std::mutex> lock(mtx_);
    std::ostringstream oss;

    if (!profiles_.empty()) {
        oss << "\n【用户核心画像】:\n";
        for (const auto& p : profiles_) {
            oss << "- " << p.category << "." << p.key << ": " << p.value << "\n";
        }
    }

    if (!facts_.empty()) {
        oss << "\n【长期记忆事实】:\n";
        for (const auto& f : facts_) {
            oss << "- " << f.fact_text << "\n";
        }
    }

    if (!episodes_.empty()) {
        oss << "\n【近期备忘事件】:\n";
        size_t start = episodes_.size() > 3 ? episodes_.size() - 3 : 0;
        for (size_t i = start; i < episodes_.size(); ++i) {
            oss << "- " << episodes_[i].summary << "\n";
        }
    }

    return oss.str();
}

std::string MemoryStore::ToJson() const {
    std::lock_guard<std::mutex> lock(mtx_);
    std::ostringstream oss;
    oss << "{\n";

    // Profiles
    oss << "  \"profiles\": [\n";
    for (size_t i = 0; i < profiles_.size(); ++i) {
        const auto& p = profiles_[i];
        oss << "    {\"category\":\"" << JsonEscape(p.category)
            << "\",\"key\":\"" << JsonEscape(p.key)
            << "\",\"value\":\"" << JsonEscape(p.value)
            << "\",\"updated_at_ms\":" << p.updated_at_ms << "}";
        if (i + 1 < profiles_.size()) oss << ",";
        oss << "\n";
    }
    oss << "  ],\n";

    // Facts
    oss << "  \"facts\": [\n";
    for (size_t i = 0; i < facts_.size(); ++i) {
        const auto& f = facts_[i];
        oss << "    {\"fact_text\":\"" << JsonEscape(f.fact_text)
            << "\",\"created_at_ms\":" << f.created_at_ms << "}";
        if (i + 1 < facts_.size()) oss << ",";
        oss << "\n";
    }
    oss << "  ],\n";

    // Episodes
    oss << "  \"episodes\": [\n";
    for (size_t i = 0; i < episodes_.size(); ++i) {
        const auto& e = episodes_[i];
        oss << "    {\"summary\":\"" << JsonEscape(e.summary)
            << "\",\"tags\":[";
        for (size_t ti = 0; ti < e.tags.size(); ++ti) {
            oss << "\"" << JsonEscape(e.tags[ti]) << "\"";
            if (ti + 1 < e.tags.size()) oss << ",";
        }
        oss << "],\"created_at_ms\":" << e.created_at_ms << "}";
        if (i + 1 < episodes_.size()) oss << ",";
        oss << "\n";
    }
    oss << "  ]\n";
    oss << "  ,\n";
    // Affective Profile
    oss << "  \"affective_profile\": {\n";
    oss << "    \"preferred_persona_on_sad\": \"" << JsonEscape(affective_profile_.preferred_persona_on_sad) << "\",\n";
    oss << "    \"stressors\": [";
    for (size_t i = 0; i < affective_profile_.stressors.size(); ++i) {
        oss << "\"" << JsonEscape(affective_profile_.stressors[i]) << "\"";
        if (i + 1 < affective_profile_.stressors.size()) oss << ",";
    }
    oss << "],\n";
    oss << "    \"anti_patterns\": [";
    for (size_t i = 0; i < affective_profile_.anti_patterns.size(); ++i) {
        oss << "\"" << JsonEscape(affective_profile_.anti_patterns[i]) << "\"";
        if (i + 1 < affective_profile_.anti_patterns.size()) oss << ",";
    }
    oss << "],\n";
    oss << "    \"soothing_anchors\": [";
    for (size_t i = 0; i < affective_profile_.soothing_anchors.size(); ++i) {
        oss << "\"" << JsonEscape(affective_profile_.soothing_anchors[i]) << "\"";
        if (i + 1 < affective_profile_.soothing_anchors.size()) oss << ",";
    }
    oss << "]\n";
    oss << "  }\n";

    oss << "}\n";
    return oss.str();
}

bool MemoryStore::FromJson(const std::string& json_str) {
    std::lock_guard<std::mutex> lock(mtx_);
    profiles_.clear();
    facts_.clear();
    episodes_.clear();

    // 简单高效的状态流式解析器
    // 1. 解析 facts
    size_t facts_pos = json_str.find("\"facts\"");
    if (facts_pos != std::string::npos) {
        size_t arr_start = json_str.find('[', facts_pos);
        size_t arr_end = (arr_start != std::string::npos) ? FindMatchingBracket(json_str, arr_start, '[', ']') : std::string::npos;
        if (arr_start != std::string::npos && arr_end != std::string::npos) {
            size_t cursor = arr_start + 1;
            while (cursor < arr_end) {
                size_t obj_start = json_str.find('{', cursor);
                if (obj_start == std::string::npos || obj_start >= arr_end) break;
                size_t obj_end = FindMatchingBracket(json_str, obj_start, '{', '}');
                if (obj_end == std::string::npos || obj_end > arr_end) break;

                std::string obj_str = json_str.substr(obj_start, obj_end - obj_start + 1);
                std::string text = ExtractJsonString(obj_str, "fact_text");
                int64_t ts = ExtractJsonInt64(obj_str, "created_at_ms");
                if (!text.empty()) {
                    audio_agent::MemoryFact mf;
                    mf.fact_text = text;
                    mf.created_at_ms = ts;
                    facts_.push_back(std::move(mf));
                }
                cursor = obj_end + 1;
            }
        }
    }

    // 2. 解析 profiles
    size_t profiles_pos = json_str.find("\"profiles\"");
    if (profiles_pos != std::string::npos) {
        size_t arr_start = json_str.find('[', profiles_pos);
        size_t arr_end = (arr_start != std::string::npos) ? FindMatchingBracket(json_str, arr_start, '[', ']') : std::string::npos;
        if (arr_start != std::string::npos && arr_end != std::string::npos) {
            size_t cursor = arr_start + 1;
            while (cursor < arr_end) {
                size_t obj_start = json_str.find('{', cursor);
                if (obj_start == std::string::npos || obj_start >= arr_end) break;
                size_t obj_end = FindMatchingBracket(json_str, obj_start, '{', '}');
                if (obj_end == std::string::npos || obj_end > arr_end) break;

                std::string obj_str = json_str.substr(obj_start, obj_end - obj_start + 1);
                std::string cat = ExtractJsonString(obj_str, "category");
                std::string k = ExtractJsonString(obj_str, "key");
                std::string v = ExtractJsonString(obj_str, "value");
                int64_t ts = ExtractJsonInt64(obj_str, "updated_at_ms");
                if (!cat.empty() && !k.empty()) {
                    ProfileItem pi;
                    pi.category = cat;
                    pi.key = k;
                    pi.value = v;
                    pi.updated_at_ms = ts;
                    profiles_.push_back(std::move(pi));
                }
                cursor = obj_end + 1;
            }
        }
    }

    // 3. 解析 episodes
    size_t episodes_pos = json_str.find("\"episodes\"");
    if (episodes_pos != std::string::npos) {
        size_t arr_start = json_str.find('[', episodes_pos);
        size_t arr_end = (arr_start != std::string::npos) ? FindMatchingBracket(json_str, arr_start, '[', ']') : std::string::npos;
        if (arr_start != std::string::npos && arr_end != std::string::npos) {
            size_t cursor = arr_start + 1;
            while (cursor < arr_end) {
                size_t obj_start = json_str.find('{', cursor);
                if (obj_start == std::string::npos || obj_start >= arr_end) break;
                size_t obj_end = FindMatchingBracket(json_str, obj_start, '{', '}');
                if (obj_end == std::string::npos || obj_end > arr_end) break;

                std::string obj_str = json_str.substr(obj_start, obj_end - obj_start + 1);
                std::string summary = ExtractJsonString(obj_str, "summary");
                int64_t ts = ExtractJsonInt64(obj_str, "created_at_ms");
                auto tags = ExtractJsonStringArray(obj_str, "tags");
                if (!summary.empty()) {
                    EpisodeItem ei;
                    ei.summary = summary;
                    ei.tags = std::move(tags);
                    ei.created_at_ms = ts;
                    episodes_.push_back(std::move(ei));
                }
                cursor = obj_end + 1;
            }
        }
    }
    // 4. 解析 affective_profile
    size_t aff_pos = json_str.find("\"affective_profile\"");
    if (aff_pos != std::string::npos) {
        size_t obj_start = json_str.find('{', aff_pos);
        if (obj_start != std::string::npos) {
            size_t obj_end = FindMatchingBracket(json_str, obj_start, '{', '}');
            if (obj_end != std::string::npos) {
                std::string aff_str = json_str.substr(obj_start, obj_end - obj_start + 1);
                affective_profile_.preferred_persona_on_sad = ExtractJsonString(aff_str, "preferred_persona_on_sad");
                if (affective_profile_.preferred_persona_on_sad.empty()) {
                    affective_profile_.preferred_persona_on_sad = "companion";
                }
                affective_profile_.stressors = ExtractJsonStringArray(aff_str, "stressors");
                affective_profile_.anti_patterns = ExtractJsonStringArray(aff_str, "anti_patterns");
                affective_profile_.soothing_anchors = ExtractJsonStringArray(aff_str, "soothing_anchors");
            }
        }
    }

    NotifyChangedLocked();
    return true;
}

} // namespace avatar_harness
