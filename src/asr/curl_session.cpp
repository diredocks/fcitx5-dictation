#include "asr/curl_session.h"

#include <algorithm>
#include <array>
#include <curl/websockets.h>
#include <mutex>
#include <new>
#include <poll.h>
#include <thread>
#include <utility>

#include "common/fd.h"

namespace fcitx::dictation {

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kMaxWsMessageBytes = 4U * 1024U * 1024U;
constexpr auto kSendTimeout = std::chrono::seconds(5);

std::once_flag gCurlInitFlag;

int curlStopXferInfoCallback(void *clientp, curl_off_t, curl_off_t, curl_off_t,
                             curl_off_t) {
    auto *ctx = static_cast<CurlStopContext *>(clientp);
    if (!ctx) {
        return 0;
    }
    if (ctx->stopToken.stop_requested()) {
        return 1;
    }
    if (ctx->deadline != Clock::time_point::max() &&
        Clock::now() >= ctx->deadline) {
        return 1;
    }
    return 0;
}

struct WriteCtx {
    std::string body;
    std::size_t maxBytes = 0;
};

std::size_t writeCallback(char *ptr, std::size_t size, std::size_t nmemb,
                          void *userdata) {
    const std::size_t total = size * nmemb;
    auto *ctx = static_cast<WriteCtx *>(userdata);
    if (!ctx || !ptr || total == 0 ||
        total > ctx->maxBytes || ctx->body.size() > ctx->maxBytes - total) {
        return 0;
    }
    ctx->body.append(ptr, total);
    return total;
}

struct CurlFreeDeleter {
    void operator()(char *ptr) const noexcept {
        if (ptr) {
            curl_free(ptr);
        }
    }
};

} // namespace

void ensureCurlGlobalInit() {
    std::call_once(gCurlInitFlag, [] {
        curl_global_init(CURL_GLOBAL_DEFAULT);
    });
}

void CurlDeleter::operator()(CURL *handle) const noexcept {
    if (handle) {
        curl_easy_cleanup(handle);
    }
}

UniqueCurl makeCurlEasy() {
    ensureCurlGlobalInit();
    return UniqueCurl(curl_easy_init());
}

void CurlMultiDeleter::operator()(CURLM *handle) const noexcept {
    if (handle) {
        curl_multi_cleanup(handle);
    }
}

UniqueCurlMulti makeCurlMulti() {
    ensureCurlGlobalInit();
    return UniqueCurlMulti(curl_multi_init());
}

void CurlSlistDeleter::operator()(curl_slist *list) const noexcept {
    if (list) {
        curl_slist_free_all(list);
    }
}

void CurlHeaderList::append(std::string_view header) {
    const std::string line(header);
    curl_slist *next = curl_slist_append(head_.get(), line.c_str());
    if (!next) {
        throw std::bad_alloc();
    }
    if (!head_) {
        head_.reset(next);
    }
}

void CurlHeaderList::appendEmpty(std::string_view name) {
    std::string line(name);
    line.push_back(';');
    curl_slist *next = curl_slist_append(head_.get(), line.c_str());
    if (!next) {
        throw std::bad_alloc();
    }
    if (!head_) {
        head_.reset(next);
    }
}

void applyCurlCommonConfig(CURL *curl, const CurlCommonConfig &config) {
    if (!curl) {
        return;
    }
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    if (config.connectTimeoutMs > 0) {
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                         config.connectTimeoutMs);
    }
    if (config.transferTimeoutMs > 0) {
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, config.transferTimeoutMs);
    }
    if (!config.proxyUrl.empty()) {
        curl_easy_setopt(curl, CURLOPT_PROXY, config.proxyUrl.c_str());
    }
    if (!config.noProxy.empty()) {
        curl_easy_setopt(curl, CURLOPT_NOPROXY, config.noProxy.c_str());
    }
    if (config.tcpNoDelay) {
        curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
    }
    if (config.http1Only) {
        curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    }
}

void applyCurlStopToken(CURL *curl, CurlStopContext &ctx) {
    if (!curl) {
        return;
    }
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, curlStopXferInfoCallback);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx);
}

