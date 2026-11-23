#include "TextFrontend.hpp"
#include "nlohmann/json.hpp"

#include <fstream>
#include <sstream>
#include <regex>
#include <algorithm>
#include <cctype>

namespace audio_agent {

using json = nlohmann::json;

static const std::vector<std::string> INITIALS = {
    "zh", "ch", "sh", "b", "p", "m", "f", "d", "t", "n", "l",
    "g", "k", "h", "j", "q", "x", "r", "z", "c", "s", "y", "w"
};

static const std::unordered_map<char, std::string> DIGITS_MAP = {
    {'0', "零"}, {'1', "一"}, {'2', "二"}, {'3', "三"}, {'4', "四"},
    {'5', "五"}, {'6', "六"}, {'7', "七"}, {'8', "八"}, {'9', "九"}
};

static const std::vector<std::string> UNITS = {"", "十", "百", "千"};
static const std::vector<std::string> BIG_UNITS = {"", "万", "亿"};

static const std::string PUNCT_CHARS = ",.?!;:\"'()—…";
static const std::string NEUTRAL_CHARS = "的地得了吗呢吧啊呀哪么们子头啦嘛";
static const std::string DIGITS_OR_NUMS = "一二三四五六七八九十零百千万亿";
static const std::vector<std::string> ORDINAL_PREFIXES = {"第", "周", "初"};

static const std::vector<std::pair<std::string, std::string>> PUNCT_MAP = {
    {"：", ":"}, {"；", ";"}, {"，", ","}, {"。", "."}, {"！", "!"}, {"？", "?"},
    {"“", "\""}, {"”", "\""}, {"‘", "'"}, {"’", "'"}, {"（", "("}, {"）", ")"},
    {"【", "("}, {"】", ")"}, {"《", "\""}, {"》", "\""}, {"、", ","},
    {"—", "—"}, {"……", "…"}, {"～", "—"}
};

static std::string StringReplaceAll(std::string str, const std::string& from, const std::string& to) {
    if (from.empty()) return str;
    size_t start_pos = 0;
    while ((start_pos = str.find(from, start_pos)) != std::string::npos) {
        str.replace(start_pos, from.length(), to);
        start_pos += to.length();
    }
    return str;
}

static std::vector<std::string> SplitUtf8Chars(const std::string& text) {
    std::vector<std::string> chars;
    for (size_t i = 0; i < text.size(); ) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        size_t len = 1;
        if ((c & 0x80) == 0) len = 1;
        else if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (i + len > text.size()) len = text.size() - i;
        chars.push_back(text.substr(i, len));
        i += len;
    }
    return chars;
}

static std::string NumToChineseSection(const std::string& s) {
    long long val = 0;
    try {
        val = std::stoll(s);
    } catch (...) {
        return "";
    }
    if (val == 0) return "";

    std::string p = s;
    if (p.length() < 4) {
        p = std::string(4 - p.length(), '0') + p;
    }

    std::string res;
    bool zero_flag = false;
    for (int i = 0; i < 4; i++) {
        int d = p[i] - '0';
        std::string u = UNITS[3 - i];
        if (d != 0) {
            if (zero_flag) {
                res += "零";
                zero_flag = false;
            }
            auto it = DIGITS_MAP.find(p[i]);
            res += (it != DIGITS_MAP.end() ? it->second : std::string(1, p[i])) + u;
        } else if (!res.empty()) {
            zero_flag = true;
        }
    }
    if (res.rfind("一十", 0) == 0) {
        res = res.substr(3); // drop "一" in UTF-8 (3 bytes)
    }
    return res;
}

std::string TextFrontend::NumToChinese(int64_t n) {
    if (n == 0) return "零";
    if (n < 0) return "负" + NumToChinese(-n);

    std::string s = std::to_string(n);
    std::vector<std::string> groups;
    while (!s.empty()) {
        size_t from = (s.length() > 4) ? (s.length() - 4) : 0;
        groups.push_back(s.substr(from));
        s = s.substr(0, from);
    }

    std::string res;
    for (size_t i = 0; i < groups.size(); i++) {
        std::string sec = NumToChineseSection(groups[i]);
        if (!sec.empty()) {
            std::string big_unit = (i < BIG_UNITS.size()) ? BIG_UNITS[i] : "";
            res = sec + big_unit + res;
        } else if (!res.empty() && res.rfind("零", 0) != 0) {
            res = "零" + res;
        }
    }

    // Clean up consecutive zeros
    res = std::regex_replace(res, std::regex("零+"), "零");
    res = std::regex_replace(res, std::regex("零+$"), "");
    if (res.rfind("一十", 0) == 0) {
        res = res.substr(3);
    }
    return res.empty() ? "零" : res;
}

