#include "core/pulse_capture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <exception>
#include <utility>

#include <pulse/error.h>
#include <pulse/sample.h>
#include <pulse/simple.h>

namespace fcitx::voice {

namespace {

class PulseSimpleBackend final : public AudioCaptureBackend {
public:
    static std::unique_ptr<PulseSimpleBackend> open(std::string &error) {
        pa_sample_spec ss{};
        ss.format = PA_SAMPLE_S16LE;
        ss.rate = static_cast<uint32_t>(PcmRingBuffer::kSampleRate);
        ss.channels = static_cast<uint8_t>(PcmRingBuffer::kChannels);

        pa_buffer_attr attr{};
        attr.maxlength = static_cast<uint32_t>(-1);
        attr.tlength = static_cast<uint32_t>(-1);
        attr.prebuf = static_cast<uint32_t>(-1);
        attr.minreq = static_cast<uint32_t>(-1);
        // 10ms mono S16LE fragment = 160 samples * 2 bytes = 320 bytes.
        attr.fragsize =
            static_cast<uint32_t>(PcmRingBuffer::kFrameSamples10ms * sizeof(int16_t));

        int paError = 0;
        pa_simple *stream = pa_simple_new(
            nullptr, "Fcitx5 Dictation", PA_STREAM_RECORD, nullptr,
            "Voice Input", &ss, nullptr, &attr, &paError);
        if (!stream) {
            const char *msg = pa_strerror(paError);
            error = (msg && *msg) ? std::string(msg)
                                  : std::string("failed to open PulseAudio stream");
            return nullptr;
        }
        return std::unique_ptr<PulseSimpleBackend>(
            new PulseSimpleBackend(stream));
    }

    ~PulseSimpleBackend() override {
        if (stream_) {
            pa_simple_free(stream_);
            stream_ = nullptr;
        }
    }

    bool readFrame(std::span<int16_t> frame, std::string &error) override {
        if (!stream_) {
            error = "PulseAudio stream is closed";
            return false;
        }
        int paError = 0;
        if (pa_simple_read(stream_, frame.data(),
                           frame.size() * sizeof(int16_t), &paError) < 0) {
            const char *msg = pa_strerror(paError);
            error = (msg && *msg) ? std::string(msg)
                                  : std::string("PulseAudio read failed");
            return false;
        }
        return true;
    }

private:
    explicit PulseSimpleBackend(pa_simple *stream) : stream_(stream) {}
    pa_simple *stream_ = nullptr;
};

} // namespace

// --- ThreadReaper ---

ThreadReaper::ThreadReaper()
    : reaper_([this](std::stop_token st) { run(st); }) {}

ThreadReaper::~ThreadReaper() {
    {
        std::scoped_lock lock(mutex_);
        shuttingDown_ = true;
    }
    cv_.notify_all();
    if (reaper_.joinable()) {
        reaper_.join();
    }
}

void ThreadReaper::retire(std::jthread &&thread) {
    if (!thread.joinable()) {
        return;
    }
    thread.request_stop();
    {
        std::scoped_lock lock(mutex_);
        pending_.push_back(std::move(thread));
    }
    cv_.notify_one();
}

void ThreadReaper::run(std::stop_token) {
    while (true) {
        std::jthread current;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return shuttingDown_ || !pending_.empty(); });
            if (pending_.empty()) {
                return;
            }
            current = std::move(pending_.front());
            pending_.pop_front();
        }
        if (current.joinable()) {
            current.join();
        }
    }
}

// --- PcmRingBuffer ---

PcmRingBuffer::PcmRingBuffer(std::size_t capacitySamples)
    : capacity_(capacitySamples > 0 ? capacitySamples : kDefaultCapacitySamples),
      storage_(capacity_) {}

