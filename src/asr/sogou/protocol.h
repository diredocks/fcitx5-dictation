#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "asr/asr_provider.h"

namespace fcitx::dictation::sogou {

inline constexpr std::string_view kDefaultEndpointUrl =
    "https://ltalk.speech.sogou.com/index.lt";
inline constexpr std::size_t kPackFrames = 10;
inline constexpr int kTypeNo = 20512;
inline constexpr int kVersion = 1258;
inline constexpr std::string_view kPackageName = "com.sogou.sogouinput";

struct SogouImeConfig {
    std::string endpointUrl{kDefaultEndpointUrl};
    std::filesystem::path identityPath;
    std::size_t leadSilenceFrames = 10;
    long connectTimeoutMs = 5000;
    long requestTimeoutMs = 10000;
    std::string noProxy;
};

std::vector<uint8_t> wrapSogouOpusFrame(std::span<const uint8_t> opus);
std::string buildSogouUrl(std::string_view baseUrl, std::string_view imei,
                          int64_t startMs, uint64_t seq, std::size_t blobLen,
                          int64_t nowMs);
bool parseSogouResponse(std::string_view jsonBody, std::string &outText,
                        std::string &outError);

std::unique_ptr<AsrProvider> createSogouImeProvider(ThreadReaper &reaper,
                                                    SogouImeConfig config);

} // namespace fcitx::dictation::sogou
