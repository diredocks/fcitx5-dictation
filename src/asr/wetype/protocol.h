#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "asr/asr_provider.h"

namespace fcitx::dictation::wetype {

__extension__ using u128 = unsigned __int128;

inline constexpr std::string_view kDefaultWsEndpoint =
    "wss://wetype.weixin.qq.com/";
inline constexpr std::string_view kHost = "wetype.weixin.qq.com";
inline constexpr std::string_view kSignKey = "zN7rB3bL4pO8jW1o";
inline constexpr std::string_view kBootKey = "D4Y5U3Y2M0C0T7N4P1P7O2N6E1I2Y1U6";
inline constexpr std::string_view kVersion = "2.2.3(657)";
inline constexpr std::string_view kOsType = "5";
inline constexpr std::string_view kPlatform = "2";
inline constexpr std::string_view kDeviceModel = "Mac16,12";
inline constexpr uint64_t kCmdDh = 2147483646ULL;
inline constexpr uint64_t kCmdUin = 0x7FFFFDFDULL;
inline constexpr uint64_t kCmdNotify = 8074ULL;
inline constexpr uint64_t kCmdVoice = 4548ULL;
inline constexpr std::size_t kPacketsPerRequest = 6;

struct WeTypeConfig {
    std::string wsEndpoint{kDefaultWsEndpoint};
    std::string hostHeader{kHost};
    std::filesystem::path identityPath;
    bool waitForFinal = true;
    std::size_t leadSilenceFrames = 10;
    long connectTimeoutMs = 5000;
    long handshakeTimeoutMs = 10000;
    int roundtripTimeoutMs = 15000;
    int pollIntervalMs = 250;
    int maxPolishPolls = 8;
    int finishGraceMs = 5500;
    std::string noProxy;
};

struct Keypair {
    u128 priv = 0;
    std::string pubHex; // "04" + 32 upper hex X + 32 upper hex Y
};

struct Reply {
    uint64_t status = 0;
    std::map<std::string, std::string> headers;
    std::vector<uint8_t> body;
};

// Snappy codec (codec.cpp)
std::vector<uint8_t> snappyCompress(std::span<const uint8_t> data);
bool snappyDecompress(std::span<const uint8_t> buf, std::vector<uint8_t> &out,
                      std::string &error);

// secp128r1 ECDH (codec.cpp)
Keypair secp128r1Keypair();
bool secp128r1SharedX(u128 priv, std::string_view serverPubHex,
                      std::string &outHex32, std::string &error);

// Framing & HTTP-over-WSS helpers (codec.cpp)
std::vector<uint8_t>
frameWeTypeOpusBatch(std::span<const std::vector<uint8_t>> batch,
                     bool isFirstBatch);

std::vector<uint8_t>
buildHttpWsFrame(std::string_view path, std::span<const uint8_t> body,
                 uint64_t cmd, std::string_view compress,
                 std::string_view token, std::string_view uin, uint64_t taskId,
                 std::string_view sessionKey, std::string_view hostHeader,
                 std::string_view timestampMs, std::string_view traceId);

bool parseHttpWsReply(std::span<const uint8_t> raw, Reply &out,
                      std::string &error);

bool needsPoll(bool waitForFinal, int polls, bool recognized,
               std::string_view polished, int maxPolishPolls = 8) noexcept;

// Factory overload for tests (provider.cpp)
std::unique_ptr<AsrProvider> createWeTypeProvider(ThreadReaper &reaper,
                                                  WeTypeConfig config);

} // namespace fcitx::dictation::wetype
