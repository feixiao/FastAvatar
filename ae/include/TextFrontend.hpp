#pragma once

#include <string>
#include <vector>
#include <unordered_map>
#include <tuple>
#include <cstdint>

namespace audio_agent {

struct Phonemized {
    std::vector<int64_t> ids;
    std::vector<int64_t> stress;
};

class TextFrontend {
public:
    TextFrontend() = default;

    // Load config.json and pinyin_dict.json from filesystem
    bool Load(const std::string& config_path, const std::string& pinyin_dict_path);
    bool LoadJsonStrings(const std::string& config_json, const std::string& pinyin_dict_json);
    bool IsLoaded() const { return is_loaded_; }

    // Text normalization
    static std::string NormalizeNumbers(const std::string& text);
    static std::string NormalizePunct(const std::string& text);
    static std::string NormalizeDecimalOrInt(const std::string& str);
    static std::string NumToChinese(int64_t n);

    // Pinyin decomposition: returns (initial, final, tone 1..5)
    static std::tuple<std::string, std::string, int> SplitPinyin(const std::string& input);

    // Full phonemization pipeline (text -> token ids, stress ids)
    Phonemized Phonemize(const std::string& text) const;

    // Split text into sentence segments
    static std::vector<std::string> SplitSentences(const std::string& text);

    const std::unordered_map<std::string, int>& GetSymbolToId() const { return symbol_to_id_; }

private:
    bool is_loaded_{false};
    std::unordered_map<std::string, int> symbol_to_id_;
    std::unordered_map<std::string, std::string> pinyin_dict_;
};

} // namespace audio_agent
