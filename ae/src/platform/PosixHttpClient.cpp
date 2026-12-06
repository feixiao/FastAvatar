#include "platform/PosixHttpClient.hpp"

#include <string>
#include <vector>
#include <memory>
#include <atomic>
#include <mutex>

#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <cerrno>
#include <cstring>
#include <sstream>
#include <iostream>
#include <algorithm>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace avatar_harness {

namespace {

std::string Trim(const std::string& str) {
    size_t first = str.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return "";
    size_t last = str.find_last_not_of(" \t\r\n");
    return str.substr(first, last - first + 1);
}

std::string UnescapeJsonString(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '\\' && i + 1 < input.size()) {
            char next = input[++i];
            switch (next) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    if (i + 4 < input.size()) {
                        std::string hex = input.substr(i + 1, 4);
                        i += 4;
                        try {
                            uint32_t cp = std::stoul(hex, nullptr, 16);
                            if (cp <= 0x7F) {
                                out += static_cast<char>(cp);
                            } else if (cp <= 0x7FF) {
                                out += static_cast<char>(0xC0 | ((cp >> 6) & 0x1F));
                                out += static_cast<char>(0x80 | (cp & 0x3F));
                            } else if (cp <= 0xFFFF) {
                                out += static_cast<char>(0xE0 | ((cp >> 12) & 0x0F));
                                out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                                out += static_cast<char>(0x80 | (cp & 0x3F));
                            }
                        } catch (...) {}
                    }
                    break;
                }
                default:
                    out += next;
                    break;
            }
        } else {
            out += input[i];
        }
    }
    return out;
}

std::string ExtractDeltaContent(const std::string& json_line) {
    size_t delta_pos = json_line.find("\"delta\"");
    size_t search_pos = (delta_pos != std::string::npos) ? delta_pos : 0;

    size_t content_pos = json_line.find("\"content\"", search_pos);
    if (content_pos == std::string::npos) {
        return "";
    }

    size_t colon_pos = json_line.find(':', content_pos + 9);
    if (colon_pos == std::string::npos) return "";

    size_t quote_start = json_line.find('"', colon_pos);
    if (quote_start == std::string::npos) return "";

    size_t quote_end = std::string::npos;
    bool escaped = false;
    for (size_t i = quote_start + 1; i < json_line.size(); ++i) {
        if (escaped) {
            escaped = false;
        } else if (json_line[i] == '\\') {
            escaped = true;
        } else if (json_line[i] == '"') {
            quote_end = i;
            break;
        }
    }

    if (quote_end == std::string::npos) return "";
    std::string raw_val = json_line.substr(quote_start + 1, quote_end - quote_start - 1);
    return UnescapeJsonString(raw_val);
}

} // namespace

PosixHttpClient::PosixHttpClient(int timeout_ms)
    : timeout_ms_(timeout_ms) {}

PosixHttpClient::~PosixHttpClient() {
    AbortStream();
}

ParsedUrl PosixHttpClient::ParseUrl(const std::string& url) {
    ParsedUrl parsed;
    std::string rest = url;

    if (rest.rfind("http://", 0) == 0) {
        parsed.schema = "http";
        parsed.port = 80;
        rest = rest.substr(7);
    } else if (rest.rfind("https://", 0) == 0) {
        parsed.schema = "https";
        parsed.port = 443;
        rest = rest.substr(8);
    } else {
        return parsed;
    }

    size_t slash = rest.find('/');
    std::string host_port;
    if (slash != std::string::npos) {
        host_port = rest.substr(0, slash);
        parsed.path = rest.substr(slash);
    } else {
        host_port = rest;
        parsed.path = "/";
    }

    if (host_port.empty()) return parsed;

    if (host_port.front() == '[') {
        size_t close_bracket = host_port.find(']');
        if (close_bracket != std::string::npos) {
            parsed.host = host_port.substr(1, close_bracket - 1);
            if (close_bracket + 1 < host_port.size() && host_port[close_bracket + 1] == ':') {
                try {
                    parsed.port = std::stoi(host_port.substr(close_bracket + 2));
                } catch (...) {}
            }
        }
    } else {
        size_t colon = host_port.find(':');
        if (colon != std::string::npos) {
            parsed.host = host_port.substr(0, colon);
            try {
                parsed.port = std::stoi(host_port.substr(colon + 1));
            } catch (...) {}
        } else {
            parsed.host = host_port;
        }
    }

    parsed.valid = !parsed.host.empty();
    return parsed;
}