std::string TextFrontend::NormalizePunct(const std::string& text) {
    std::string t = text;
    for (const auto& kv : PUNCT_MAP) {
        t = StringReplaceAll(t, kv.first, kv.second);
    }
    return t;
}

std::string TextFrontend::NormalizeDecimalOrInt(const std::string& str) {
    std::string s = str;
    // trim
    size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "零";
    size_t end = s.find_last_not_of(" \t\r\n");
    s = s.substr(start, end - start + 1);

    if (s.find('.') != std::string::npos) {
        size_t dot_pos = s.find('.');
        std::string p1 = s.substr(0, dot_pos);
        std::string p2 = s.substr(dot_pos + 1);
        bool is_neg = (!p1.empty() && p1[0] == '-');
        if (is_neg) p1 = p1.substr(1);
        std::string prefix = is_neg ? "负" : "";

        std::string int_part = "零";
        if (!p1.empty()) {
            try { int_part = NumToChinese(std::stoll(p1)); } catch (...) {}
        }

        std::string dec_part;
        for (char c : p2) {
            auto it = DIGITS_MAP.find(c);
            dec_part += (it != DIGITS_MAP.end() ? it->second : std::string(1, c));
        }
        return prefix + int_part + (!dec_part.empty() ? ("点" + dec_part) : "");
    }

    try {
        return NumToChinese(std::stoll(s));
    } catch (...) {
        return s;
    }
}