std::string curlUrlEncode(CURL *curl, std::string_view value) {
    if (!curl || value.empty()) {
        return {};
    }
    std::unique_ptr<char, CurlFreeDeleter> escaped(
        curl_easy_escape(curl, value.data(), static_cast<int>(value.size())));
    if (!escaped) {
        return std::string(value);
    }
    return escaped.get();
}

bool CurlHttpClient::post(std::string_view url, std::span<const uint8_t> body,
                          const CurlHeaderList &headers,
                          const CurlCommonConfig &config, std::stop_token st,
                          HttpPostResult &out, std::string &error,
                          std::size_t maxResponseBytes) {
    out = HttpPostResult{};
    if (!curl_) {
        curl_ = makeCurlEasy();
        if (!curl_) {
            error = "Failed to initialize libcurl handle";
            return false;
        }
    } else {
        curl_easy_reset(curl_.get());
    }

    const std::string urlStr(url);
    applyCurlCommonConfig(curl_.get(), config);
    CurlStopContext stopCtx{std::move(st), Clock::time_point::max()};
    applyCurlStopToken(curl_.get(), stopCtx);
    auto clearStopCtx = makeScopeExit([c = curl_.get()] {
        curl_easy_setopt(c, CURLOPT_NOPROGRESS, 1L);
        curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, nullptr);
        curl_easy_setopt(c, CURLOPT_XFERINFODATA, nullptr);
    });

    WriteCtx writeCtx{{}, maxResponseBytes};
    curl_easy_setopt(curl_.get(), CURLOPT_URL, urlStr.c_str());
    curl_easy_setopt(curl_.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl_.get(), CURLOPT_POST, 1L);
    curl_easy_setopt(curl_.get(), CURLOPT_POSTFIELDS,
                     body.empty() ? "" : static_cast<const void *>(body.data()));
    curl_easy_setopt(curl_.get(), CURLOPT_POSTFIELDSIZE_LARGE,
                     static_cast<curl_off_t>(body.size()));
    curl_easy_setopt(curl_.get(), CURLOPT_WRITEFUNCTION, writeCallback);
    curl_easy_setopt(curl_.get(), CURLOPT_WRITEDATA, &writeCtx);

    const CURLcode rc = curl_easy_perform(curl_.get());

    if (rc != CURLE_OK) {
        error = stopCtx.stopToken.stop_requested()
                    ? "HTTP request cancelled"
                    : std::string("HTTP request failed: ") +
                          curl_easy_strerror(rc);
        return false;
    }

    curl_easy_getinfo(curl_.get(), CURLINFO_RESPONSE_CODE, &out.statusCode);
    out.body = std::move(writeCtx.body);
    return true;
}

bool curlHttpPost(std::string_view url, std::span<const uint8_t> body,
                  const CurlHeaderList &headers, const CurlCommonConfig &config,
                  std::stop_token st, HttpPostResult &out, std::string &error,
                  std::size_t maxResponseBytes) {
    CurlHttpClient client;
    return client.post(url, body, headers, config, std::move(st), out, error,
                       maxResponseBytes);
}