int PosixHttpClient::ConnectSocket(const ParsedUrl& parsed, int timeout_ms) {
    if (!parsed.valid) return -1;

    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    std::string port_str = std::to_string(parsed.port);
    if (getaddrinfo(parsed.host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        return -1;
    }

    int sock = -1;
    for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
        sock = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (sock < 0) continue;

#if defined(SO_NOSIGPIPE)
        int set_opt = 1;
        setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &set_opt, sizeof(set_opt));
#endif

        int flags = fcntl(sock, F_GETFL, 0);
        fcntl(sock, F_SETFL, flags | O_NONBLOCK);

        int rc = connect(sock, p->ai_addr, p->ai_addrlen);
        if (rc == 0) {
            fcntl(sock, F_SETFL, flags);
            break;
        }
        if (errno == EINPROGRESS) {
            int remaining = timeout_ms;
            bool connected = false;
            while (remaining > 0 && !aborted_.load(std::memory_order_acquire)) {
                int slice = std::min(remaining, 50);
                struct pollfd pfd{};
                pfd.fd = sock;
                pfd.events = POLLOUT;
                int poll_res = poll(&pfd, 1, slice);
                if (poll_res > 0 && (pfd.revents & (POLLOUT | POLLERR | POLLHUP))) {
                    int err = 0;
                    socklen_t len = sizeof(err);
                    if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0) {
                        fcntl(sock, F_SETFL, flags);
                        connected = true;
                    }
                    break;
                }
                if (poll_res < 0 && errno != EINTR) {
                    break;
                }
                remaining -= slice;
            }
            if (connected) {
                break;
            }
        }

        close(sock);
        sock = -1;
    }

    freeaddrinfo(res);
    return sock;
}

bool PosixHttpClient::SendAll(int sock, const std::string& data) {
    size_t total_sent = 0;
    while (total_sent < data.size()) {
        ssize_t n = send(sock, data.data() + total_sent, data.size() - total_sent, MSG_NOSIGNAL);
        if (n <= 0) return false;
        total_sent += n;
    }
    return true;
}

bool PosixHttpClient::Post(
    const std::string& url,
    const std::string& headers_json,
    const std::string& body,
    std::string* response_out
) {
    ParsedUrl parsed = ParseUrl(url);
    if (!parsed.valid) return false;

    int sock = ConnectSocket(parsed, timeout_ms_);
    if (sock < 0) return false;

    std::ostringstream req;
    req << "POST " << parsed.path << " HTTP/1.1\r\n";
    req << "Host: " << parsed.host << ":" << parsed.port << "\r\n";
    req << "Content-Type: application/json\r\n";
    req << "Content-Length: " << body.size() << "\r\n";
    req << "Connection: close\r\n";

    if (!headers_json.empty() && headers_json.find("Authorization") != std::string::npos) {
        size_t pos = headers_json.find("Bearer");
        if (pos != std::string::npos) {
            size_t end = headers_json.find('"', pos);
            if (end != std::string::npos) {
                req << "Authorization: " << headers_json.substr(pos, end - pos) << "\r\n";
            }
        }
    }

    req << "\r\n";
    req << body;

    if (!SendAll(sock, req.str())) {
        close(sock);
        return false;
    }

    std::string resp;
    char buf[4096];
    while (true) {
        struct pollfd pfd{};
        pfd.fd = sock;
        pfd.events = POLLIN;
        int pr = poll(&pfd, 1, timeout_ms_);
        if (pr <= 0) break;
        ssize_t n = recv(sock, buf, sizeof(buf), 0);
        if (n <= 0) break;
        resp.append(buf, n);
    }
    close(sock);

    size_t header_end = resp.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        header_end = resp.find("\n\n");
        if (header_end == std::string::npos) return false;
        header_end += 2;
    } else {
        header_end += 4;
    }

    std::string status_line = resp.substr(0, resp.find("\r\n"));
    if (status_line.find("200") == std::string::npos && status_line.find("201") == std::string::npos) {
        return false;
    }

    if (response_out) {
        *response_out = resp.substr(header_end);
    }
    return true;
}

