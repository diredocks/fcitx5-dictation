#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "audio/pulse_capture.h"

namespace fcitx::dictation::test {

class FakeAudioBackend final : public AudioCaptureBackend {
public:
    explicit FakeAudioBackend(std::vector<int16_t> amplitudeSchedule)
        : schedule_(std::move(amplitudeSchedule)) {}

    bool readFrame(std::span<int16_t> frame, std::string &) override {
        const int16_t amp =
            idx_ < schedule_.size() ? schedule_[idx_++] : int16_t{0};
        for (std::size_t i = 0; i < frame.size(); ++i) {
            frame[i] = (i % 2 == 0) ? amp : static_cast<int16_t>(-amp);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return true;
    }

private:
    std::vector<int16_t> schedule_;
    std::size_t idx_ = 0;
};

} // namespace fcitx::dictation::test