std::string TextFrontend::NormalizeNumbers(const std::string& text) {
    std::string t = text;

    // 1. Year: (\d{2,4})年
    try {
        std::regex re_year("([0-9]{2,4})年");
        std::smatch m;
        std::string out;
        std::string cur = t;
        while (std::regex_search(cur, m, re_year)) {
            out += m.prefix().str();
            std::string y = m[1].str();
            for (char c : y) {
                auto it = DIGITS_MAP.find(c);
                out += (it != DIGITS_MAP.end() ? it->second : std::string(1, c));
            }
            out += "年";
            cur = m.suffix().str();
        }
        out += cur;
        t = out;
    } catch (...) {}

    // 2. Time: (\d{1,2}):(\d{2})
    try {
        std::regex re_time("(^|[^0-9])([0-9]{1,2}):([0-9]{2})([^0-9]|$)");
        std::smatch m;
        std::string out;
        std::string cur = t;
        while (std::regex_search(cur, m, re_time)) {
            out += m.prefix().str();
            out += m[1].str();
            long long h = std::stoll(m[2].str());
            long long mi = std::stoll(m[3].str());
            out += NumToChinese(h) + "点";
            if (mi == 0) out += "整";
            else if (mi == 30) out += "半";
            else out += NumToChinese(mi) + "分";
            cur = m[4].str() + m.suffix().str();
        }
        out += cur;
        t = out;
    } catch (...) {}

    // Currency: [¥￥](\d+(\.\d+)?)
    try {
        std::regex re_curr("(-?)[¥￥]([0-9]+(?:\\.[0-9]+)?|\\.[0-9]+)");
        std::smatch m;
        std::string out;
        std::string cur = t;
        while (std::regex_search(cur, m, re_curr)) {
            out += m.prefix().str();
            std::string prefix = (m[1].str() == "-") ? "负" : "";
            out += prefix + NormalizeDecimalOrInt(m[2].str()) + "元";
            cur = m.suffix().str();
        }
        out += cur;
        t = out;
    } catch (...) {}

    // 3. Percent: (-?(?:\d+(\.\d+)?|\.\d+))%
    try {
        std::regex re_pct("(-?(?:[0-9]+(?:\\.[0-9]+)?|\\.[0-9]+))%");
        std::smatch m;
        std::string out;
        std::string cur = t;
        while (std::regex_search(cur, m, re_pct)) {
            out += m.prefix().str();
            std::string v = m[1].str();
            if (!v.empty() && v[0] == '-') {
                out += "负百分之" + NormalizeDecimalOrInt(v.substr(1));
            } else {
                out += "百分之" + NormalizeDecimalOrInt(v);
            }
            cur = m.suffix().str();
        }
        out += cur;
        t = out;
    } catch (...) {}

    // 4. Fractions: (\d+)/(\d+)
    try {
        std::regex re_frac("(^|[^0-9])([0-9]+)/([0-9]+)([^0-9]|$)");
        std::smatch m;
        std::string out;
        std::string cur = t;
        while (std::regex_search(cur, m, re_frac)) {
            out += m.prefix().str();
            out += m[1].str();
            long long n = std::stoll(m[2].str());
            long long d = std::stoll(m[3].str());
            out += NumToChinese(d) + "分之" + NumToChinese(n);
            cur = m[4].str() + m.suffix().str();
        }
        out += cur;
        t = out;
    } catch (...) {}

    // 5. Decimals: (-?)(\d+)?\.(\d+)
    try {
        std::regex re_dec("(^|[^0-9a-zA-Z])(-?)([0-9]+)?\\.([0-9]+)([^0-9]|$)");
        std::smatch m;
        std::string out;
        std::string cur = t;
        while (std::regex_search(cur, m, re_dec)) {
            out += m.prefix().str();
            out += m[1].str();
            std::string prefix = (m[2].str() == "-") ? "负" : "";
            std::string int_part = "零";
            if (!m[3].str().empty()) {
                try { int_part = NumToChinese(std::stoll(m[3].str())); } catch (...) {}
            }
            std::string dec_part;
            for (char c : m[4].str()) {
                auto it = DIGITS_MAP.find(c);
                dec_part += (it != DIGITS_MAP.end() ? it->second : std::string(1, c));
            }
            out += prefix + int_part + "点" + dec_part;
            cur = m[5].str() + m.suffix().str();
        }
        out += cur;
        t = out;
    } catch (...) {}

    // 6. Long digit sequences (e.g. phone numbers 7+ digits): read digit by digit
    try {
        std::regex re_long("(^|[^0-9])([0-9]{7,})([^0-9]|$)");
        std::smatch m;
        std::string out;
        std::string cur = t;
        while (std::regex_search(cur, m, re_long)) {
            out += m.prefix().str();
            out += m[1].str();
            for (char c : m[2].str()) {
                auto it = DIGITS_MAP.find(c);
                out += (it != DIGITS_MAP.end() ? it->second : std::string(1, c));
            }
            cur = m[3].str() + m.suffix().str();
        }
        out += cur;
        t = out;
    } catch (...) {}

    // 7. Negative integers: -(0|[1-9]\d*)
    try {
        std::regex re_neg("(^|[^0-9a-zA-Z])-(0|[1-9][0-9]*)([^0-9]|$)");
        std::smatch m;
        std::string out;
        std::string cur = t;
        while (std::regex_search(cur, m, re_neg)) {
            out += m.prefix().str();
            out += m[1].str();
            long long val = std::stoll(m[2].str());
            out += "负" + NumToChinese(val);
            cur = m[3].str() + m.suffix().str();
        }
        out += cur;
        t = out;
    } catch (...) {}

    // 8. Plain integers: \d+
    try {
        std::regex re_int("(^|[^0-9])([0-9]+)([^0-9]|$)");
        std::smatch m;
        std::string out;
        std::string cur = t;
        while (std::regex_search(cur, m, re_int)) {
            out += m.prefix().str();
            out += m[1].str();
            long long val = std::stoll(m[2].str());
            out += NumToChinese(val);
            cur = m[3].str() + m.suffix().str();
        }
        out += cur;
        t = out;
    } catch (...) {}
    return t;
}