bool PosixHttpClient::Get(
    const std::string& url,
    const std::string& headers_json,
    std::string* response_out
) {
    ParsedUrl parsed = ParseUrl(url);
    if (!parsed.valid) return false;

    int sock = ConnectSocket(parsed, timeout_ms_);
    if (sock < 0) return false;

    std::ostringstream req;
    req << "GET " << parsed.path << " HTTP/1.1\r\n";
    req << "Host: " << parsed.host << ":" << parsed.port << "\r\n";
    req << "Accept: application/json\r\n";
    req << "Connection: close\r\n";

    if (!headers_json.empty() && headers_json.find("Authorization") != std::string::npos) {
        size_t pos = headers_json.find("Bearer");
        if (pos != std::string::npos) {
            size_t end = headers_json.find('"', pos);
            if (end != std::string::npos) {
                req << "Authorization: " << headers_json.substr(pos, end - pos) << "\r\n";
            }
        }
    }

    req << "\r\n";

    if (!SendAll(sock, req.str())) {
        close(sock);
        return false;
    }

    std::string resp;
    char buf[4096];
    while (true) {
        struct pollfd pfd{};
        pfd.fd = sock;
        pfd.events = POLLIN;
        int pr = poll(&pfd, 1, timeout_ms_);
        if (pr <= 0) break;
        ssize_t n = recv(sock, buf, sizeof(buf), 0);
        if (n <= 0) break;
        resp.append(buf, n);
    }
    close(sock);

    size_t header_end = resp.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        header_end = resp.find("\n\n");
        if (header_end == std::string::npos) return false;
        header_end += 2;
    } else {
        header_end += 4;
    }

    std::string status_line = resp.substr(0, resp.find("\r\n"));
    if (status_line.find("200") == std::string::npos) {
        return false;
    }

    if (response_out) {
        *response_out = resp.substr(header_end);
    }
    return true;
}

