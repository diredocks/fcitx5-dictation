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
#include "asr/opus_encoder.h"

namespace fcitx::dictation::baidu {

inline constexpr std::string_view kDefaultBaseUrl = "https://vse.baidu.com/v2";
inline constexpr std::string_view kVersion = "4.8.3.285";
inline constexpr int64_t kPid = 597;
inline constexpr std::string_view kKey = "com.baidu.input_nlu";
inline constexpr std::string_view kApp = "com.baidu.input";
inline constexpr std::size_t kPackFrames = 8;

struct BaiduImeConfig {
    std::string baseUrl{kDefaultBaseUrl};
    std::filesystem::path identityPath;
    std::size_t leadSilenceFrames = 10;
    long connectTimeoutMs = 5000;
    int finishGraceMs = 5500;
    std::string noProxy;
};

std::vector<uint8_t> wrapBaiduPacket(uint8_t type,
                                     std::span<const uint8_t> payload);
std::vector<uint8_t> buildStartPacket(std::string_view sn,
                                      std::string_view cuid);
bool encodeBaiduOpusFrame(OpusFrameEncoder &encoder,
                          std::span<const int16_t> pcm,
                          std::vector<uint8_t> &out, std::string &error);

struct ParsedFrameUpdate {
    bool hasText = false;
    std::string text;
    bool done = false;
    std::string error;
};

class BaiduFrameParser {
public:
    void feed(std::span<const uint8_t> chunk,
              std::vector<ParsedFrameUpdate> &updates);

private:
    std::vector<uint8_t> buf_;
};

std::unique_ptr<AsrProvider> createBaiduImeProvider(ThreadReaper &reaper,
                                                    BaiduImeConfig config);

} // namespace fcitx::dictation::baidu
