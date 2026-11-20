#include "StreamingSentenceChunker.hpp"
#include <vector>
#include <algorithm>
#include <cstring>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <cctype>
#include <sstream>
namespace audio_agent {
static const std::unordered_map<std::string, std::string> kChineseActionMap = {
    {"微笑", "smile"},
    {"轻笑", "smile"},
    {"笑", "smile"},
    {"大笑", "laugh"},
    {"偷笑", "chuckle"},
    {"点头", "nod"},
    {"摇头", "shake_head"},
    {"挥手", "waving"},
    {"打招呼", "waving"},
    {"叹气", "sigh"},
    {"叹息", "sigh"},
    {"思考", "think"},
    {"琢磨", "think"},
    {"沉思", "think"},
    {"歪头", "tilt_head"},
    {"眨眼", "blink"},
    {"眨巴眼", "blink"},
    {"鼓掌", "clap"},
    {"抱抱", "hug"},
    {"拥抱", "hug"},
    {"开心", "happy"},
    {"欢呼", "celebrate"},
    {"难过", "sad"},
    {"哭泣", "cry"},
    {"流泪", "cry"},
    {"傲娇", "pout"},
    {"害羞", "shy"},
    {"伸懒腰", "stretch"},
    {"睡觉", "sleep"},
    {"打哈欠", "yawn"},
    {"摸头", "pat_head"},
    {"撒娇", "act_cute"},
    {"跳跃", "jumping"},
    {"跳", "jumping"},
    {"坐下", "sit"},
    {"起立", "stand"},
    {"站起来", "stand"},
    {"走动", "roam"},
    {"漫游", "roam"},
    {"安慰", "review"},
    {"复盘", "review"}
};

static const std::unordered_set<std::string> kKnownEnglishActions = {
    "idle", "waving", "wave", "happy", "jumping", "jump",
    "hug", "comfort", "review", "sleep", "inflate", "scan",
    "roam", "celebrate", "sit", "stand", "nod", "smile",
    "cry", "laugh", "sigh", "think", "wink", "blink",
    "clap", "tilt_head", "stretch", "yawn", "pout", "shy",
    "shake_head", "move_left", "move_right", "move_forward", "move_backward",
    "stop"
};

static void ParseActionDetails(const std::string& body, std::string& action_name, std::string& direction, float& distance) {
    action_name.clear();
    direction.clear();
    distance = 0.0f;
    if (body.empty()) return;

    // Check JSON format: {...}
    if (body.front() == '{' && body.back() == '}') {
        auto extract_json_val = [](const std::string& json, const std::string& key) -> std::string {
            std::string needle = "\"" + key + "\"";
            size_t pos = json.find(needle);
            if (pos == std::string::npos) return "";
            pos += needle.size();
            while (pos < json.size() && (json[pos] == ' ' || json[pos] == ':')) pos++;
            if (pos >= json.size()) return "";
            if (json[pos] == '"') {
                size_t end = json.find('"', pos + 1);
                if (end != std::string::npos) {
                    return json.substr(pos + 1, end - pos - 1);
                }
            } else {
                size_t end = pos;
                while (end < json.size() && json[end] != ',' && json[end] != '}' && json[end] != ' ') end++;
                return json.substr(pos, end - pos);
            }
            return "";
        };

        action_name = extract_json_val(body, "action");
        if (action_name.empty()) action_name = extract_json_val(body, "name");
        direction = extract_json_val(body, "direction");
        std::string dist_str = extract_json_val(body, "distance");
        if (!dist_str.empty()) {
            try { distance = std::stof(dist_str); } catch (...) {}
        }
        return;
    }

    // Check comma separated: e.g. "move_left, direction:left, distance:1.5"
    if (body.find(',') != std::string::npos) {
        std::stringstream ss(body);
        std::string segment;
        bool is_first = true;
        while (std::getline(ss, segment, ',')) {
            size_t start = segment.find_first_not_of(" \t");
            if (start == std::string::npos) continue;
            size_t end = segment.find_last_not_of(" \t");
            segment = segment.substr(start, end - start + 1);

            if (is_first) {
                action_name = segment;
                is_first = false;
            } else {
                size_t col = segment.find(':');
                if (col != std::string::npos) {
                    std::string k = segment.substr(0, col);
                    std::string v = segment.substr(col + 1);
                    size_t ks = k.find_first_not_of(" \t"), ke = k.find_last_not_of(" \t");
                    if (ks != std::string::npos) k = k.substr(ks, ke - ks + 1);
                    size_t vs = v.find_first_not_of(" \t"), ve = v.find_last_not_of(" \t");
                    if (vs != std::string::npos) v = v.substr(vs, ve - vs + 1);

                    if (k == "direction" || k == "dir") {
                        direction = v;
                    } else if (k == "distance" || k == "dist") {
                        try { distance = std::stof(v); } catch (...) {}
                    }
                }
            }
        }
        return;
    }

    // Check colon separated: e.g. "move_left:left:1.5"
    if (body.find(':') != std::string::npos) {
        std::stringstream ss(body);
        std::string part;
        if (std::getline(ss, part, ':')) action_name = part;
        if (std::getline(ss, part, ':')) direction = part;
        if (std::getline(ss, part, ':')) {
            try { distance = std::stof(part); } catch (...) {}
        }
        return;
    }

    action_name = body;
}


StreamingSentenceChunker::StreamingSentenceChunker(SentenceChunkerCallbacks callbacks)
    : callbacks_(std::move(callbacks)) {}

void StreamingSentenceChunker::Reset() {
    buffer_.clear();
    history_for_repetition_.clear();
    is_first_sentence_ = true;
    in_tool_call_ = false;
    has_dispatched_tool_ = false;
    sentences_emitted_ = 0;
    total_bytes_emitted_ = 0;
}

/**
 * @brief 核心流式拦截函数：重写 std::streambuf 的 xsputn
 * 
 * 当上游 LLM 引擎以流式（Streaming）形式吐出 token 时，通过重定向的 std::ostream 实时流入此函数。
 * 承担四大核心职责：
 * 1. 打断感知（Barge-in Abort）：检测用户是否已打断，若打断则返回 0 中止上游 LLM 生成。
 * 2. 幻觉死循环检测（N-Gram Repetition）：防范端侧小模型陷入重复词循环。
 * 3. 工具调用拦截（Tool Call Interception）：精准剥离 <|tool_call|> 协议标签，提取 JSON 并派发，避免 TTS 播报技术标签。
 * 4. 动态阈值断句（Dynamic Chunking）：首句极小阈值压降首字延迟（TTFT），后续句子增大阈值防范语音碎片化。
 */
std::streamsize StreamingSentenceChunker::xsputn(const char* s, std::streamsize n) {
    if (!s || n <= 0) return 0;

    // 1. 检查外部打断标志：若用户已插话，立即熔断上游大模型生成流
    if (callbacks_.is_aborted && callbacks_.is_aborted()) {
        return 0; // 返回 0 触发流写入失败，通知 LLM 提前终止
    }

    std::string_view token(s, static_cast<size_t>(n));
    total_bytes_emitted_ += token.size();

    // 2. 检查 N-gram 重复死循环退化
    if (DetectRepetition(token)) {
        if (callbacks_.on_repetition_detected) {
            callbacks_.on_repetition_detected();
        }
        return 0; // 陷入无限复读，强制中止生成
    }

    buffer_.append(s, static_cast<size_t>(n));

    // 3. 工具调用协议检测与拦截：仅当 buffer_ 中包含 '<' 候选字符时才执行搜索
    if (!in_tool_call_) {
        if (buffer_.find('<') != std::string::npos) {
            size_t open_pos = buffer_.find("<|tool_call|>");
            if (open_pos == std::string::npos) {
                open_pos = buffer_.find("<tool_call>");
            }
            if (open_pos != std::string::npos) {
                // 若标签前存在自然语音片段，优先将前缀送给 TTS 播报！
                if (open_pos > 0) {
                    std::string prefix_text = buffer_.substr(0, open_pos);
                    if (callbacks_.on_sentence_ready) {
                        callbacks_.on_sentence_ready(prefix_text);
                        sentences_emitted_++;
                    }
                    buffer_ = buffer_.substr(open_pos);
                }
                in_tool_call_ = true;
            }
        }
    }

    if (in_tool_call_) {
        size_t close_pos = buffer_.find("<|/tool_call|>");
        size_t close_tag_len = 14;
        if (close_pos == std::string::npos) {
            close_pos = buffer_.find("</tool_call>");
            close_tag_len = 12;
        }
        if (close_pos != std::string::npos) {
            // 工具调用闭合标签完整到达，解析其内部 JSON 载荷
            std::string raw_tool_block = buffer_.substr(0, close_pos + close_tag_len);
            std::string json_body = ExtractToolJson(raw_tool_block);
            if (callbacks_.on_tool_call && !json_body.empty()) {
                callbacks_.on_tool_call(json_body);
                has_dispatched_tool_ = true;
            }
            // 从语音播报缓冲区中彻底抹除工具调用协议块，绝不送往 TTS 朗读
            buffer_.erase(0, close_pos + close_tag_len);
            in_tool_call_ = false;
        }
        return n;
    }

    // 4. 多模态动作/表情标签流式拦截与剥离 ([ACTION:xxx], (微笑), <action .../> 等)
    ExtractAndDispatchActionTags();

    // 检查缓冲区尾部是否正在接收未完成的动作标签
    size_t incomplete_pos = FindIncompleteActionTagStart(buffer_);

    size_t min_chunk_bytes = is_first_sentence_ ? FIRST_CHUNK_MIN_BYTES : SUBSEQUENT_CHUNK_MIN_BYTES;

    if (incomplete_pos != std::string::npos) {
        // 动作标签尚未闭合，仅对标签前的前缀文本进行断句判断
        if (incomplete_pos > 0) {
            std::string prefix = buffer_.substr(0, incomplete_pos);
            if (prefix.size() >= min_chunk_bytes && CheckPunctuation(prefix)) {
                size_t start_idx = prefix.find_first_not_of(" \t\r\n");
                if (start_idx != std::string::npos && start_idx > 0) {
                    prefix = prefix.substr(start_idx);
                }
                if (!prefix.empty() && callbacks_.on_sentence_ready) {
                    callbacks_.on_sentence_ready(prefix);
                    sentences_emitted_++;
                }
                buffer_.erase(0, incomplete_pos);
                is_first_sentence_ = false;
            }
        }
    } else {
        if (buffer_.size() >= min_chunk_bytes && CheckPunctuation(token)) {
            size_t start_idx = buffer_.find_first_not_of(" \t\r\n");
            if (start_idx != std::string::npos && start_idx > 0) {
                buffer_.erase(0, start_idx);
            }
            if (!buffer_.empty()) {
                if (callbacks_.on_sentence_ready) {
                    callbacks_.on_sentence_ready(buffer_);
                    sentences_emitted_++;
                }
                buffer_.clear();
                is_first_sentence_ = false;
            }
        }
    }
    return n;
}

/**
 * @brief 单字符溢出保底（重写 std::streambuf::overflow）
 */
int StreamingSentenceChunker::overflow(int c) {
    if (c != EOF) {
        char ch = static_cast<char>(c);
        xsputn(&ch, 1);
    }
    return c;
}

/**
 * @brief LLM 推理完毕时将缓冲区中残留的最后半句冲刷推送给 TTS
 */
void StreamingSentenceChunker::Flush() {
    if (callbacks_.is_aborted && callbacks_.is_aborted()) {
        buffer_.clear();
        return;
    }

    // 若流结束时仍处于工具调用状态，尝试容错提取并派发
    if (in_tool_call_) {
        std::string json_body = ExtractToolJson(buffer_);
        if (callbacks_.on_tool_call && !json_body.empty()) {
            callbacks_.on_tool_call(json_body);
            has_dispatched_tool_ = true;
        }
        buffer_.clear();
        in_tool_call_ = false;
        return;
    }
    // 提取并派发残留的动作标签
    ExtractAndDispatchActionTags();

    // 去除前导和末尾空字符
    size_t non_space_start = buffer_.find_first_not_of(" \t\r\n");
    if (non_space_start == std::string::npos) {
        buffer_.clear();
        return;
    }
    size_t non_space_end = buffer_.find_last_not_of(" \t\r\n");
    buffer_ = buffer_.substr(non_space_start, non_space_end - non_space_start + 1);

    // 若非工具调用状态且缓冲区残留文本，无条件发送尾句
    if (!buffer_.empty()) {
        if (callbacks_.on_sentence_ready) {
            callbacks_.on_sentence_ready(buffer_);
            sentences_emitted_++;
        }
        buffer_.clear();
    }
}
/**
 * @brief 校验新生成的 token 是否包含中英文自然停顿标点符号
 */
bool StreamingSentenceChunker::CheckPunctuation(std::string_view token) const {
    if (token.empty()) return false;

    // 快速前置剪枝：绝大多数中文与英文字符不含候选标点字节
    bool has_candidate = false;
    for (unsigned char c : token) {
        if (c == ',' || c == '.' || c == '!' || c == '?' || c == ';' || c == ':' || c == '\n' ||
            c == 0xef || c == 0xe3) {
            has_candidate = true;
            break;
        }
    }
    if (!has_candidate) return false;

    static const std::string_view puncts[] = {
        "，", "。", "！", "？", "；", "：", "、",
        ",", ".", "!", "?", ";", ":", "\n"
    };
    for (const auto& pt : puncts) {
        if (token.find(pt) != std::string::npos) {
            return true;
        }
    }
    return false;
}

/**
 * @brief 滑动窗口检测文本生成是否陷入自循环退化
 * 
 * 机制：维护最近 256 字节的历史输出，如果尾部 REPETITION_TRIGGER_BYTES 长度的子串
 * 与紧挨着其前面的子串完全一致，则判定为发生复读退化。
 */
bool StreamingSentenceChunker::DetectRepetition(std::string_view new_text) {
    history_for_repetition_.append(new_text.data(), new_text.size());
    if (history_for_repetition_.size() > 256) {
        history_for_repetition_.erase(0, history_for_repetition_.size() - 256);
    }

    const size_t sz = history_for_repetition_.size();
    constexpr size_t len = REPETITION_TRIGGER_BYTES;
    if (sz >= len * 2) {
        const char* data = history_for_repetition_.data();
        if (std::memcmp(data + sz - len, data + sz - len * 2, len) == 0) {
            return true;
        }
    }
    return false;
}

/**
 * @brief 提取 <|tool_call|> 与 <|/tool_call|> 中间的 JSON 结构体字符串
 */
std::string StreamingSentenceChunker::ExtractToolJson(const std::string& raw) {
    size_t start = raw.find("<|tool_call|>");
    size_t tag_len = 13;
    if (start == std::string::npos) {
        start = raw.find("<tool_call>");
        tag_len = 11;
    }

    if (start != std::string::npos) {
        start += tag_len;
        size_t end = raw.find("<|/tool_call|>", start);
        if (end == std::string::npos) {
            end = raw.find("</tool_call>", start);
        }
        if (end == std::string::npos) {
            return raw.substr(start);
        }
        return raw.substr(start, end - start);
    }

    // 容错：查找 raw 中的 JSON 结构体 {...}
    size_t brace_open = raw.find('{');
    size_t brace_close = raw.rfind('}');
    if (brace_open != std::string::npos && brace_close != std::string::npos && brace_close > brace_open) {
        std::string candidate = raw.substr(brace_open, brace_close - brace_open + 1);
        if (candidate.find("\"action\"") != std::string::npos) {
            return candidate;
        }
    }

    return "";
}

bool StreamingSentenceChunker::TryParseActionTag(
    const std::string& text,
    size_t start_pos,
    size_t& tag_len,
    std::string& action_name,
    std::string& direction,
    float& distance,
    std::string& raw_tag
) {
    if (start_pos >= text.size()) return false;

    auto iequals_prefix = [](const std::string& s, size_t pos, const std::string& prefix) -> bool {
        if (pos + prefix.size() > s.size()) return false;
        for (size_t i = 0; i < prefix.size(); ++i) {
            char c1 = std::tolower(static_cast<unsigned char>(s[pos + i]));
            char c2 = std::tolower(static_cast<unsigned char>(prefix[i]));
            if (c1 != c2) return false;
        }
        return true;
    };

    // Case 1: '[' ... ']'
    if (text[start_pos] == '[') {
        size_t close_pos = text.find(']', start_pos);
        if (close_pos == std::string::npos) return false;

        std::string inner = text.substr(start_pos + 1, close_pos - start_pos - 1);
        size_t s = inner.find_first_not_of(" \t\r\n");
        if (s == std::string::npos) return false;
        size_t e = inner.find_last_not_of(" \t\r\n");
        inner = inner.substr(s, e - s + 1);

        bool is_action = false;
        std::string body;
        static const std::vector<std::string> kPrefixes = {
            "ACTION:", "action:", "Action:",
            "MOTION:", "motion:", "Motion:",
            "EMOTION:", "emotion:", "Emotion:",
            "EXPRESSION:", "expression:", "Expression:"
        };

        for (const auto& p : kPrefixes) {
            if (inner.size() >= p.size() && iequals_prefix(inner, 0, p)) {
                is_action = true;
                body = inner.substr(p.size());
                size_t bs = body.find_first_not_of(" \t");
                if (bs != std::string::npos) {
                    body = body.substr(bs);
                }
                break;
            }
        }

        if (!is_action) {
            std::string lower_inner = inner;
            std::transform(lower_inner.begin(), lower_inner.end(), lower_inner.begin(), [](unsigned char c) {
                return std::tolower(c);
            });
            if (kKnownEnglishActions.find(lower_inner) != kKnownEnglishActions.end()) {
                is_action = true;
                body = lower_inner;
            } else {
                auto it = kChineseActionMap.find(inner);
                if (it != kChineseActionMap.end()) {
                    is_action = true;
                    body = it->second;
                }
            }
        }

        if (is_action && !body.empty()) {
            tag_len = close_pos - start_pos + 1;
            raw_tag = text.substr(start_pos, tag_len);
            ParseActionDetails(body, action_name, direction, distance);
            if (action_name.empty()) action_name = body;
            auto it = kChineseActionMap.find(action_name);
            if (it != kChineseActionMap.end()) {
                action_name = it->second;
            }
            return true;
        }
        return false;
    }

    // Case 2: Full-width Chinese parens '（' and '）'
    static const std::string kFullWidthOpen = "（";
    static const std::string kFullWidthClose = "）";
    if (text.compare(start_pos, kFullWidthOpen.size(), kFullWidthOpen) == 0) {
        size_t content_start = start_pos + kFullWidthOpen.size();
        size_t close_pos = text.find(kFullWidthClose, content_start);
        if (close_pos != std::string::npos) {
            std::string inner = text.substr(content_start, close_pos - content_start);
            auto it = kChineseActionMap.find(inner);
            if (it != kChineseActionMap.end()) {
                tag_len = (close_pos + kFullWidthClose.size()) - start_pos;
                raw_tag = text.substr(start_pos, tag_len);
                action_name = it->second;
                direction = "";
                distance = 0.0f;
                return true;
            }
        }
        return false;
    }

    // Case 3: Half-width parens '(' ... ')'
    if (text[start_pos] == '(') {
        size_t close_pos = text.find(')', start_pos);
        if (close_pos != std::string::npos) {
            std::string inner = text.substr(start_pos + 1, close_pos - start_pos - 1);
            auto it = kChineseActionMap.find(inner);
            if (it != kChineseActionMap.end()) {
                tag_len = close_pos - start_pos + 1;
                raw_tag = text.substr(start_pos, tag_len);
                action_name = it->second;
                direction = "";
                distance = 0.0f;
                return true;
            }
            std::string lower_inner = inner;
            std::transform(lower_inner.begin(), lower_inner.end(), lower_inner.begin(), [](unsigned char c) {
                return std::tolower(c);
            });
            if (kKnownEnglishActions.find(lower_inner) != kKnownEnglishActions.end()) {
                tag_len = close_pos - start_pos + 1;
                raw_tag = text.substr(start_pos, tag_len);
                action_name = lower_inner;
                direction = "";
                distance = 0.0f;
                return true;
            }
        }
        return false;
    }

    // Case 4: Asterisks '*' ... '*'
    if (text[start_pos] == '*') {
        size_t close_pos = text.find('*', start_pos + 1);
        if (close_pos != std::string::npos && close_pos > start_pos + 1) {
            std::string inner = text.substr(start_pos + 1, close_pos - start_pos - 1);
            auto it = kChineseActionMap.find(inner);
            if (it != kChineseActionMap.end()) {
                tag_len = close_pos - start_pos + 1;
                raw_tag = text.substr(start_pos, tag_len);
                action_name = it->second;
                direction = "";
                distance = 0.0f;
                return true;
            }
            std::string lower_inner = inner;
            std::transform(lower_inner.begin(), lower_inner.end(), lower_inner.begin(), [](unsigned char c) {
                return std::tolower(c);
            });
            if (kKnownEnglishActions.find(lower_inner) != kKnownEnglishActions.end()) {
                tag_len = close_pos - start_pos + 1;
                raw_tag = text.substr(start_pos, tag_len);
                action_name = lower_inner;
                direction = "";
                distance = 0.0f;
                return true;
            }
        }
        return false;
    }

    // Case 5: XML tag <action name="..."/>
    if (text.compare(start_pos, 7, "<action") == 0) {
        size_t close_pos = text.find('>', start_pos);
        if (close_pos != std::string::npos) {
            std::string tag_content = text.substr(start_pos, close_pos - start_pos + 1);
            auto extract_attr = [](const std::string& str, const std::string& attr) -> std::string {
                size_t p = str.find(attr + "=\"");
                if (p == std::string::npos) return "";
                p += attr.size() + 2;
                size_t end = str.find('"', p);
                if (end != std::string::npos) return str.substr(p, end - p);
                return "";
            };
            action_name = extract_attr(tag_content, "name");
            if (action_name.empty()) action_name = extract_attr(tag_content, "action");
            direction = extract_attr(tag_content, "direction");
            std::string d_str = extract_attr(tag_content, "distance");
            if (!d_str.empty()) {
                try { distance = std::stof(d_str); } catch (...) {}
            }
            if (!action_name.empty()) {
                tag_len = close_pos - start_pos + 1;
                raw_tag = tag_content;
                return true;
            }
        }
        return false;
    }

    return false;
}

bool StreamingSentenceChunker::IsPotentialActionTagStart(const std::string& text, size_t start_pos) {
    if (start_pos >= text.size()) return false;

    auto iequals_prefix = [](const std::string& s, size_t pos, const std::string& prefix) -> bool {
        size_t check_len = std::min(s.size() - pos, prefix.size());
        for (size_t i = 0; i < check_len; ++i) {
            char c1 = std::tolower(static_cast<unsigned char>(s[pos + i]));
            char c2 = std::tolower(static_cast<unsigned char>(prefix[i]));
            if (c1 != c2) return false;
        }
        return true;
    };

    if (text[start_pos] == '[') {
        size_t close_pos = text.find(']', start_pos);
        if (close_pos != std::string::npos) return false; // Already closed
        static const std::vector<std::string> kPrefixes = {
            "ACTION", "MOTION", "EMOTION", "EXPRESSION"
        };
        for (const auto& p : kPrefixes) {
            if (iequals_prefix(text, start_pos + 1, p)) {
                return true;
            }
        }
        if (start_pos + 1 == text.size()) return true;
        return false;
    }

    if (text.compare(start_pos, 7, "<action") == 0) {
        if (text.find('>', start_pos) == std::string::npos) return true;
    }

    return false;
}

size_t StreamingSentenceChunker::FindIncompleteActionTagStart(const std::string& text) {
    for (size_t i = 0; i < text.size(); ++i) {
        if (IsPotentialActionTagStart(text, i)) {
            return i;
        }
    }
    return std::string::npos;
}

void StreamingSentenceChunker::ExtractAndDispatchActionTags() {
    size_t i = 0;
    while (i < buffer_.size()) {
        size_t tag_len = 0;
        std::string action_name;
        std::string direction;
        float distance = 0.0f;
        std::string raw_tag;

        if (TryParseActionTag(buffer_, i, tag_len, action_name, direction, distance, raw_tag)) {
            if (callbacks_.on_action) {
                callbacks_.on_action(action_name, raw_tag);
            }
            if (callbacks_.on_action_command) {
                callbacks_.on_action_command(action_name, direction, distance);
            }
            buffer_.erase(i, tag_len);
            if (i == 0) {
                size_t non_sp = buffer_.find_first_not_of(" \t");
                if (non_sp != std::string::npos && non_sp > 0) {
                    buffer_.erase(0, non_sp);
                }
            }
            continue;
        }
        i++;
    }
}


} // namespace audio_agent