bool PosixHttpClient::StreamSSE(
    const std::string& url,
    const std::string& headers_json,
    const std::string& body,
    std::function<void(const std::string& token)> on_token,
    std::function<void()> on_done,
    std::function<void(const std::string& error)> on_error
) {
    aborted_.store(false, std::memory_order_release);
    ParsedUrl parsed = ParseUrl(url);
    if (!parsed.valid) {
        if (on_error) on_error("Invalid URL: " + url);
        return false;
    }

    int sock = ConnectSocket(parsed, timeout_ms_);
    if (sock < 0) {
        if (on_error) on_error("Connection refused to " + parsed.host + ":" + std::to_string(parsed.port));
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (aborted_.load(std::memory_order_acquire)) {
            close(sock);
            return false;
        }
        active_socket_.store(sock, std::memory_order_release);
    }

    auto close_stream_socket = [&]() {
        int s = -1;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            s = active_socket_.exchange(-1, std::memory_order_acq_rel);
        }
        if (s >= 0) {
            close(s);
        }
    };
    std::ostringstream req;
    req << "POST " << parsed.path << " HTTP/1.1\r\n";
    req << "Host: " << parsed.host << ":" << parsed.port << "\r\n";
    req << "Content-Type: application/json\r\n";
    req << "Accept: text/event-stream\r\n";
    req << "Connection: close\r\n";
    req << "Content-Length: " << body.size() << "\r\n";

    if (!headers_json.empty() && headers_json.find("Authorization") != std::string::npos) {
        size_t pos = headers_json.find("Bearer");
        if (pos != std::string::npos) {
            size_t end = headers_json.find('"', pos);
            if (end != std::string::npos) {
                req << "Authorization: " << headers_json.substr(pos, end - pos) << "\r\n";
            }
        }
    }

    req << "\r\n";
    req << body;

    if (!SendAll(sock, req.str())) {
        close_stream_socket();
        if (on_error && !aborted_.load(std::memory_order_acquire)) {
            on_error("Failed to send request body");
        }
        return false;
    }

    // 1. Read HTTP response headers
    std::string header_buf;
    bool headers_parsed = false;
    bool is_chunked = false;
    std::string stream_buf;
    char buf[4096];

    while (!headers_parsed && !aborted_.load(std::memory_order_acquire)) {
        struct pollfd pfd{};
        pfd.fd = sock;
        pfd.events = POLLIN;
        int pr = poll(&pfd, 1, 100);
        if (pr < 0) break;
        if (pr == 0) continue; // poll timeout, check aborted

        ssize_t n = recv(sock, buf, sizeof(buf), 0);
        if (n <= 0) break;

        header_buf.append(buf, n);
        size_t end_pos = header_buf.find("\r\n\r\n");
        if (end_pos != std::string::npos) {
            stream_buf = header_buf.substr(end_pos + 4);
            header_buf = header_buf.substr(0, end_pos);
            headers_parsed = true;
            break;
        }
    }

    if (!headers_parsed || aborted_.load(std::memory_order_acquire)) {
        close_stream_socket();
        if (on_error && !aborted_.load(std::memory_order_acquire)) {
            on_error("Failed to receive HTTP headers");
        }
        return false;
    }

    // Check status line
    size_t first_line_end = header_buf.find("\r\n");
    std::string status_line = (first_line_end != std::string::npos) ? header_buf.substr(0, first_line_end) : header_buf;
    if (status_line.find("200") == std::string::npos) {
        close_stream_socket();
        if (on_error && !aborted_.load(std::memory_order_acquire)) {
            on_error("HTTP error response: " + status_line);
        }
        return false;
    }

    std::string lower_headers = header_buf;
    std::transform(lower_headers.begin(), lower_headers.end(), lower_headers.begin(), ::tolower);
    if (lower_headers.find("transfer-encoding: chunked") != std::string::npos) {
        is_chunked = true;
    }

    // 2. Stream and decode SSE lines
    bool done_signaled = false;
    std::string chunk_raw_buf;
    std::string sse_line_buf;

    auto process_sse_lines = [&](std::string& text_buffer) {
        size_t line_end = 0;
        while (!aborted_.load(std::memory_order_acquire) &&
               (line_end = text_buffer.find('\n')) != std::string::npos) {
            std::string line = text_buffer.substr(0, line_end);
            text_buffer.erase(0, line_end + 1);

            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }

            line = Trim(line);
            if (line.empty()) continue;

            if (line.rfind("data:", 0) == 0) {
                std::string payload = Trim(line.substr(5));
                if (payload == "[DONE]") {
                    done_signaled = true;
                    if (on_done) on_done();
                    return;
                }

                std::string token = ExtractDeltaContent(payload);
                if (!token.empty() && on_token) {
                    on_token(token);
                }
            }
        }
    };

    auto drain_chunked = [&]() -> bool {
        while (!chunk_raw_buf.empty() && !aborted_.load(std::memory_order_acquire)) {
            size_t rn = chunk_raw_buf.find("\r\n");
            if (rn == std::string::npos) break;

            std::string hex_str = chunk_raw_buf.substr(0, rn);
            size_t semi = hex_str.find(';');
            if (semi != std::string::npos) hex_str = hex_str.substr(0, semi);
            hex_str = Trim(hex_str);

            if (hex_str.empty()) {
                chunk_raw_buf.erase(0, rn + 2);
                continue;
            }

            size_t chunk_len = 0;
            try {
                chunk_len = std::stoul(hex_str, nullptr, 16);
            } catch (...) {
                break;
            }

            if (chunk_len == 0) {
                return true; // Chunked EOF
            }

            size_t data_start = rn + 2;
            if (chunk_raw_buf.size() < data_start + chunk_len + 2) {
                break;
            }

            std::string chunk_data = chunk_raw_buf.substr(data_start, chunk_len);
            chunk_raw_buf.erase(0, data_start + chunk_len + 2);

            sse_line_buf.append(chunk_data);
            process_sse_lines(sse_line_buf);
            if (done_signaled) return true;
        }
        return false;
    };

    // Process any body bytes that arrived in the same packet as HTTP headers
    bool chunked_eof = false;
    if (!stream_buf.empty()) {
        if (!is_chunked) {
            sse_line_buf.append(stream_buf);
            process_sse_lines(sse_line_buf);
        } else {
            chunk_raw_buf.append(stream_buf);
            chunked_eof = drain_chunked();
        }
    }

    while (!aborted_.load(std::memory_order_acquire) && !done_signaled && !chunked_eof) {
        struct pollfd pfd{};
        pfd.fd = sock;
        pfd.events = POLLIN;
        int pr = poll(&pfd, 1, 50);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;

        ssize_t n = recv(sock, buf, sizeof(buf), 0);
        if (n <= 0) break;

        if (!is_chunked) {
            sse_line_buf.append(buf, n);
            process_sse_lines(sse_line_buf);
        } else {
            chunk_raw_buf.append(buf, n);
            chunked_eof = drain_chunked();
        }
    }

    close_stream_socket();

    if (aborted_.load(std::memory_order_acquire)) {
        return false;
    }

    if (!done_signaled) {
        if (!sse_line_buf.empty()) {
            sse_line_buf.push_back('\n');
            process_sse_lines(sse_line_buf);
        }
        if (!done_signaled && on_done) {
            on_done();
        }
    }

    return true;
}

