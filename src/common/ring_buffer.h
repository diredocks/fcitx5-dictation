#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <stop_token>
#include <vector>

namespace fcitx::dictation {

/// Thread-safe circular PCM buffer (16 kHz S16LE mono) for pre-connect audio
/// buffering and real-time streaming between audio capture and ASR providers.
class PcmRingBuffer {
public:
    static constexpr std::size_t kSampleRate = 16000;
    static constexpr std::size_t kChannels = 1;
    static constexpr std::size_t kFrameSamples10ms = 160; // 320 bytes @ S16LE
    static constexpr std::size_t kDefaultCapacitySamples = 30 * kSampleRate;

    enum class ReadStatus { Ok, Eof, Aborted, Timeout };

    explicit PcmRingBuffer(std::size_t capacitySamples = kDefaultCapacitySamples);
    ~PcmRingBuffer() = default;
    PcmRingBuffer(const PcmRingBuffer &) = delete;
    PcmRingBuffer &operator=(const PcmRingBuffer &) = delete;
    PcmRingBuffer(PcmRingBuffer &&) = delete;
    PcmRingBuffer &operator=(PcmRingBuffer &&) = delete;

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
    void copyToStorage(std::span<const int16_t> samples) noexcept;
    std::size_t copyFromStorage(std::span<int16_t> dst,
                                std::size_t maxSamples) noexcept;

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

} // namespace fcitx::dictation
