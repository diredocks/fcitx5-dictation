#include "audio/rms.h"

#include <algorithm>
#include <cmath>

namespace fcitx::voice {

namespace {

constexpr std::array<const char *, 8> kWaveBlocks = {
    "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█"};

} // namespace

float computeRms(std::span<const int16_t> samples) noexcept {
    if (samples.empty()) {
        return 0.0f;
    }
    double sumSq = 0.0;
    for (int16_t s : samples) {
        const double normalized = static_cast<double>(s) / 32768.0;
        sumSq += normalized * normalized;
    }
    const double rms = std::sqrt(sumSq / static_cast<double>(samples.size()));
    return static_cast<float>(std::clamp(rms, 0.0, 1.0));
}

void WaveformMeter::push(float rms) noexcept {
    history_[writeIdx_] = std::clamp(rms, 0.0f, 1.0f);
    writeIdx_ = (writeIdx_ + 1) % kBarCount;
}

void WaveformMeter::reset() noexcept {
    history_.fill(0.0f);
    writeIdx_ = 0;
}

float WaveformMeter::latest() const noexcept {
    const std::size_t idx = (writeIdx_ + kBarCount - 1) % kBarCount;
    return history_[idx];
}

std::string WaveformMeter::formatBars() const {
    std::string out;
    out.reserve(kBarCount * 4);
    for (std::size_t i = 0; i < kBarCount; ++i) {
        const std::size_t idx = (writeIdx_ + i) % kBarCount;
        const float perceptual = std::sqrt(history_[idx]);
        const int level =
            std::clamp(static_cast<int>(std::lround(perceptual * 7.0f)), 0, 7);
        out += kWaveBlocks[static_cast<std::size_t>(level)];
    }
    return out;
}

void SilenceTracker::configure(bool enabled, int durationMs,
                               float speechThresholdRms,
                               float silenceThresholdRms) noexcept {
    enabled_ = enabled;
    durationMs_ = durationMs;
    speechThresholdRms_ = speechThresholdRms;
    silenceThresholdRms_ = silenceThresholdRms;
    reset();
}

void SilenceTracker::reset() noexcept {
    speechDetected_ = false;
    notified_ = false;
    silentMs_ = 0;
}

bool SilenceTracker::observe(float rms, int frameMs) noexcept {
    if (!enabled_ || notified_) {
        return false;
    }
    if (rms >= speechThresholdRms_) {
        speechDetected_ = true;
        silentMs_ = 0;
        return false;
    }
    if (!speechDetected_ || rms >= silenceThresholdRms_) {
        silentMs_ = 0;
        return false;
    }
    silentMs_ += frameMs;
    if (silentMs_ < durationMs_) {
        return false;
    }
    notified_ = true;
    return true;
}

} // namespace fcitx::voice