std::tuple<std::string, std::string, int> TextFrontend::SplitPinyin(const std::string& input) {
    std::string py = input;
    std::transform(py.begin(), py.end(), py.begin(), [](unsigned char c) { return std::tolower(c); });
    // trim
    size_t s = py.find_first_not_of(" \t\r\n");
    if (s == std::string::npos) return {"", "", 0};
    size_t e = py.find_last_not_of(" \t\r\n");
    py = py.substr(s, e - s + 1);

    int tone = 5;
    if (!py.empty() && std::isdigit(static_cast<unsigned char>(py.back()))) {
        int d = py.back() - '0';
        tone = (d == 0) ? 5 : d;
        py.pop_back();
    }

    py = StringReplaceAll(py, "ü", "v");
    py = StringReplaceAll(py, "u:", "v");

    if (!py.empty() && (py[0] == 'j' || py[0] == 'q' || py[0] == 'x' || py[0] == 'y')) {
        char p = py[0];
        std::string rest = py.substr(1);
        if (rest == "u") rest = "v";
        else if (rest == "ue") rest = "ve";
        else if (rest == "uan") rest = "van";
        else if (rest == "un") rest = "vn";
        py = std::string(1, p) + rest;
    }

    std::string init;
    for (const auto& i : INITIALS) {
        if (py.rfind(i, 0) == 0) {
            init = i;
            py = py.substr(i.length());
            break;
        }
    }

    std::string fin = py;
    if (fin == "ue") fin = "ve";
    else if (fin == "uen") fin = "un";
    else if (fin == "uei") fin = "ui";
    else if (fin == "iou") fin = "iu";

    if (fin == "i") {
        if (init == "zh" || init == "ch" || init == "sh" || init == "r") {
            fin = "ir";
        } else if (init == "z" || init == "c" || init == "s") {
            fin = "iz";
        }
    }

    return {init, fin, tone};
}

bool TextFrontend::Load(const std::string& config_path, const std::string& pinyin_dict_path) {
    std::ifstream cfg_file(config_path);
    if (!cfg_file.is_open()) return false;
    std::stringstream cfg_buf;
    cfg_buf << cfg_file.rdbuf();

    std::ifstream dict_file(pinyin_dict_path);
    if (!dict_file.is_open()) return false;
    std::stringstream dict_buf;
    dict_buf << dict_file.rdbuf();

    return LoadJsonStrings(cfg_buf.str(), dict_buf.str());
}

bool TextFrontend::LoadJsonStrings(const std::string& config_json, const std::string& pinyin_dict_json) {
    try {
        json cfg = json::parse(config_json);
        if (cfg.contains("symbols") && cfg["symbols"].is_array()) {
            symbol_to_id_.clear();
            const auto& syms = cfg["symbols"];
            for (size_t i = 0; i < syms.size(); i++) {
                symbol_to_id_[syms[i].get<std::string>()] = static_cast<int>(i);
            }
        } else {
            return false;
        }

        json dict = json::parse(pinyin_dict_json);
        if (dict.is_object()) {
            pinyin_dict_.clear();
            for (auto it = dict.begin(); it != dict.end(); ++it) {
                pinyin_dict_[it.key()] = it.value().get<std::string>();
            }
        } else {
            return false;
        }

        is_loaded_ = true;
        return true;
    } catch (...) {
        return false;
    }
}

struct CharPhone {
    std::string ch;
    std::string init;
    std::string fin;
    int tone{0};
};

