#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace fcitx::voice {

/// Normalized RMS level in [0.0f, 1.0f] for S16LE PCM samples.
float computeRms(std::span<const int16_t> samples) noexcept;

/// Rolling 5-slot RMS meter shared by Classic AuxUp rendering and diagnostics.
class WaveformMeter {
public:
    static constexpr std::size_t kBarCount = 5;

    void push(float rms) noexcept;
    void reset() noexcept;
    float latest() const noexcept;
    std::string formatBars() const;

private:
    std::array<float, kBarCount> history_{};
    std::size_t writeIdx_ = 0;
};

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

} // namespace fcitx::voice
