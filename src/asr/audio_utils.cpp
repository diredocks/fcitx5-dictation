#include "asr/audio_utils.h"

#include <algorithm>
#include <nlohmann/json.hpp>

#include "common/file_utils.h"

namespace fcitx::dictation {

PcmRingBuffer::ReadStatus
PcmFrameReader::readNext20ms(std::array<int16_t, kOpusFrameSamples> &out,
                             std::stop_token st,
                             std::chrono::milliseconds timeout) {
    if (st.stop_requested()) {
        return PcmRingBuffer::ReadStatus::Aborted;
    }
    if (remainingSilence_ > 0) {
        --remainingSilence_;
        out.fill(0);
        return PcmRingBuffer::ReadStatus::Ok;
    }
    std::size_t samplesRead = 0;
    const auto status = buffer_.readFrame(out, samplesRead, st, timeout);
    if (status == PcmRingBuffer::ReadStatus::Ok && samplesRead < out.size()) {
        std::fill(out.begin() + static_cast<std::ptrdiff_t>(samplesRead),
                  out.end(), int16_t{0});
    }
    return status;
}

void appendPcmLeBytes(std::span<const int16_t> pcm, std::vector<uint8_t> &out) {
    out.reserve(out.size() + pcm.size() * 2);
    for (int16_t sample : pcm) {
        const auto u = static_cast<unsigned int>(static_cast<uint16_t>(sample));
        out.push_back(static_cast<uint8_t>(u & 0xFFu));
        out.push_back(static_cast<uint8_t>((u >> 8u) & 0xFFu));
    }
}

std::filesystem::path defaultProviderIdentityPath(std::string_view providerDir,
                                                  std::string_view filename) {
    return xdgCacheDir() / "fcitx5-dictation" / providerDir / filename;
}

bool loadCachedJson(const std::filesystem::path &path, nlohmann::json &out) {
    std::string text;
    std::string err;
    if (!readTextFile(path, text, err)) {
        return false;
    }
    out = nlohmann::json::parse(text, nullptr, false);
    return !out.is_discarded() && out.is_object();
}

bool saveCachedJson(const std::filesystem::path &path,
                    const nlohmann::json &value, std::string &error) {
    FileLock lock;
    if (!lock.acquire(path.string() + ".lock", std::chrono::seconds(10),
                      std::stop_token{}, error)) {
        return false;
    }
    return writeFileAtomic(path, value.dump(), 0600, error);
}

} // namespace fcitx::dictation
