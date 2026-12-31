#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "asr/asr_provider.h"

struct OpusEncoder;

namespace fcitx::dictation::doubao {

inline constexpr std::string_view kAppKey = "OrnqKvSSrs";
inline constexpr std::string_view kNamespace = "ASR";
inline constexpr int kAid = 685343;
inline constexpr std::string_view kAppName = "oime_windows";
inline constexpr std::string_view kAppVersion = "1.2.2";
inline constexpr std::string_view kDevicePlatform = "windows";
inline constexpr std::string_view kProtoVersion = "v2";
inline constexpr std::string_view kSdkVersion = "2";
inline constexpr int32_t kStatusOk = 20000000;
inline constexpr std::string_view kDefaultWsEndpoint =
    "wss://frontier-audio-ime-ws.doubao.com/ocean/api/v1/ws";
inline constexpr std::string_view kDefaultRegistrationUrl =
    "https://log.snssdk.com/service/2/device_register/";

inline constexpr int kOpusSampleRate = 16000;
inline constexpr int kOpusChannels = 1;
inline constexpr std::size_t kOpusFrameSamples = 320; // 20 ms @ 16 kHz
inline constexpr int kOpusBitrate = 32000;

struct DoubaoImeConfig {
    std::string wsEndpoint{kDefaultWsEndpoint};
    std::string registrationUrl{kDefaultRegistrationUrl};
    std::filesystem::path identityPath;
    bool enableDeviceRegistration = false;
    long connectTimeoutMs = 5000;
    long handshakeTimeoutMs = 10000;
    long registrationTimeoutMs = 15000;
    int sessionReadyTimeoutMs = 1500;
    int finishGraceMs = 5500;
    int finishTaskTimeoutMs = 1000;
    int pingIntervalMs = 10000;
    // Empty in production so Doubao uses the default network environment.
    std::string noProxy;
};

struct DeviceIdentity {
    std::string device_id;
    std::string install_id;
    std::string cdid;
    std::string openudid;
    std::string clientudid;
    int64_t first_install_time = 0;
};

// Crypto, compression, identity & registration (identity.cpp)
int64_t currentEpochMs();
std::vector<uint8_t> gzipCompress(std::span<const uint8_t> input);
std::vector<uint8_t> encodeTtEncrypt(std::span<const uint8_t> gzipBytes,
                                     std::span<const uint8_t> salt = {});
std::string base64Encode(std::span<const uint8_t> data);
std::filesystem::path defaultIdentityPath();
std::string generateUuidV4();
std::string generateRandomHex(std::size_t numBytes);
std::string generateGuestDeviceId();
bool isValidDeviceId(std::string_view id) noexcept;
std::string buildRegistrationPayloadJson(const DeviceIdentity &state,
                                         std::string_view reqId, int64_t nowMs);
bool registerDeviceHttp(const DeviceIdentity &state, const DoubaoImeConfig &cfg,
                        std::stop_token st, std::string &outDeviceId,
                        std::string &outInstallId, std::string &error);
bool ensureDeviceIdentity(const DoubaoImeConfig &cfg, std::stop_token st,
                          DeviceIdentity &out, std::string &error);

// Protobuf wire codec, Opus encoder & transcript accumulator (codec.cpp)
void appendVarint(std::vector<uint8_t> &out, uint64_t value);
bool decodeVarint(std::span<const uint8_t> data, std::size_t &index,
                  uint64_t &value);

// mammon_internal.WebSocketRequest (fields 1..10)
struct WsRequest {
    std::string token;
    std::string appkey;
    std::string namespace_name;
    std::string version;
    std::string event;
    std::string payload;
    std::vector<uint8_t> audio;
    std::string task_id;
    uint64_t seq_id = 0;
    std::string session_id;
};

// mammon_internal.WebSocketResponse (fields 1..10)
struct WsResponse {
    std::string task_id;
    std::string message_id;
    std::string namespace_name;
    std::string event;
    int32_t status_code = 0;
    std::string status_text;
    std::string payload;
    std::vector<uint8_t> data;
    uint64_t seq_id = 0;
    std::string session_id;
};

std::vector<uint8_t> serializeWsRequest(const WsRequest &req);
bool parseWsResponse(std::span<const uint8_t> data, WsResponse &out,
                     std::string &error);

class OpusFrameEncoder {
public:
    OpusFrameEncoder() noexcept = default;
    ~OpusFrameEncoder() noexcept;

    OpusFrameEncoder(const OpusFrameEncoder &) = delete;
    OpusFrameEncoder &operator=(const OpusFrameEncoder &) = delete;
    OpusFrameEncoder(OpusFrameEncoder &&other) noexcept;
    OpusFrameEncoder &operator=(OpusFrameEncoder &&other) noexcept;

    bool init(std::string &error);
    bool encodeFrame(std::span<const int16_t> pcm, std::vector<uint8_t> &out,
                     std::string &error);

private:
    ::OpusEncoder *encoder_ = nullptr;
};

class TranscriptState {
public:
    std::optional<std::string> applyPayload(std::string_view jsonPayload);
    const std::string &latestText() const noexcept { return latestText_; }
    bool vadFinished() const noexcept { return vadFinished_; }
    bool isInterim() const noexcept { return isInterim_; }

private:
    std::string latestText_;
    bool vadFinished_ = false;
    bool isInterim_ = true;
};

// Factory overload for tests (provider.cpp)
std::unique_ptr<AsrProvider> createDoubaoImeProvider(ThreadReaper &reaper,
                                                     DoubaoImeConfig config);

} // namespace fcitx::dictation::doubao
