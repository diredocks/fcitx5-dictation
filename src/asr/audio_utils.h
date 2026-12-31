#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "asr/opus_encoder.h"
#include "common/ring_buffer.h"

namespace fcitx::dictation {

/// Reads 20 ms (320-sample) frames from a PcmRingBuffer, optionally emitting
/// leading silence frames first so server-side VAD triggers cleanly.
class PcmFrameReader {
public:
    explicit PcmFrameReader(PcmRingBuffer &buffer,
                            std::size_t leadSilenceFrames = 10) noexcept
        : buffer_(buffer), remainingSilence_(leadSilenceFrames) {}

    PcmRingBuffer::ReadStatus readNext20ms(
        std::array<int16_t, kOpusFrameSamples> &out, std::stop_token st,
        std::chrono::milliseconds timeout = std::chrono::milliseconds(20));

private:
    PcmRingBuffer &buffer_;
    std::size_t remainingSilence_ = 0;
};

void appendPcmLeBytes(std::span<const int16_t> pcm, std::vector<uint8_t> &out);

std::filesystem::path
defaultProviderIdentityPath(std::string_view providerDir,
                            std::string_view filename = "identity.json");

bool loadCachedJson(const std::filesystem::path &path, nlohmann::json &out);
bool saveCachedJson(const std::filesystem::path &path,
                    const nlohmann::json &value, std::string &error);

} // namespace fcitx::dictation