Phonemized TextFrontend::Phonemize(const std::string& text) const {
    Phonemized result;
    std::string norm = NormalizePunct(NormalizeNumbers(text));
    std::vector<std::string> utf8_chars = SplitUtf8Chars(norm);

    std::vector<CharPhone> parsed;
    for (const auto& ch : utf8_chars) {
        if (ch.empty() || ch == " " || ch == "\t" || ch == "\r" || ch == "\n") {
            continue;
        }
        if (PUNCT_CHARS.find(ch) != std::string::npos) {
            parsed.push_back({ch, "", "", 0});
        } else {
            auto it = pinyin_dict_.find(ch);
            if (it != pinyin_dict_.end()) {
                auto [init, fin, tone] = SplitPinyin(it->second);
                parsed.push_back({ch, init, fin, tone});
            } else {
                // unmapped character, treated as punctuation/unknown symbol
                parsed.push_back({ch, "", "", 0});
            }
        }
    }

    // Tone Sandhi
    for (size_t i = 0; i < parsed.size(); i++) {
        auto& cur = parsed[i];
        const CharPhone* next = (i + 1 < parsed.size()) ? &parsed[i + 1] : nullptr;
        int next_tone = next ? next->tone : 0;

        // 1. AA reduplication -> 2nd is neutral (5)
        if (next && cur.ch == next->ch) {
            parsed[i + 1].tone = 5;
        }

        // 2. Neutral particles
        if (NEUTRAL_CHARS.find(cur.ch) != std::string::npos) {
            cur.tone = 5;
        }

        // 3. 不
        if (cur.ch == "不") {
            std::string prev_ch = (i > 0) ? parsed[i - 1].ch : "";
            std::string next_ch = next ? next->ch : "";
            if (!prev_ch.empty() && !next_ch.empty() && prev_ch == next_ch && DIGITS_OR_NUMS.find(prev_ch) == std::string::npos) {
                cur.tone = 5;
            } else if (next_tone == 4) {
                cur.tone = 2;
            }
        }

        // 4. 一
        if (cur.ch == "一") {
            std::string prev_ch = (i > 0) ? parsed[i - 1].ch : "";
            std::string next_ch = next ? next->ch : "";
            if (!prev_ch.empty() && !next_ch.empty() && prev_ch == next_ch && DIGITS_OR_NUMS.find(prev_ch) == std::string::npos) {
                cur.tone = 5;
            } else if (!prev_ch.empty() && (std::find(ORDINAL_PREFIXES.begin(), ORDINAL_PREFIXES.end(), prev_ch) != ORDINAL_PREFIXES.end() || prev_ch == "礼拜")) {
                cur.tone = 1;
            } else if (next_tone == 4) {
                cur.tone = 2;
            } else if (next_tone >= 1 && next_tone <= 3) {
                cur.tone = 4;
            }
        }
    }

    // 5. Consecutive 3-3 tone sandhi (left to right)
    for (size_t i = 0; i + 1 < parsed.size(); i++) {
        if (parsed[i].tone == 3 && parsed[i + 1].tone == 3) {
            parsed[i].tone = 2;
        }
    }

    // Emit tokens and stress
    int bos_id = 1;
    auto it_bos = symbol_to_id_.find("<bos>");
    if (it_bos != symbol_to_id_.end()) bos_id = it_bos->second;

    int eos_id = 2;
    auto it_eos = symbol_to_id_.find("<eos>");
    if (it_eos != symbol_to_id_.end()) eos_id = it_eos->second;

    result.ids.push_back(bos_id);
    result.stress.push_back(0);

    for (const auto& cp : parsed) {
        if (cp.init.empty() && cp.fin.empty()) {
            auto it = symbol_to_id_.find(cp.ch);
            if (it != symbol_to_id_.end()) {
                result.ids.push_back(it->second);
                result.stress.push_back(0);
            }
        } else {
            int tn = std::max(0, std::min(cp.tone, 5));
            if (!cp.init.empty()) {
                auto it = symbol_to_id_.find(cp.init);
                if (it != symbol_to_id_.end()) {
                    result.ids.push_back(it->second);
                    result.stress.push_back(tn);
                }
            }
            if (!cp.fin.empty()) {
                auto it = symbol_to_id_.find(cp.fin);
                if (it != symbol_to_id_.end()) {
                    result.ids.push_back(it->second);
                    result.stress.push_back(tn);
                }
            }
        }
    }

    result.ids.push_back(eos_id);
    result.stress.push_back(0);

    return result;
}

std::vector<std::string> TextFrontend::SplitSentences(const std::string& text) {
    std::vector<std::string> sentences;
    std::string cur;
    std::vector<std::string> chars = SplitUtf8Chars(text);

    for (size_t i = 0; i < chars.size(); i++) {
        const auto& c = chars[i];
        cur += c;
        if (c == "。" || c == "！" || c == "？" || c == "!" || c == "?" || c == "；" || c == ";" || c == "\n") {
            // attach any closing quotes/brackets immediately following
            while (i + 1 < chars.size()) {
                const auto& next = chars[i + 1];
                if (next == "”" || next == "’" || next == "'" || next == "\"" || next == ")" || next == "）" || next == "】" || next == "》") {
                    cur += next;
                    i++;
                } else {
                    break;
                }
            }
            // trim cur
            size_t s = cur.find_first_not_of(" \t\r\n");
            if (s != std::string::npos) {
                size_t e = cur.find_last_not_of(" \t\r\n");
                sentences.push_back(cur.substr(s, e - s + 1));
            }
            cur.clear();
        }
    }
    size_t s = cur.find_first_not_of(" \t\r\n");
    if (s != std::string::npos) {
        size_t e = cur.find_last_not_of(" \t\r\n");
        sentences.push_back(cur.substr(s, e - s + 1));
    }

    if (sentences.empty() && !text.empty()) {
        sentences.push_back(text);
    }
    return sentences;
}

} // namespace audio_agent
