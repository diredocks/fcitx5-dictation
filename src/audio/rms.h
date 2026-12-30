#pragma once

#include <cstdint>
#include <span>

namespace fcitx::dictation {

/// Normalized RMS level in [0.0f, 1.0f] for S16LE PCM samples.
float computeRms(std::span<const int16_t> samples) noexcept;

/// Tracks post-speech silence duration and fires once when silence exceeds the
/// configured timeout threshold.
class SilenceTracker {
public:
    void configure(bool enabled, int durationMs,
                   float speechThresholdRms = 0.025f,
                   float silenceThresholdRms = 0.015f) noexcept;
    void reset() noexcept;

    /// Returns true once when post-speech silence reaches durationMs.
    bool observe(float rms, int frameMs) noexcept;

private:
    bool enabled_ = false;
    int durationMs_ = 2000;
    float speechThresholdRms_ = 0.025f;
    float silenceThresholdRms_ = 0.015f;
    bool speechDetected_ = false;
    bool notified_ = false;
    int silentMs_ = 0;
};

} // namespace fcitx::dictation
