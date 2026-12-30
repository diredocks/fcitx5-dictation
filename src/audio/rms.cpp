#include "audio/rms.h"

#include <algorithm>
#include <cmath>

namespace fcitx::dictation {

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

} // namespace fcitx::dictation
