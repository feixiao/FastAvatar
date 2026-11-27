#include "MemoryStore.hpp"

#include <chrono>
#include <sstream>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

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
    if (!FromJson(content)) {
        return false;
    }
    std::string sidecar_path = path + ".vectors.f32";
    if (fs_->FileExists(sidecar_path)) {
        std::string bin = fs_->ReadFile(sidecar_path);
        if (!bin.empty() && (bin.size() % sizeof(float) == 0)) {
            std::lock_guard<std::mutex> lock(mtx_);
            size_t count = bin.size() / sizeof(float);
            vector_blob_.resize(count);
            std::memcpy(vector_blob_.data(), bin.data(), bin.size());
        }
    }
    return true;
}

bool MemoryStore::Save(const std::string& custom_path) {
    if (!fs_) return false;
    std::string path = custom_path.empty() ? (fs_->GetAppDataDir() + "/" + filename_) : custom_path;
    // 快照与写盘在同一把锁内：多个写者按序落盘，后写者的快照一定不旧于先写者
    std::lock_guard<std::mutex> save_lock(save_mtx_);
    std::string json_data = ToJson();
    if (!fs_->WriteFile(path, json_data)) {
        return false;
    }
    std::string sidecar_data;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!vector_blob_.empty()) {
            sidecar_data.resize(vector_blob_.size() * sizeof(float));
            std::memcpy(&sidecar_data[0], vector_blob_.data(), sidecar_data.size());
        }
    }
    if (!sidecar_data.empty()) {
        return fs_->WriteFile(path + ".vectors.f32", sidecar_data);
    }
    return true;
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
    oss << "  ],\n";
    // Evidences (Candidate F)
    oss << "  \"vector_dims\": " << vector_dims_ << ",\n";
    oss << "  \"evidences\": [\n";
    for (size_t i = 0; i < evidences_.size(); ++i) {
        const auto& ev = evidences_[i];
        oss << "    {\"id\":\"" << JsonEscape(ev.id)
            << "\",\"turn_id\":\"" << JsonEscape(ev.turn_id)
            << "\",\"claim\":\"" << JsonEscape(ev.claim)
            << "\",\"raw_quote\":\"" << JsonEscape(ev.raw_quote)
            << "\",\"tags\":[";
        for (size_t ti = 0; ti < ev.tags.size(); ++ti) {
            oss << "\"" << JsonEscape(ev.tags[ti]) << "\"";
            if (ti + 1 < ev.tags.size()) oss << ",";
        }
        oss << "],\"created_at_ms\":" << ev.created_at_ms
            << ",\"vector_index\":" << ev.vector_index << "}";
        if (i + 1 < evidences_.size()) oss << ",";
        oss << "\n";
    }
    oss << "  ],\n";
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
    evidences_.clear();
    vector_dims_ = static_cast<size_t>(std::max<int64_t>(0, ExtractJsonInt64(json_str, "vector_dims")));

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

    // 5. 解析 evidences (Candidate F)
    size_t ev_pos = json_str.find("\"evidences\"");
    if (ev_pos != std::string::npos) {
        size_t arr_start = json_str.find('[', ev_pos);
        size_t arr_end = (arr_start != std::string::npos) ? FindMatchingBracket(json_str, arr_start, '[', ']') : std::string::npos;
        if (arr_start != std::string::npos && arr_end != std::string::npos) {
            size_t cursor = arr_start + 1;
            while (cursor < arr_end) {
                size_t obj_start = json_str.find('{', cursor);
                if (obj_start == std::string::npos || obj_start >= arr_end) break;
                size_t obj_end = FindMatchingBracket(json_str, obj_start, '{', '}');
                if (obj_end == std::string::npos || obj_end > arr_end) break;

                std::string obj_str = json_str.substr(obj_start, obj_end - obj_start + 1);
                EvidenceItem ev;
                ev.id = ExtractJsonString(obj_str, "id");
                ev.turn_id = ExtractJsonString(obj_str, "turn_id");
                ev.claim = ExtractJsonString(obj_str, "claim");
                ev.raw_quote = ExtractJsonString(obj_str, "raw_quote");
                ev.tags = ExtractJsonStringArray(obj_str, "tags");
                ev.created_at_ms = ExtractJsonInt64(obj_str, "created_at_ms");
                ev.vector_index = static_cast<int32_t>(ExtractJsonInt64(obj_str, "vector_index"));
                if (!ev.claim.empty() && !ev.raw_quote.empty()) {
                    evidences_.push_back(std::move(ev));
                }
                cursor = obj_end + 1;
            }
        }
    }

    NotifyChangedLocked();
    return true;
}