bool CurlWebSocket::connect(std::string_view url,
                            const CurlHeaderList &headers,
                            const CurlCommonConfig &config,
                            long handshakeTimeoutMs, std::stop_token st,
                            std::string &error) {
    curl_ = makeCurlEasy();
    if (!curl_) {
        error = "Failed to initialize libcurl handle";
        return false;
    }

    const std::string urlStr(url);
    CurlCommonConfig connectCfg = config;
    connectCfg.transferTimeoutMs = 0; // Handshake bounded by stopCtx deadline
    applyCurlCommonConfig(curl_.get(), connectCfg);

    CurlStopContext stopCtx;
    stopCtx.stopToken = std::move(st);
    if (handshakeTimeoutMs > 0) {
        stopCtx.deadline =
            Clock::now() + std::chrono::milliseconds(handshakeTimeoutMs);
    }
    applyCurlStopToken(curl_.get(), stopCtx);

    curl_easy_setopt(curl_.get(), CURLOPT_URL, urlStr.c_str());
    curl_easy_setopt(curl_.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl_.get(), CURLOPT_CONNECT_ONLY, 2L);

    const CURLcode rc = curl_easy_perform(curl_.get());
    if (rc != CURLE_OK) {
        error = stopCtx.stopToken.stop_requested()
                    ? "WebSocket connection cancelled"
                    : std::string("WebSocket connect failed: ") +
                          curl_easy_strerror(rc);
        curl_.reset();
        return false;
    }

    curl_easy_setopt(curl_.get(), CURLOPT_NOPROGRESS, 1L);
    curl_easy_setopt(curl_.get(), CURLOPT_XFERINFOFUNCTION, nullptr);
    curl_easy_setopt(curl_.get(), CURLOPT_XFERINFODATA, nullptr);

    curl_socket_t sock = CURL_SOCKET_BAD;
    if (curl_easy_getinfo(curl_.get(), CURLINFO_ACTIVESOCKET, &sock) ==
        CURLE_OK) {
        sockfd_ = sock;
    }
    return true;
}

bool CurlWebSocket::waitSocket(short events, int timeoutMs) const {
    if (sockfd_ == CURL_SOCKET_BAD) {
        std::this_thread::sleep_for(
            std::chrono::milliseconds(std::min(timeoutMs, 10)));
        return false;
    }
    struct pollfd pfd{};
    pfd.fd = static_cast<int>(sockfd_);
    pfd.events = events;
    return ::poll(&pfd, 1, timeoutMs) > 0;
}

bool CurlWebSocket::sendFrame(std::span<const uint8_t> payload,
                              unsigned int wsFlags, std::stop_token st,
                              std::string &error) {
    if (!curl_) {
        error = "WebSocket is not connected";
        return false;
    }
    const auto deadline = Clock::now() + kSendTimeout;
    std::size_t offset = 0;
    do {
        if (st.stop_requested()) {
            error = "Cancelled";
            return false;
        }
        std::size_t sent = 0;
        const void *ptr = payload.empty()
                              ? static_cast<const void *>("")
                              : static_cast<const void *>(payload.data() + offset);
        const CURLcode rc = curl_ws_send(curl_.get(), ptr,
                                         payload.size() - offset, &sent, 0,
                                         wsFlags);
        if (rc == CURLE_OK) {
            if (payload.empty()) {
                return true;
            }
            if (sent > 0) {
                offset += sent;
                continue;
            }
        }
        if (rc == CURLE_AGAIN || (rc == CURLE_OK && sent == 0)) {
            if (Clock::now() >= deadline) {
                error = "WebSocket send timed out";
                return false;
            }
            waitSocket(POLLOUT, 50);
            continue;
        }
        error = std::string("WebSocket send failed: ") + curl_easy_strerror(rc);
        return false;
    } while (offset < payload.size());
    return true;
}

bool CurlWebSocket::sendBinary(std::span<const uint8_t> payload,
                               std::stop_token st, std::string &error) {
    return sendFrame(payload, CURLWS_BINARY, std::move(st), error);
}

bool CurlWebSocket::sendText(std::string_view payload, std::stop_token st,
                             std::string &error) {
    return sendFrame(
        {reinterpret_cast<const uint8_t *>(payload.data()), payload.size()},
        CURLWS_TEXT, std::move(st), error);
}

bool CurlWebSocket::sendPing(std::stop_token st, std::string &error) {
    return sendFrame({}, CURLWS_PING, std::move(st), error);
}

