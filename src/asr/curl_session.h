#pragma once

#include <curl/curl.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace fcitx::dictation {

/// Thread-safe one-time curl_global_init(CURL_GLOBAL_DEFAULT).
void ensureCurlGlobalInit();

struct CurlDeleter {
    void operator()(CURL *handle) const noexcept;
};

using UniqueCurl = std::unique_ptr<CURL, CurlDeleter>;
UniqueCurl makeCurlEasy();

struct CurlMultiDeleter {
    void operator()(CURLM *handle) const noexcept;
};

using UniqueCurlMulti = std::unique_ptr<CURLM, CurlMultiDeleter>;
UniqueCurlMulti makeCurlMulti();

/// Move-only RAII wrapper for curl_slist HTTP headers.
class CurlHeaderList {
public:
    CurlHeaderList() noexcept = default;
    ~CurlHeaderList() noexcept;

    CurlHeaderList(const CurlHeaderList &) = delete;
    CurlHeaderList &operator=(const CurlHeaderList &) = delete;
    CurlHeaderList(CurlHeaderList &&other) noexcept;
    CurlHeaderList &operator=(CurlHeaderList &&other) noexcept;

    void append(std::string_view header);
    /// Appends "Name;" so libcurl sends the header with an empty value rather
    /// than stripping it.
    void appendEmpty(std::string_view name);
    curl_slist *get() const noexcept { return head_; }

private:
    curl_slist *head_ = nullptr;
};

struct CurlCommonConfig {
    long connectTimeoutMs = 5000;
    long transferTimeoutMs = 0;
    std::string proxyUrl;
    std::string noProxy;
    bool tcpNoDelay = false;
    bool http1Only = false;
};

/// Always sets CURLOPT_NOSIGNAL = 1L, timeouts, and optional proxy/noproxy,
/// TCP_NODELAY, and HTTP/1.1 forcing.
void applyCurlCommonConfig(CURL *curl, const CurlCommonConfig &config);

struct CurlStopContext {
    std::stop_token stopToken;
    std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::time_point::max();
};

/// Installs an xferinfo callback so curl_easy_perform() aborts promptly when
/// stopToken is requested or deadline expires.
void applyCurlStopToken(CURL *curl, CurlStopContext &ctx);

/// URL-encodes value using libcurl's curl_easy_escape with RAII cleanup.
std::string curlUrlEncode(CURL *curl, std::string_view value);

struct HttpPostResult {
    long statusCode = 0;
    std::string body;
};

/// Reusable HTTP POST client keeping a persistent CURL handle for keep-alive.
class CurlHttpClient {
public:
    CurlHttpClient() noexcept = default;

    bool post(std::string_view url, std::span<const uint8_t> body,
              const CurlHeaderList &headers, const CurlCommonConfig &config,
              std::stop_token st, HttpPostResult &out, std::string &error,
              std::size_t maxResponseBytes = 1024U * 1024U);

private:
    UniqueCurl curl_;
};

/// Executes a bounded binary HTTP POST using CURLOPT_POSTFIELDSIZE_LARGE.
bool curlHttpPost(std::string_view url, std::span<const uint8_t> body,
                  const CurlHeaderList &headers, const CurlCommonConfig &config,
                  std::stop_token st, HttpPostResult &out, std::string &error,
                  std::size_t maxResponseBytes = 1024U * 1024U);

/// Single-threaded non-blocking WebSocket client over libcurl CONNECT_ONLY=2.
class CurlWebSocket {
public:
    enum class FrameType { Binary, Text };
    enum class RecvStatus { Message, Again, Closed, Error };

    bool connect(const std::string &url, const CurlHeaderList &headers,
                 const CurlCommonConfig &config, long handshakeTimeoutMs,
                 std::stop_token st, std::string &error);
    bool waitSocket(short events, int timeoutMs) const;
    bool sendBinary(std::span<const uint8_t> payload, std::stop_token st,
                    std::string &error);
    bool sendText(std::string_view payload, std::stop_token st,
                  std::string &error);
    bool sendPing(std::stop_token st, std::string &error);
    RecvStatus recvNextFrame(FrameType &type, std::vector<uint8_t> &out,
                             std::stop_token st, std::string &error);
    RecvStatus recvFrameWithTimeout(FrameType &type, std::vector<uint8_t> &out,
                                    int timeoutMs, std::stop_token st,
                                    std::string &error);
    RecvStatus recvNextBinary(std::vector<uint8_t> &out, std::stop_token st,
                              std::string &error);
    void closeGracefully() noexcept;

private:
    bool sendFrame(std::span<const uint8_t> payload, unsigned int wsFlags,
                   std::stop_token st, std::string &error);

    UniqueCurl curl_;
    curl_socket_t sockfd_ = CURL_SOCKET_BAD;
};

} // namespace fcitx::dictation
