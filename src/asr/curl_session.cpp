#include "asr/curl_session.h"

#include <mutex>
#include <utility>

namespace fcitx::voice {

namespace {

std::once_flag gCurlInitFlag;

} // namespace

void ensureCurlGlobalInit() {
    std::call_once(gCurlInitFlag, []() {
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

CurlHeaderList::~CurlHeaderList() noexcept {
    if (head_) {
        curl_slist_free_all(head_);
        head_ = nullptr;
    }
}

CurlHeaderList::CurlHeaderList(CurlHeaderList &&other) noexcept
    : head_(std::exchange(other.head_, nullptr)) {}

CurlHeaderList &CurlHeaderList::operator=(CurlHeaderList &&other) noexcept {
    if (this != &other) {
        if (head_) {
            curl_slist_free_all(head_);
        }
        head_ = std::exchange(other.head_, nullptr);
    }
    return *this;
}

void CurlHeaderList::append(std::string_view header) {
    const std::string line(header);
    head_ = curl_slist_append(head_, line.c_str());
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
    if (config.forceDirect) {
        curl_easy_setopt(curl, CURLOPT_PROXY, "");
        curl_easy_setopt(curl, CURLOPT_NOPROXY, "*");
        return;
    }
    if (!config.proxyUrl.empty()) {
        curl_easy_setopt(curl, CURLOPT_PROXY, config.proxyUrl.c_str());
    }
    if (!config.noProxy.empty()) {
        curl_easy_setopt(curl, CURLOPT_NOPROXY, config.noProxy.c_str());
    }
}

} // namespace fcitx::voice
