#pragma once

#include <curl/curl.h>

#include <memory>
#include <string>
#include <string_view>

namespace fcitx::voice {

/// Thread-safe one-time curl_global_init(CURL_GLOBAL_DEFAULT).
void ensureCurlGlobalInit();

struct CurlDeleter {
    void operator()(CURL *handle) const noexcept;
};

using UniqueCurl = std::unique_ptr<CURL, CurlDeleter>;
UniqueCurl makeCurlEasy();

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
    curl_slist *get() const noexcept { return head_; }

private:
    curl_slist *head_ = nullptr;
};

struct CurlCommonConfig {
    long connectTimeoutMs = 5000;
    long transferTimeoutMs = 0;
    bool forceDirect = false;
    std::string proxyUrl;
    std::string noProxy;
};

/// Always sets CURLOPT_NOSIGNAL = 1L, timeouts, and proxy / direct rules.
void applyCurlCommonConfig(CURL *curl, const CurlCommonConfig &config);

} // namespace fcitx::voice
