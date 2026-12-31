#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "asr/asr_provider.h"

namespace fcitx::dictation::qwen {

inline constexpr std::string_view kDefaultWsEndpoint =
    "wss://voice-input.qianwen.com/ws/v1/voice";
inline constexpr std::string_view kVe = "1.2.35.46";
inline constexpr std::string_view kOrigin = "https://www.qianwen.com";
inline constexpr std::string_view kHmacKey =
    "2d473b000fdb53e617446f805d4eaaacbb324bd16ee9f6d8237abd0ab79c5e48";
inline constexpr std::string_view kAesKey = "a0a6237b2b735a54";
inline constexpr std::string_view kUserAgent =
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 "
    "(KHTML, like Gecko) Version/17.0 Safari/605.1.15 TONGYI_DESKTOP/0.1.0 "
    "QuarkPC/ime_voice";
inline constexpr std::size_t kPcmChunkBytes = 3840;

struct QwenImeConfig {
    std::string wsEndpoint{kDefaultWsEndpoint};
    std::filesystem::path identityPath;
    std::size_t leadSilenceFrames = 10;
    long connectTimeoutMs = 5000;
    long handshakeTimeoutMs = 10000;
    int attachTimeoutMs = 8000;
    int finishGraceMs = 2000;
    std::string noProxy;
};

struct QwenAuth {
    std::string ut;
    std::string chid;
    std::string reqt;
    std::string sign;
};

QwenAuth buildQwenAuth(std::string_view utdid, std::string_view chid,
                       std::string_view reqtMs);
std::string buildQwenWsUrl(std::string_view baseEndpoint,
                           const QwenAuth &auth);

std::vector<uint8_t> buildAttachPacket(std::string_view chid,
                                       std::string_view reqtMs);
std::vector<uint8_t> buildAsrSendPacket(std::string_view chid,
                                        std::string_view sessionId,
                                        std::string_view roundId,
                                        std::span<const uint8_t> pcm,
                                        std::string_view reqtMs);
std::vector<uint8_t> buildAsrCompletePacket(std::string_view chid,
                                            std::string_view sessionId,
                                            std::string_view roundId,
                                            std::string_view reqtMs);

void extractQwenTranscript(const nlohmann::json &v, std::string &outText);

std::unique_ptr<AsrProvider> createQwenImeProvider(ThreadReaper &reaper,
                                                   QwenImeConfig config);

} // namespace fcitx::dictation::qwen