void PosixHttpClient::AbortStream() {
    aborted_.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(mtx_);
    int s = active_socket_.load(std::memory_order_acquire);
    if (s >= 0) {
        // Wake up poll/recv immediately without closing fd out from under StreamSSE owner thread
        shutdown(s, SHUT_RDWR);
    }
}

bool PosixHttpClient::ProbeEndpoint(const std::string& base_url, int timeout_ms) {
    ParsedUrl parsed = ParseUrl(base_url);
    if (!parsed.valid) return false;

    PosixHttpClient client(timeout_ms);
    int sock = client.ConnectSocket(parsed, timeout_ms);
    if (sock >= 0) {
        close(sock);
        return true;
    }
    return false;
}

std::vector<std::string> PosixHttpClient::FetchAllModels(const std::string& base_url, int timeout_ms) {
    std::vector<std::string> models;
    PosixHttpClient client(timeout_ms);
    std::string origin = base_url;
    if (origin.rfind("/v1") != std::string::npos && origin.rfind("/v1") == origin.size() - 3) {
        origin = origin.substr(0, origin.size() - 3);
    }

    std::string resp;
    if (client.Get(base_url + "/models", "", &resp) || client.Get(origin + "/api/v0/models", "", &resp)) {
        size_t pos = 0;
        while ((pos = resp.find("\"id\":", pos)) != std::string::npos) {
            size_t start = resp.find('"', pos + 5);
            if (start == std::string::npos) break;
            size_t end = resp.find('"', start + 1);
            if (end == std::string::npos) break;
            std::string id = resp.substr(start + 1, end - start - 1);
            if (!id.empty() && id.find("embed") == std::string::npos) {
                if (std::find(models.begin(), models.end(), id) == models.end()) {
                    models.push_back(id);
                }
            }
            pos = end + 1;
        }
    }
    return models;
}

