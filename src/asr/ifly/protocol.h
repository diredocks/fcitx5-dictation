#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "asr/asr_provider.h"

namespace fcitx::dictation::ifly {

inline constexpr std::string_view kDefaultWsScheme = "wss";
inline constexpr std::string_view kDefaultHost = "100ime-iat-api.xfyun.cn";
inline constexpr std::string_view kDefaultPath = "/v2/iat";
inline constexpr std::string_view kAppId = "100IME";
inline constexpr std::string_view kApiKey = "15461402826c8360ebcf1270cbba88e5";
inline constexpr std::string_view kApiSecret =
    "sH8v2wSSxxHTy1UNfN6dFaSqVjlmR7BB";
inline constexpr std::size_t kPcmChunkBytes = 1280;

struct IflytekImeConfig {
    std::string wsScheme{kDefaultWsScheme};
    std::string host{kDefaultHost};
    std::string path{kDefaultPath};
    std::size_t leadSilenceFrames = 10;
    long connectTimeoutMs = 5000;
    long handshakeTimeoutMs = 10000;
    int finishGraceMs = 2500;
    std::string noProxy;
};

std::string buildIflyAuthUrl(std::string_view scheme, std::string_view host,
                             std::string_view path, std::string_view gmtDate);
std::string buildIflyFrameJson(int status, std::span<const uint8_t> pcmBytes,
                               bool isFirst);

class IflyTranscriptState {
public:
    /// Parses a server JSON frame. Returns false on non-zero error code.
    bool applyJson(std::string_view jsonStr, std::string &outText,
                   bool &outTextChanged, bool &outIsFinal,
                   std::string &outError);
    const std::string &latestText() const noexcept { return latestText_; }

private:
    std::map<int64_t, std::string> segments_;
    std::string latestText_;
};

std::unique_ptr<AsrProvider> createIflytekImeProvider(ThreadReaper &reaper,
                                                      IflytekImeConfig config);

} // namespace fcitx::dictation::ifly
