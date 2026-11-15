#pragma once

#include "IHttpClient.hpp"
#include <vector>
#include <atomic>
#include <thread>
#include <chrono>
#include <mutex>

namespace avatar_harness {

/**
 * @brief 单元测试与离线仿真用 Mock HTTP 客户端
 */
class MockHttpClient : public IHttpClient {
public:
    MockHttpClient() = default;
    ~MockHttpClient() override = default;

    void SetMockTokens(std::vector<std::string> tokens) {
        std::lock_guard<std::mutex> lock(mtx_);
        mock_tokens_ = std::move(tokens);
    }

    void SetTokenDelayMs(int ms) {
        delay_ms_ = ms;
    }

    const std::string& GetLastUrl() const { return last_url_; }
    const std::string& GetLastBody() const { return last_body_; }

    bool Post(
        const std::string& url,
        const std::string& headers_json,
        const std::string& body,
        std::string* response_out
    ) override {
        std::lock_guard<std::mutex> lock(mtx_);
        last_url_ = url;
        last_body_ = body;
        if (response_out) {
            *response_out = R"({"status":"ok"})";
        }
        return true;
    }

    bool StreamSSE(
        const std::string& url,
        const std::string& headers_json,
        const std::string& body,
        std::function<void(const std::string& token)> on_token,
        std::function<void()> on_done,
        std::function<void(const std::string& error)> on_error
    ) override {
        {
            std::lock_guard<std::mutex> lock(mtx_);
            last_url_ = url;
            last_body_ = body;
            aborted_.store(false);
        }

        std::vector<std::string> tokens;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            tokens = mock_tokens_;
        }

        if (tokens.empty()) {
            tokens = {"您好", "，", "我", "在", "的", "！"};
        }

        for (const auto& token : tokens) {
            if (aborted_.load()) {
                return false;
            }
            if (delay_ms_ > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms_));
            }
            if (on_token) {
                on_token(token);
            }
        }

        if (!aborted_.load() && on_done) {
            on_done();
        }
        return true;
    }

    void AbortStream() override {
        aborted_.store(true);
    }

private:
    mutable std::mutex mtx_;
    std::string last_url_;
    std::string last_body_;
    std::vector<std::string> mock_tokens_;
    std::atomic<bool> aborted_{false};
    int delay_ms_{0};
};

} // namespace avatar_harness