CurlWebSocket::RecvStatus
CurlWebSocket::recvNextFrame(FrameType &type, std::vector<uint8_t> &out,
                             std::stop_token st, std::string &error) {
    out.clear();
    if (!curl_) {
        return RecvStatus::Closed;
    }

    enum class RxKind { None, Binary, Text, Skip };

    std::array<uint8_t, 8192> chunk{};
    std::vector<uint8_t> message;
    RxKind rxKind = RxKind::None;
    Clock::time_point messageDeadline = Clock::time_point::max();

    while (true) {
        std::size_t received = 0;
        const struct curl_ws_frame *meta = nullptr;
        const CURLcode rc = curl_ws_recv(curl_.get(), chunk.data(),
                                         chunk.size(), &received, &meta);
        if (rc == CURLE_AGAIN) {
            if (rxKind != RxKind::None) {
                if (st.stop_requested()) {
                    return RecvStatus::Closed;
                }
                if (Clock::now() >= messageDeadline) {
                    error = "WebSocket frame receive timed out";
                    return RecvStatus::Error;
                }
                waitSocket(POLLIN, 20);
                continue;
            }
            return RecvStatus::Again;
        }
        if (rc == CURLE_GOT_NOTHING) {
            return RecvStatus::Closed;
        }
        if (rc != CURLE_OK) {
            error =
                std::string("WebSocket recv failed: ") + curl_easy_strerror(rc);
            return RecvStatus::Error;
        }
        if (!meta) {
            if (received == 0) {
                return RecvStatus::Closed;
            }
            continue;
        }
        const auto flags = static_cast<unsigned int>(meta->flags);
        if ((flags & static_cast<unsigned int>(CURLWS_CLOSE)) != 0U) {
            return RecvStatus::Closed;
        }
        if ((flags & static_cast<unsigned int>(CURLWS_PING | CURLWS_PONG)) !=
            0U) {
            continue;
        }

        if (rxKind == RxKind::None) {
            if ((flags & static_cast<unsigned int>(CURLWS_BINARY)) != 0U) {
                rxKind = RxKind::Binary;
            } else if ((flags & static_cast<unsigned int>(CURLWS_TEXT)) != 0U) {
                rxKind = RxKind::Text;
            } else {
                rxKind = RxKind::Skip;
            }
            messageDeadline = Clock::now() + std::chrono::seconds(5);
            message.clear();
        }
        if ((rxKind == RxKind::Binary || rxKind == RxKind::Text) &&
            received > 0) {
            if (message.size() + received > kMaxWsMessageBytes) {
                error = "WebSocket message exceeds 4 MB";
                return RecvStatus::Error;
            }
            message.insert(message.end(), chunk.data(),
                           chunk.data() + received);
        }
        if (meta->bytesleft == 0 &&
            (flags & static_cast<unsigned int>(CURLWS_CONT)) == 0U) {
            if (rxKind == RxKind::Binary || rxKind == RxKind::Text) {
                type = (rxKind == RxKind::Binary) ? FrameType::Binary
                                                  : FrameType::Text;
                out = std::move(message);
                return RecvStatus::Message;
            }
            rxKind = RxKind::None;
            message.clear();
        }
    }
}

CurlWebSocket::RecvStatus
CurlWebSocket::recvFrameWithTimeout(FrameType &type, std::vector<uint8_t> &out,
                                    int timeoutMs, std::stop_token st,
                                    std::string &error) {
    const auto deadline =
        Clock::now() + std::chrono::milliseconds(std::max(0, timeoutMs));
    while (true) {
        if (st.stop_requested()) {
            return RecvStatus::Closed;
        }
        const auto s = recvNextFrame(type, out, st, error);
        if (s != RecvStatus::Again) {
            return s;
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                              deadline - Clock::now())
                              .count();
        if (left <= 0) {
            return RecvStatus::Again;
        }
        waitSocket(POLLIN, static_cast<int>(std::clamp<int64_t>(left, 1, 50)));
    }
}

CurlWebSocket::RecvStatus
CurlWebSocket::recvNextBinary(std::vector<uint8_t> &out, std::stop_token st,
                              std::string &error) {
    while (true) {
        FrameType type = FrameType::Binary;
        const auto s = recvNextFrame(type, out, st, error);
        if (s != RecvStatus::Message || type == FrameType::Binary) {
            return s;
        }
    }
}

void CurlWebSocket::closeGracefully() noexcept {
    if (!curl_) {
        return;
    }
    std::size_t sent = 0;
    curl_ws_send(curl_.get(), "", 0, &sent, 0, CURLWS_CLOSE);
    curl_.reset();
    sockfd_ = CURL_SOCKET_BAD;
}

} // namespace fcitx::dictation