namespace {

// UTF-8 codepoint 拆分为单字与双字 n-gram，兼顾中英文检索
std::vector<std::string> ExtractUtf8Chars(const std::string& text) {
    std::vector<std::string> chars;
    for (size_t i = 0; i < text.size();) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        size_t len = 1;
        if ((c & 0x80) == 0) {
            len = 1;
        } else if ((c & 0xE0) == 0xC0) {
            len = 2;
        } else if ((c & 0xF0) == 0xE0) {
            len = 3;
        } else if ((c & 0xF8) == 0xF0) {
            len = 4;
        }
        if (i + len > text.size()) len = 1;
        std::string ch = text.substr(i, len);
        if (len == 1 && ch[0] >= 'A' && ch[0] <= 'Z') {
            ch[0] = static_cast<char>(ch[0] - 'A' + 'a');
        }
        if (!(len == 1 && static_cast<unsigned char>(ch[0]) <= 32)) {
            chars.push_back(std::move(ch));
        }
        i += len;
    }
    return chars;
}

std::vector<std::string> TokenizeForBm25(const std::string& text) {
    auto chars = ExtractUtf8Chars(text);
    std::vector<std::string> tokens;
    tokens.reserve(chars.size() * 2);
    for (size_t i = 0; i < chars.size(); ++i) {
        tokens.push_back(chars[i]);
        if (i + 1 < chars.size()) {
            tokens.push_back(chars[i] + chars[i + 1]);
        }
    }
    return tokens;
}

std::string NormalizeForQuoteCheck(const std::string& s) {
    auto chars = ExtractUtf8Chars(s);
    std::string out;
    out.reserve(s.size());
    for (const auto& ch : chars) {
        if (ch == "," || ch == "." || ch == "!" || ch == "?" || ch == ";" || ch == ":" ||
            ch == "'" || ch == "\"" || ch == "，" || ch == "。" || ch == "！" || ch == "？" ||
            ch == "；" || ch == "：" || ch == "“" || ch == "”" || ch == "、") {
            continue;
        }
        out += ch;
    }
    return out;
}

double CosineSimilarity(const float* a, const float* b, size_t dims) {
    if (!a || !b || dims == 0) return 0.0;
    double dot = 0.0, na = 0.0, nb = 0.0;
    for (size_t i = 0; i < dims; ++i) {
        double va = a[i];
        double vb = b[i];
        dot += va * vb;
        na += va * va;
        nb += vb * vb;
    }
    if (na <= 1e-12 || nb <= 1e-12) return 0.0;
    return dot / (std::sqrt(na) * std::sqrt(nb));
}

} // namespace

bool MemoryStore::VerifyRawQuote(const std::string& source_text, const std::string& raw_quote) {
    std::string norm_src = NormalizeForQuoteCheck(source_text);
    std::string norm_quote = NormalizeForQuoteCheck(raw_quote);
    if (norm_quote.empty() || norm_src.empty()) return false;
    return norm_src.find(norm_quote) != std::string::npos;
}

bool MemoryStore::AddEvidence(
    EvidenceItem item,
    const std::string& source_text,
    const std::vector<float>& embedding
) {
    if (item.claim.empty() || !VerifyRawQuote(source_text, item.raw_quote)) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mtx_);
    for (const auto& existing : evidences_) {
        if (existing.claim == item.claim && existing.raw_quote == item.raw_quote) {
            return false; // 去重
        }
    }

    if (item.created_at_ms <= 0) {
        item.created_at_ms = GetCurrentTimeMs();
    }
    if (item.id.empty()) {
        item.id = "ev-" + std::to_string(evidences_.size() + 1) + "-" + std::to_string(item.created_at_ms);
    }

    item.vector_index = -1;
    if (!embedding.empty()) {
        if (vector_dims_ == 0) {
            vector_dims_ = embedding.size();
        }
        if (embedding.size() == vector_dims_) {
            item.vector_index = static_cast<int32_t>(vector_blob_.size() / vector_dims_);
            vector_blob_.insert(vector_blob_.end(), embedding.begin(), embedding.end());
        }
    }

    evidences_.push_back(std::move(item));
    NotifyChangedLocked();
    return true;
}

