#pragma once

#include "MemoryStore.hpp"
#include <string>
#include <memory>

namespace avatar_harness {

/**
 * @brief 显式口语记忆指令执行结果
 */
struct MemoryCommandResult {
    bool handled{false};
    std::string action;           ///< add_profile, add_fact, add_episode, delete, clear
    std::string category;         ///< 命中分类
    std::string key;              ///< 命中键
    std::string value;            ///< 命中值
    std::string feedback_speech;  ///< 即时口语合成安抚语 (直接送 TTS)
};

/**
 * @brief 显式口头记忆指令拦截器 (ExplicitMemoryHandler)
 * 
 * 作用：拦截用户口语明确发出的记忆指令（"记住我叫小明"、"忘掉关于咖啡的记忆"、"记一下明天开会"），
 * 瞬间完成结构化入库与确认语音播报，耗时 < 1ms。
 */
class ExplicitMemoryHandler {
public:
    explicit ExplicitMemoryHandler(std::shared_ptr<MemoryStore> store);
    ~ExplicitMemoryHandler() = default;

    /**
     * @brief 尝试拦截口语记忆指令
     * @param query 用户输入口语句子
     * @param result 输出处理结果结构体
     * @return true 若命中显式记忆指令并已处理
     */
    bool TryHandle(const std::string& query, MemoryCommandResult& result);

private:
    std::shared_ptr<MemoryStore> store_;
};

} // namespace avatar_harness