void PcmRingBuffer::write(std::span<const int16_t> samples) {
    if (samples.empty()) {
        return;
    }
    {
        std::scoped_lock lock(mutex_);
        if (eof_ || aborted_) {
            return;
        }

        // If the incoming chunk is larger than the entire ring buffer, keep
        // only the newest capacity_ samples.
        if (samples.size() >= capacity_) {
            droppedSamples_ += size_ + (samples.size() - capacity_);
            const std::size_t offset = samples.size() - capacity_;
            std::memcpy(storage_.data(), samples.data() + offset,
                        capacity_ * sizeof(int16_t));
            head_ = 0;
            size_ = capacity_;
        } else {
            if (size_ + samples.size() > capacity_) {
                const std::size_t drop = (size_ + samples.size()) - capacity_;
                head_ = (head_ + drop) % capacity_;
                size_ -= drop;
                droppedSamples_ += drop;
            }

            const std::size_t writePos = (head_ + size_) % capacity_;
            const std::size_t first = std::min(samples.size(), capacity_ - writePos);
            std::memcpy(storage_.data() + writePos, samples.data(),
                        first * sizeof(int16_t));
            const std::size_t second = samples.size() - first;
            if (second > 0) {
                std::memcpy(storage_.data(), samples.data() + first,
                            second * sizeof(int16_t));
            }
            size_ += samples.size();
        }
    }
    cv_.notify_all();
}

PcmRingBuffer::ReadStatus PcmRingBuffer::read(
    std::vector<int16_t> &out, std::size_t maxSamples, std::stop_token st,
    std::chrono::milliseconds timeout) {
    out.clear();
    if (maxSamples == 0) {
        return ReadStatus::Ok;
    }

    std::unique_lock lock(mutex_);
    const bool ready = cv_.wait_for(lock, st, timeout, [this] {
        return aborted_ || size_ > 0 || eof_;
    });

    if (aborted_) {
        return ReadStatus::Aborted;
    }
    if (size_ > 0) {
        const std::size_t toRead = std::min(maxSamples, size_);
        out.resize(toRead);
        const std::size_t first = std::min(toRead, capacity_ - head_);
        std::memcpy(out.data(), storage_.data() + head_,
                    first * sizeof(int16_t));
        const std::size_t second = toRead - first;
        if (second > 0) {
            std::memcpy(out.data() + first, storage_.data(),
                        second * sizeof(int16_t));
        }
        head_ = (head_ + toRead) % capacity_;
        size_ -= toRead;
        return ReadStatus::Ok;
    }
    if (eof_) {
        return ReadStatus::Eof;
    }
    if (!ready || st.stop_requested()) {
        return ReadStatus::Timeout;
    }
    return ReadStatus::Timeout;
}

PcmRingBuffer::ReadStatus PcmRingBuffer::readFrame(
    std::span<int16_t> dst, std::size_t &samplesRead, std::stop_token st,
    std::chrono::milliseconds timeout) {
    samplesRead = 0;
    if (dst.empty()) {
        return ReadStatus::Ok;
    }

    std::unique_lock lock(mutex_);
    const bool ready = cv_.wait_for(lock, st, timeout, [this, need = dst.size()] {
        return aborted_ || size_ >= need || eof_;
    });

    if (aborted_) {
        return ReadStatus::Aborted;
    }
    if (size_ >= dst.size() || (eof_ && size_ > 0)) {
        const std::size_t toRead = std::min(dst.size(), size_);
        const std::size_t first = std::min(toRead, capacity_ - head_);
        std::memcpy(dst.data(), storage_.data() + head_,
                    first * sizeof(int16_t));
        const std::size_t second = toRead - first;
        if (second > 0) {
            std::memcpy(dst.data() + first, storage_.data(),
                        second * sizeof(int16_t));
        }
        head_ = (head_ + toRead) % capacity_;
        size_ -= toRead;
        samplesRead = toRead;
        return ReadStatus::Ok;
    }
    if (eof_) {
        return ReadStatus::Eof;
    }
    if (!ready || st.stop_requested()) {
        return ReadStatus::Timeout;
    }
    return ReadStatus::Timeout;
}

std::vector<int16_t> PcmRingBuffer::drainAll() {
    std::scoped_lock lock(mutex_);
    std::vector<int16_t> out(size_);
    if (size_ > 0) {
        const std::size_t first = std::min(size_, capacity_ - head_);
        std::memcpy(out.data(), storage_.data() + head_,
                    first * sizeof(int16_t));
        const std::size_t second = size_ - first;
        if (second > 0) {
            std::memcpy(out.data() + first, storage_.data(),
                        second * sizeof(int16_t));
        }
        head_ = (head_ + size_) % capacity_;
        size_ = 0;
    }
    return out;
}

void PcmRingBuffer::markEof() {
    {
        std::scoped_lock lock(mutex_);
        eof_ = true;
    }
    cv_.notify_all();
}

