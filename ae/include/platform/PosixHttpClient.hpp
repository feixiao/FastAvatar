#pragma once

#include "IHttpClient.hpp"
#include <string>
#include <memory>
#include <atomic>
#include <mutex>
#include <vector>

namespace avatar_harness {

struct ParsedUrl {
    std::string schema{"http"};
    std::string host{"127.0.0.1"};
    int port{80};
    std::string path{"/"};
    bool valid{false};
};

/**
 * @brief Native POSIX Socket HTTP / SSE Client Implementation
 * 
 * Complies with avatar_harness::IHttpClient interface with zero external dependencies:
 * - Native POSIX sockets (socket, poll, send, recv)
 * - Server-Sent Events (SSE) streaming with HTTP chunked transfer decoding
 * - Instant Barge-in interruption (thread-safe socket shutdown)
 * - Auto-discovery helpers for local LLMs (LM Studio, Ollama, vLLM)
 */
class PosixHttpClient : public IHttpClient {
public:
    explicit PosixHttpClient(int timeout_ms = 15000);
    ~PosixHttpClient() override;

    /**
     * @brief HTTP POST request (blocking)
     */
    bool Post(
        const std::string& url,
        const std::string& headers_json,
        const std::string& body,
        std::string* response_out
    ) override;

    /**
     * @brief HTTP GET request (blocking)
     */
    bool Get(
        const std::string& url,
        const std::string& headers_json,
        std::string* response_out
    );

    /**
     * @brief Server-Sent Events (SSE) streaming request
     */
    bool StreamSSE(
        const std::string& url,
        const std::string& headers_json,
        const std::string& body,
        std::function<void(const std::string& token)> on_token,
        std::function<void()> on_done,
        std::function<void(const std::string& error)> on_error
    ) override;

    /**
     * @brief Abort any active streaming connection instantly (thread-safe Barge-in)
     */
    void AbortStream() override;

    // URL Parsing and Discovery Utilities
    static ParsedUrl ParseUrl(const std::string& url);
    static bool ProbeEndpoint(const std::string& base_url, int timeout_ms = 1000);
    static std::string DetectLoadedModel(const std::string& base_url, const std::string& preferred_model = "");
    static std::vector<std::string> FetchAllModels(const std::string& base_url, int timeout_ms = 1500);

private:
    int ConnectSocket(const ParsedUrl& parsed, int timeout_ms);
    bool SendAll(int sock, const std::string& data);

    int timeout_ms_{15000};
    std::atomic<bool> aborted_{false};
    std::atomic<int> active_socket_{-1};
    mutable std::mutex mtx_;
};

} // namespace avatar_harness
