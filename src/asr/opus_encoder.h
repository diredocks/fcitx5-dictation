#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

struct OpusEncoder;

namespace fcitx::dictation {

inline constexpr int kOpusSampleRate = 16000;
inline constexpr int kOpusChannels = 1;
inline constexpr std::size_t kOpusFrameSamples = 320; // 20 ms @ 16 kHz

struct OpusEncoderConfig {
    int sampleRate = kOpusSampleRate;
    int channels = kOpusChannels;
    int application = 2049; // OPUS_APPLICATION_AUDIO
    int bitrate = 32000;
    std::optional<int> complexity;
    std::optional<bool> vbr;
    bool set20msFrameDuration = false;
};

class OpusFrameEncoder {
public:
    OpusFrameEncoder() noexcept = default;
    ~OpusFrameEncoder() noexcept;

    OpusFrameEncoder(const OpusFrameEncoder &) = delete;
    OpusFrameEncoder &operator=(const OpusFrameEncoder &) = delete;
    OpusFrameEncoder(OpusFrameEncoder &&other) noexcept;
    OpusFrameEncoder &operator=(OpusFrameEncoder &&other) noexcept;

    /// Initializes with the Doubao preset: 16 kHz mono, 32 kbps CBR, 20 ms.
    bool init(std::string &error);
    bool init(const OpusEncoderConfig &cfg, std::string &error);

    bool encodeFrame(std::span<const int16_t> pcm, std::vector<uint8_t> &out,
                     std::string &error);
    bool encodeFrameWithFinalRange(std::span<const int16_t> pcm,
                                   std::vector<uint8_t> &out,
                                   uint32_t &finalRange, std::string &error);

private:
    ::OpusEncoder *encoder_ = nullptr;
};

} // namespace fcitx::dictation
