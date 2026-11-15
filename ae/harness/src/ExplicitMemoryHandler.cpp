#include "ExplicitMemoryHandler.hpp"

#include <string_view>
#include <algorithm>

namespace avatar_harness {

ExplicitMemoryHandler::ExplicitMemoryHandler(std::shared_ptr<MemoryStore> store)
    : store_(std::move(store)) {}

static bool EndsWith(const std::string& str, std::string_view suffix) {
    if (str.size() < suffix.size()) return false;
    return str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
}

static bool StartsWith(const std::string& str, std::string_view prefix) {
    if (str.size() < prefix.size()) return false;
    return str.compare(0, prefix.size(), prefix) == 0;
}

static std::string StripPunctuation(const std::string& str) {
    std::string out = str;
    bool changed = true;
    while (changed && !out.empty()) {
        changed = false;
        if (out.back() == '!' || out.back() == '?' || out.back() == ' ' || out.back() == '\t') {
            out.pop_back();
            changed = true;
        } else if (EndsWith(out, "。")) {
            out.erase(out.size() - std::string("。").size());
            changed = true;
        } else if (EndsWith(out, "！")) {
            out.erase(out.size() - std::string("！").size());
            changed = true;
        } else if (EndsWith(out, "？")) {
            out.erase(out.size() - std::string("？").size());
            changed = true;
        }
    }
    return out;
}

bool ExplicitMemoryHandler::TryHandle(const std::string& query, MemoryCommandResult& result) {
    if (query.empty() || !store_) return false;

    std::string q = StripPunctuation(query);

    // 1. 清空所有记忆
    if (q == "清除所有记忆" || q == "清空记忆" || q == "清除记忆" || q == "忘掉所有记忆" || q == "把记忆都忘了") {
        store_->ClearFacts();
        store_->DeleteProfile("identity", "");
        store_->DeleteProfile("preference", "");
        store_->DeleteProfile("habit", "");
        store_->DeleteProfile("work", "");
        store_->Save();

        result.handled = true;
        result.action = "clear";
        result.feedback_speech = "好的，所有记忆已为您彻底清空。";
        return true;
    }

    // 2. 忘掉特定记忆
    // 匹配："忘掉关于xxx的记忆"、"忘掉xxx"、"忘了xxx"
    std::string forget_target;
    if (q.find("忘掉关于") == 0 && q.find("的记忆") != std::string::npos) {
        size_t start = std::string("忘掉关于").size();
        size_t end = q.find("的记忆");
        if (end > start) {
            forget_target = q.substr(start, end - start);
        }
    } else if (q.find("忘掉") == 0) {
        forget_target = q.substr(std::string("忘掉").size());
    } else if (q.find("忘了") == 0) {
        forget_target = q.substr(std::string("忘了").size());
    }

    if (!forget_target.empty()) {
        bool f_removed = store_->RemoveFact(forget_target);
        bool p_removed = false;
        for (const auto& p : store_->GetAllProfiles()) {
            if (p.value.find(forget_target) != std::string::npos || p.key.find(forget_target) != std::string::npos) {
                store_->DeleteProfile(p.category, p.key);
                p_removed = true;
            }
        }
        store_->Save();

        result.handled = true;
        result.action = "delete";
        result.value = forget_target;
        if (f_removed || p_removed) {
            result.feedback_speech = "好的，已为您忘掉关于" + forget_target + "的记忆。";
        } else {
            result.feedback_speech = "我查了一下，之前并没有记过关于" + forget_target + "的内容呢。";
        }
        return true;
    }

    // 3. 记住/备忘指令前缀
    std::string content;
    bool is_memo = false;
    if (q.find("帮我记一下") == 0) {
        content = q.substr(std::string("帮我记一下").size());
        is_memo = true;
    } else if (q.find("记一下") == 0) {
        content = q.substr(std::string("记一下").size());
        is_memo = true;
    } else if (q.find("记住") == 0) {
        content = q.substr(std::string("记住").size());
    }

    if (content.empty()) return false;

    // 清理可能的前置逗号或空格
    while (!content.empty()) {
        if (content.front() == ',' || content.front() == ' ') {
            content.erase(0, 1);
        } else if (StartsWith(content, "，")) {
            content.erase(0, std::string("，").size());
        } else {
            break;
        }
    }
    if (content.empty()) return false;

    // 3.1 名字/身份
    if (content.find("我叫") == 0) {
        std::string name = content.substr(std::string("我叫").size());
        store_->SetProfile("identity", "name", name);
        store_->AddFact("用户姓名：" + name);
        store_->Save();

        result.handled = true;
        result.action = "add_profile";
        result.category = "identity";
        result.key = "name";
        result.value = name;
        result.feedback_speech = "好的，我记住了，您叫" + name + "。";
        return true;
    }

    if (content.find("我的名字是") == 0) {
        std::string name = content.substr(std::string("我的名字是").size());
        store_->SetProfile("identity", "name", name);
        store_->AddFact("用户姓名：" + name);
        store_->Save();

        result.handled = true;
        result.action = "add_profile";
        result.category = "identity";
        result.key = "name";
        result.value = name;
        result.feedback_speech = "好的，已为您记下，您的名字是" + name + "。";
        return true;
    }

    // 3.2 喜好/偏好
    if (content.find("我喜欢喝") == 0 || content.find("我爱喝") == 0) {
        size_t offset = content.find("我喜欢喝") == 0 ? std::string("我喜欢喝").size() : std::string("我爱喝").size();
        std::string drink = content.substr(offset);
        store_->SetProfile("preference", "drink", drink);
        store_->AddFact("用户喜欢喝：" + drink);
        store_->Save();

        result.handled = true;
        result.action = "add_profile";
        result.category = "preference";
        result.key = "drink";
        result.value = drink;
        result.feedback_speech = "好的，我记下了，您喜欢喝" + drink + "。";
        return true;
    }

    if (content.find("我喜欢吃") == 0 || content.find("我爱吃") == 0) {
        size_t offset = content.find("我喜欢吃") == 0 ? std::string("我喜欢吃").size() : std::string("我爱吃").size();
        std::string food = content.substr(offset);
        store_->SetProfile("preference", "food", food);
        store_->AddFact("用户喜欢吃：" + food);
        store_->Save();

        result.handled = true;
        result.action = "add_profile";
        result.category = "preference";
        result.key = "food";
        result.value = food;
        result.feedback_speech = "好的，已记下，您喜欢吃" + food + "。";
        return true;
    }

    if (content.find("我喜欢") == 0) {
        std::string pref = content.substr(std::string("我喜欢").size());
        store_->SetProfile("preference", "general", pref);
        store_->AddFact("用户偏好：" + pref);
        store_->Save();

        result.handled = true;
        result.action = "add_profile";
        result.category = "preference";
        result.key = "general";
        result.value = pref;
        result.feedback_speech = "好的，我记住了，您喜欢" + pref + "。";
        return true;
    }

    // 3.3 居住/地址
    if (content.find("我住在") == 0 || content.find("我家在") == 0) {
        size_t offset = content.find("我住在") == 0 ? std::string("我住在").size() : std::string("我家在").size();
        std::string loc = content.substr(offset);
        store_->SetProfile("identity", "location", loc);
        store_->AddFact("用户居住地：" + loc);
        store_->Save();

        result.handled = true;
        result.action = "add_profile";
        result.category = "identity";
        result.key = "location";
        result.value = loc;
        result.feedback_speech = "好的，记下了，您住在" + loc + "。";
        return true;
    }

    // 3.4 备忘事件 vs 通用长期事实
    if (is_memo) {
        store_->AddEpisode(content, {"memo"});
        store_->Save();

        result.handled = true;
        result.action = "add_episode";
        result.value = content;
        result.feedback_speech = "好的，已为您记录这条备忘：" + content + "。";
        return true;
    }

    // 通用事实
    store_->AddFact(content);
    store_->Save();

    result.handled = true;
    result.action = "add_fact";
    result.value = content;
    result.feedback_speech = "好的，已经帮您记下了：" + content + "。";
    return true;
}

} // namespace avatar_harness
