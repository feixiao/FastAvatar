#pragma once

#include <string>
#include <functional>

namespace avatar_harness {

/**
 * @brief 抽象 HTTP / SSE 客户端接口 (由平台网络库如 OkHttp/libcurl/URLSession 注入)
 */
class IHttpClient {
public:
    virtual ~IHttpClient() = default;

    /**
     * @brief 同步/异步 POST 请求
     */
    virtual bool Post(
        const std::string& url,
        const std::string& headers_json,
        const std::string& body,
        std::string* response_out
    ) = 0;

    /**
     * @brief Server-Sent Events (SSE) 流式传输接口
     */
    virtual bool StreamSSE(
        const std::string& url,
        const std::string& headers_json,
        const std::string& body,
        std::function<void(const std::string& token)> on_token,
        std::function<void()> on_done,
        std::function<void(const std::string& error)> on_error
    ) = 0;

    /**
     * @brief 中断正在进行的流式传输 (用于 Barge-in 瞬时打断云端请求)
     */
    virtual void AbortStream() {}
};

} // namespace avatar_harness