std::string PosixHttpClient::DetectLoadedModel(const std::string& base_url, const std::string& preferred_model) {
    PosixHttpClient client(2000);
    std::string origin = base_url;
    if (origin.rfind("/v1") != std::string::npos && origin.rfind("/v1") == origin.size() - 3) {
        origin = origin.substr(0, origin.size() - 3);
    }

    // 1. Check LM Studio /api/v0/models for currently loaded models
    std::vector<std::string> loaded_models;
    std::string lm_resp;
    if (client.Get(origin + "/api/v0/models", "", &lm_resp)) {
        size_t pos = 0;
        while ((pos = lm_resp.find("\"id\":", pos)) != std::string::npos) {
            size_t id_start = lm_resp.find('"', pos + 5);
            if (id_start == std::string::npos) break;
            size_t id_end = lm_resp.find('"', id_start + 1);
            if (id_end == std::string::npos) break;
            std::string id = lm_resp.substr(id_start + 1, id_end - id_start - 1);

            size_t state_pos = lm_resp.find("\"state\":", id_end);
            size_t next_id = lm_resp.find("\"id\":", id_end);
            if (state_pos != std::string::npos && (next_id == std::string::npos || state_pos < next_id)) {
                size_t s_start = lm_resp.find('"', state_pos + 8);
                if (s_start != std::string::npos) {
                    size_t s_end = lm_resp.find('"', s_start + 1);
                    if (s_end != std::string::npos) {
                        std::string state = lm_resp.substr(s_start + 1, s_end - s_start - 1);
                        if (state == "loaded" && id.find("embed") == std::string::npos) {
                            loaded_models.push_back(id);
                        }
                    }
                }
            }
            pos = id_end + 1;
        }
    }

    if (!preferred_model.empty()) {
        for (const auto& m : loaded_models) {
            if (m == preferred_model) return m;
        }
    }

    // Prefer <= 3B models among loaded models
    for (const auto& m : loaded_models) {
        std::string lower = m;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
        if (lower.find("0.5b") != std::string::npos ||
            lower.find("1.5b") != std::string::npos ||
            lower.find("2b") != std::string::npos ||
            lower.find("3b") != std::string::npos) {
            return m;
        }
    }
    if (!loaded_models.empty()) {
        return loaded_models.front();
    }

    // 2. Check Ollama /api/ps for active running models
    std::string ol_resp;
    if (client.Get(origin + "/api/ps", "", &ol_resp)) {
        size_t pos = ol_resp.find("\"name\":");
        if (pos != std::string::npos) {
            size_t start = ol_resp.find('"', pos + 7);
            if (start != std::string::npos) {
                size_t end = ol_resp.find('"', start + 1);
                if (end != std::string::npos) {
                    std::string id = ol_resp.substr(start + 1, end - start - 1);
                    if (!id.empty()) return id;
                }
            }
        }
    }

    // 3. Fallback to /models
    std::vector<std::string> all_models = FetchAllModels(base_url, 2000);
    if (!preferred_model.empty()) {
        for (const auto& m : all_models) {
            if (m == preferred_model) return m;
        }
    }

    // Prefer <= 3B models if available
    for (const auto& m : all_models) {
        std::string lower = m;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
        if (lower.find("0.5b") != std::string::npos ||
            lower.find("1.5b") != std::string::npos ||
            lower.find("3b") != std::string::npos) {
            return m;
        }
    }

    if (!all_models.empty()) {
        return all_models.front();
    }

    return preferred_model.empty() ? "qwen2.5-1.5b-instruct" : preferred_model;
}

} // namespace avatar_harness
