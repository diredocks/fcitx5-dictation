#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

#include <fcitx5-dictation/async_worker.h>
#include <fcitx5-dictation/ring_buffer.h>

namespace fcitx::dictation {

/// Abstract frame reader so PulseCapture can be tested deterministically
/// without requiring a live PulseAudio/PipeWire daemon.
class AudioCaptureBackend {
public:
    virtual ~AudioCaptureBackend() = default;
    AudioCaptureBackend(const AudioCaptureBackend &) = delete;
    AudioCaptureBackend &operator=(const AudioCaptureBackend &) = delete;
    AudioCaptureBackend(AudioCaptureBackend &&) = delete;
    AudioCaptureBackend &operator=(AudioCaptureBackend &&) = delete;

    virtual bool readFrame(std::span<int16_t> frame, std::string &error) = 0;

protected:
    AudioCaptureBackend() = default;
};

using AudioStreamFactory =
    std::function<std::unique_ptr<AudioCaptureBackend>(std::string &error)>;

AudioStreamFactory makePulseSimpleStreamFactory();

struct CaptureOptions {
    bool silenceAutoStop = false;
    int silenceDurationMs = 2000;
    float speechThresholdRms = 0.025f;
    float silenceThresholdRms = 0.015f;
};

struct CaptureCallbacks {
    std::function<void(uint64_t sessionId, float rms)> onLevel;
    std::function<void(uint64_t sessionId)> onSilenceTimeout;
    std::function<void(uint64_t sessionId)> onStopped;
    std::function<void(uint64_t sessionId, std::string error)> onError;
};

/// Captures 16 kHz S16LE mono audio on a managed AsyncWorker using
/// libpulse-simple (or an injected AudioStreamFactory), writing into a
/// shared PcmRingBuffer and emitting RMS levels and silence timeouts.
class PulseCapture {
public:
    explicit PulseCapture(ThreadReaper &reaper,
                          AudioStreamFactory factory = {});
    ~PulseCapture();

    PulseCapture(const PulseCapture &) = delete;
    PulseCapture &operator=(const PulseCapture &) = delete;
    PulseCapture(PulseCapture &&) = delete;
    PulseCapture &operator=(PulseCapture &&) = delete;

    void start(uint64_t sessionId, std::shared_ptr<PcmRingBuffer> buffer,
               CaptureOptions options, CaptureCallbacks callbacks);
    /// Stops recording. When tailMs > 0, drains that many milliseconds of
    /// trailing 10ms frames before marking the buffer EOF and invoking onStopped.
    void stop(int tailMs = 0);
    void cancel();

private:
    AsyncWorker worker_;
    AudioStreamFactory factory_;
    std::shared_ptr<PcmRingBuffer> buffer_;
    std::shared_ptr<std::atomic<int>> tailFrames_;
};

} // namespace fcitx::dictation