std::vector<EvidenceItem> MemoryStore::GetAllEvidences() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return evidences_;
}

size_t MemoryStore::GetVectorDims() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return vector_dims_;
}

std::vector<EvidenceItem> MemoryStore::RetrieveRelevantEvidence(
    const std::string& query,
    size_t top_k,
    const std::vector<float>& query_embedding
) const {
    std::vector<EvidenceItem> docs;
    size_t dims = 0;
    std::vector<float> blob;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        docs = evidences_;
        dims = vector_dims_;
        blob = vector_blob_;
    }

    if (docs.empty() || top_k == 0) return {};

    auto query_tokens = TokenizeForBm25(query);
    bool use_vec = (!query_embedding.empty() && dims > 0 && query_embedding.size() == dims);

    std::vector<std::vector<std::string>> doc_tokens(docs.size());
    std::vector<std::unordered_map<std::string, int>> doc_tfs(docs.size());
    std::unordered_map<std::string, int> doc_freq;
    size_t total_len = 0;

    for (size_t i = 0; i < docs.size(); ++i) {
        std::string combined = docs[i].claim + " " + docs[i].raw_quote;
        for (const auto& t : docs[i].tags) {
            combined += " " + t;
        }
        doc_tokens[i] = TokenizeForBm25(combined);
        total_len += doc_tokens[i].size();
        std::unordered_set<std::string> seen;
        for (const auto& tok : doc_tokens[i]) {
            doc_tfs[i][tok]++;
            if (seen.insert(tok).second) {
                doc_freq[tok]++;
            }
        }
    }

    double avg_len = docs.empty() ? 1.0 : static_cast<double>(total_len) / static_cast<double>(docs.size());
    if (avg_len <= 0.0) avg_len = 1.0;

    const double k1 = 1.2;
    const double b = 0.75;
    const double num_docs = static_cast<double>(docs.size());
    const int64_t now_ms = GetCurrentTimeMs();

    std::vector<double> bm25_scores(docs.size(), 0.0);
    double max_bm25 = 0.0;

    std::unordered_set<std::string> q_seen(query_tokens.begin(), query_tokens.end());
    for (size_t i = 0; i < docs.size(); ++i) {
        double score = 0.0;
        double doc_len = static_cast<double>(doc_tokens[i].size());
        for (const auto& qtok : q_seen) {
            auto tf_it = doc_tfs[i].find(qtok);
            if (tf_it == doc_tfs[i].end()) continue;
            double tf = static_cast<double>(tf_it->second);
            double df = static_cast<double>(doc_freq[qtok]);
            double idf = std::log(1.0 + (num_docs - df + 0.5) / (df + 0.5));
            if (idf < 0.1) idf = 0.1;
            double tf_norm = (tf * (k1 + 1.0)) / (tf + k1 * (1.0 - b + b * (doc_len / avg_len)));
            score += idf * tf_norm;
        }
        bm25_scores[i] = score;
        if (score > max_bm25) max_bm25 = score;
    }

    struct Scored {
        size_t idx;
        double score;
    };
    std::vector<Scored> ranked;
    for (size_t i = 0; i < docs.size(); ++i) {
        double norm_bm25 = (max_bm25 > 0.0) ? (bm25_scores[i] / max_bm25) : 0.0;
        double cos_sim = 0.0;
        if (use_vec && docs[i].vector_index >= 0) {
            size_t offset = static_cast<size_t>(docs[i].vector_index) * dims;
            if (offset + dims <= blob.size()) {
                cos_sim = std::max(0.0, CosineSimilarity(query_embedding.data(), blob.data() + offset, dims));
            }
        }
        double combined = use_vec ? (0.5 * norm_bm25 + 0.5 * cos_sim) : norm_bm25;
        if (combined <= 0.0) continue;

        double age_days = std::max(0.0, static_cast<double>(now_ms - docs[i].created_at_ms) / 86400000.0);
        double decay = 1.0 / (1.0 + std::log1p(age_days));
        ranked.push_back({i, combined * decay});
    }

    std::sort(ranked.begin(), ranked.end(), [](const Scored& a, const Scored& b) {
        return a.score > b.score;
    });

    std::vector<EvidenceItem> out;
    size_t limit = std::min(top_k, ranked.size());
    out.reserve(limit);
    for (size_t i = 0; i < limit; ++i) {
        out.push_back(docs[ranked[i].idx]);
    }
    return out;
}

} // namespace avatar_harness
