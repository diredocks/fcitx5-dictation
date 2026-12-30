#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace fcitx::voice {

/// Joins retired worker threads off the Fcitx5 main loop so stop/cancel never
/// blocks the UI thread, while joining all remaining threads in its destructor
/// before plugin unload.
class ThreadReaper {
public:
    ThreadReaper();
    ~ThreadReaper();

    ThreadReaper(const ThreadReaper &) = delete;
    ThreadReaper &operator=(const ThreadReaper &) = delete;
    ThreadReaper(ThreadReaper &&) = delete;
    ThreadReaper &operator=(ThreadReaper &&) = delete;

    void retire(std::jthread &&thread);

private:
    void run(std::stop_token st);

    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::jthread> pending_;
    bool shuttingDown_ = false;
    std::jthread reaper_;
};

/// Thread-safe circular PCM buffer (16 kHz S16LE mono) for pre-connect audio
/// buffering and real-time streaming between PulseCapture and ASR providers.
class PcmRingBuffer {
public:
    static constexpr std::size_t kSampleRate = 16000;
    static constexpr std::size_t kChannels = 1;
    static constexpr std::size_t kFrameSamples10ms = 160; // 320 bytes @ S16LE
    static constexpr std::size_t kDefaultCapacitySamples = 30 * kSampleRate;

    enum class ReadStatus { Ok, Eof, Aborted, Timeout };

    explicit PcmRingBuffer(std::size_t capacitySamples = kDefaultCapacitySamples);

    /// Writes samples into the circular buffer. Overwrites oldest unread
    /// samples when full so recent speech is preserved.
    void write(std::span<const int16_t> samples);

    /// Reads up to maxSamples when available. Returns Eof only after markEof()
    /// and all buffered samples have been drained.
    ReadStatus read(std::vector<int16_t> &out, std::size_t maxSamples,
                    std::stop_token st,
                    std::chrono::milliseconds timeout = std::chrono::milliseconds(200));

    /// Waits until dst.size() samples are available or EOF is reached (draining
    /// any trailing partial frame). Ideal for fixed 10ms (160-sample) framing.
    ReadStatus readFrame(std::span<int16_t> dst, std::size_t &samplesRead,
                         std::stop_token st,
                         std::chrono::milliseconds timeout = std::chrono::milliseconds(200));

    /// Non-blocking flush of all currently buffered samples.
    std::vector<int16_t> drainAll();

    void markEof();
    void abort();

    std::size_t available() const;
    std::size_t droppedSamples() const;
    std::size_t capacity() const noexcept { return capacity_; }

private:
    const std::size_t capacity_;
    std::vector<int16_t> storage_;
    mutable std::mutex mutex_;
    std::condition_variable_any cv_;
    std::size_t head_ = 0;
    std::size_t size_ = 0;
    std::size_t droppedSamples_ = 0;
    bool eof_ = false;
    bool aborted_ = false;
};

/// Normalized RMS level in [0.0f, 1.0f] for S16LE PCM samples.
float computeRms(std::span<const int16_t> samples) noexcept;

/// Abstract frame reader so PulseCapture can be tested deterministically
/// without requiring a live PulseAudio/PipeWire daemon.
class AudioCaptureBackend {
public:
    virtual ~AudioCaptureBackend() = default;
    virtual bool readFrame(std::span<int16_t> frame, std::string &error) = 0;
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
    std::function<void(uint64_t sessionId, std::string error)> onError;
};

/// Captures 16 kHz S16LE mono audio on a background std::jthread using
/// libpulse-simple (or an injected AudioStreamFactory), writing into a
/// PcmRingBuffer and reporting RMS levels and post-speech silence timeouts.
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
    void stop();
    void cancel();

private:
    ThreadReaper &reaper_;
    AudioStreamFactory factory_;
    std::shared_ptr<PcmRingBuffer> buffer_;
    std::jthread worker_;
};

} // namespace fcitx::voice
