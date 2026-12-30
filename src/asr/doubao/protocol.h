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
inline constexpr int kAid = 401734;
inline constexpr std::string_view kDefaultWsEndpoint =
    "wss://frontier-audio-ime-ws.doubao.com/ocean/api/v1/ws";
inline constexpr std::string_view kDefaultRegistrationUrl =
    "https://log.snssdk.com/service/2/device_register/";

inline constexpr int kOpusSampleRate = 16000;
inline constexpr int kOpusChannels = 1;
inline constexpr std::size_t kOpusFrameSamples = 160; // 10 ms @ 16 kHz
inline constexpr int kOpusBitrate = 32000;

struct DoubaoImeConfig {
    std::string wsEndpoint{kDefaultWsEndpoint};
    std::string registrationUrl{kDefaultRegistrationUrl};
    std::filesystem::path identityPath;
    long connectTimeoutMs = 5000;
    long handshakeTimeoutMs = 10000;
    long registrationTimeoutMs = 15000;
    int sessionReadyTimeoutMs = 1500;
    int finishGraceMs = 5500;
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
std::filesystem::path defaultIdentityPath();
std::string generateUuidV4();
std::string generateRandomHex(std::size_t numBytes);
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

struct WsRequest {
    std::string appkey;
    std::string namespace_name;
    std::string event;
    std::string payload;
    std::string task_id;
    std::vector<uint8_t> audio;
    int64_t seq_id = 0;
};

struct WsResponse {
    std::string task_id;
    std::string event;
    std::string status_text;
    std::string payload;
    int64_t status_code = 0;
    int64_t seq_id = 0;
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
    bool encode10ms(std::span<const int16_t> pcm, std::vector<uint8_t> &out,
                    std::string &error);

private:
    ::OpusEncoder *encoder_ = nullptr;
};

class TranscriptState {
public:
    std::optional<std::string> applyPayload(std::string_view jsonPayload,
                                            int64_t seqId = 0);
    const std::string &latestText() const noexcept { return latestText_; }
    const std::string &committedText() const noexcept { return committedText_; }

private:
    std::string committedText_;
    std::string latestText_;
    int64_t lastVadSeqId_ = -1;
};

// Factory overload for tests (provider.cpp)
std::unique_ptr<AsrProvider> createDoubaoImeProvider(ThreadReaper &reaper,
                                                     DoubaoImeConfig config);

} // namespace fcitx::dictation::doubao