void PcmRingBuffer::abort() {
    {
        std::scoped_lock lock(mutex_);
        aborted_ = true;
        eof_ = true;
    }
    cv_.notify_all();
}

std::size_t PcmRingBuffer::available() const {
    std::scoped_lock lock(mutex_);
    return size_;
}

std::size_t PcmRingBuffer::droppedSamples() const {
    std::scoped_lock lock(mutex_);
    return droppedSamples_;
}

// --- RMS ---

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

// --- PulseCapture ---

AudioStreamFactory makePulseSimpleStreamFactory() {
    return [](std::string &error) -> std::unique_ptr<AudioCaptureBackend> {
        return PulseSimpleBackend::open(error);
    };
}

PulseCapture::PulseCapture(ThreadReaper &reaper, AudioStreamFactory factory)
    : reaper_(reaper),
      factory_(factory ? std::move(factory) : makePulseSimpleStreamFactory()) {}

PulseCapture::~PulseCapture() {
    cancel();
}

void PulseCapture::start(uint64_t sessionId,
                         std::shared_ptr<PcmRingBuffer> buffer,
                         CaptureOptions options, CaptureCallbacks callbacks) {
    if (worker_.joinable()) {
        reaper_.retire(std::move(worker_));
    }
    buffer_ = std::move(buffer);

    worker_ = std::jthread([sessionId, buffer = buffer_, factory = factory_,
                            options, callbacks = std::move(callbacks)](
                               std::stop_token st) {
        try {
            std::string error;
            auto backend = factory(error);
            if (!backend) {
                if (buffer) {
                    buffer->abort();
                }
                if (!st.stop_requested() && callbacks.onError) {
                    callbacks.onError(sessionId, error.empty()
                                                     ? "Failed to open audio stream"
                                                     : error);
                }
                return;
            }

            std::array<int16_t, PcmRingBuffer::kFrameSamples10ms> frame{};
            float smoothedRms = 0.0f;
            int frameCount = 0;
            bool speechDetected = false;
            bool silenceNotified = false;
            int silentMs = 0;
            constexpr int kFrameMs = 10;

            while (!st.stop_requested()) {
                if (!backend->readFrame(frame, error)) {
                    if (st.stop_requested()) {
                        break;
                    }
                    if (buffer) {
                        buffer->abort();
                    }
                    if (callbacks.onError) {
                        callbacks.onError(sessionId, error.empty()
                                                         ? "Audio read error"
                                                         : error);
                    }
                    return;
                }

                if (buffer) {
                    buffer->write(frame);
                }

                const float rms = computeRms(frame);
                smoothedRms = smoothedRms * 0.6f + rms * 0.4f;
                ++frameCount;

                if (frameCount % 3 == 0 && callbacks.onLevel &&
                    !st.stop_requested()) {
                    callbacks.onLevel(sessionId, smoothedRms);
                }

                if (options.silenceAutoStop && !silenceNotified) {
                    if (rms >= options.speechThresholdRms) {
                        speechDetected = true;
                        silentMs = 0;
                    } else if (speechDetected &&
                               rms < options.silenceThresholdRms) {
                        silentMs += kFrameMs;
                        if (silentMs >= options.silenceDurationMs) {
                            silenceNotified = true;
                            if (callbacks.onSilenceTimeout &&
                                !st.stop_requested()) {
                                callbacks.onSilenceTimeout(sessionId);
                            }
                        }
                    } else if (speechDetected) {
                        silentMs = 0;
                    }
                }
            }

            if (buffer) {
                buffer->markEof();
            }
        } catch (const std::exception &e) {
            if (buffer) {
                buffer->abort();
            }
            if (callbacks.onError) {
                callbacks.onError(sessionId, e.what());
            }
        } catch (...) {
            if (buffer) {
                buffer->abort();
            }
            if (callbacks.onError) {
                callbacks.onError(sessionId, "Unknown audio capture error");
            }
        }
    });
}

void PulseCapture::stop() {
    buffer_.reset();
    if (worker_.joinable()) {
        reaper_.retire(std::move(worker_));
    }
}

void PulseCapture::cancel() {
    if (buffer_) {
        buffer_->abort();
        buffer_.reset();
    }
    if (worker_.joinable()) {
        reaper_.retire(std::move(worker_));
    }
}

} // namespace fcitx::voice
