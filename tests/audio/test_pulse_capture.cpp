#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "audio/pulse_capture.h"
#include <fcitx5-dictation/async_worker.h>
#include <fcitx5-dictation/ring_buffer.h>
#include "support/fake_audio_backend.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::test;

TEST_CASE("PulseCapture emits RMS levels and single silence timeout",
          "[audio][pulse_capture]") {
    ThreadReaper reaper;
    std::vector<int16_t> schedule;
    for (int i = 0; i < 6; ++i) {
        schedule.push_back(4000);
    }
    for (int i = 0; i < 15; ++i) {
        schedule.push_back(0);
    }

    auto buffer = std::make_shared<PcmRingBuffer>();
    std::atomic<int> levels{0};
    std::atomic<int> timeouts{0};
    std::atomic<int> errors{0};

    PulseCapture capture(reaper, [schedule](std::string &) {
        return std::make_unique<FakeAudioBackend>(schedule);
    });
    CaptureOptions opts;
    opts.silenceAutoStop = true;
    opts.silenceDurationMs = 80;
    CaptureCallbacks cbs;
    cbs.onLevel = [&](uint64_t, float) { levels.fetch_add(1); };
    cbs.onSilenceTimeout = [&](uint64_t) { timeouts.fetch_add(1); };
    cbs.onError = [&](uint64_t, std::string) { errors.fetch_add(1); };

    capture.start(42, buffer, opts, std::move(cbs));
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    capture.stop();

    CHECK(levels.load() > 0);
    CHECK(timeouts.load() == 1);
    CHECK(errors.load() == 0);
}

TEST_CASE("PulseCapture::stop drains tail frames, marks EOF, and notifies once",
          "[audio][pulse_capture]") {
    ThreadReaper reaper;
    auto tailBuf = std::make_shared<PcmRingBuffer>();
    std::atomic<int> stopped{0};
    PulseCapture tailCapture(reaper, [](std::string &) {
        return std::make_unique<FakeAudioBackend>(
            std::vector<int16_t>(20, 1000));
    });
    CaptureCallbacks tailCbs;
    tailCbs.onStopped = [&](uint64_t) { stopped.fetch_add(1); };
    tailCapture.start(9, tailBuf, CaptureOptions{}, std::move(tailCbs));
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const std::size_t before = tailBuf->available();
    tailCapture.stop(50); // 5 frames = 800 samples

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (stopped.load() == 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    CHECK(stopped.load() == 1);
    CHECK(tailBuf->available() >= before + 5 * PcmRingBuffer::kFrameSamples10ms);

    tailBuf->drainAll();
    std::vector<int16_t> probe;
    std::stop_source ss;
    CHECK(tailBuf->read(probe, 1, ss.get_token()) ==
          PcmRingBuffer::ReadStatus::Eof);
}
