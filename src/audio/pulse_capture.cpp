#include "audio/pulse_capture.h"

#include <array>
#include <utility>

#include <pulse/error.h>
#include <pulse/sample.h>
#include <pulse/simple.h>

#include "audio/rms.h"

namespace fcitx::dictation {

namespace {

constexpr int kFrameMs = 10;
constexpr int kLevelEmitEveryFrames = 3; // 30ms

struct PaSimpleDeleter {
    void operator()(pa_simple *s) const noexcept { pa_simple_free(s); }
};

using UniquePaSimple = std::unique_ptr<pa_simple, PaSimpleDeleter>;

class PulseSimpleBackend final : public AudioCaptureBackend {
public:
    explicit PulseSimpleBackend(UniquePaSimple stream)
        : stream_(std::move(stream)) {}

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
        attr.fragsize = static_cast<uint32_t>(
            PcmRingBuffer::kFrameSamples10ms * sizeof(int16_t));

        int paError = 0;
        UniquePaSimple stream(pa_simple_new(
            nullptr, "Fcitx5 Dictation", PA_STREAM_RECORD, nullptr,
            "Voice Input", &ss, nullptr, &attr, &paError));
        if (!stream) {
            const char *msg = pa_strerror(paError);
            error = (msg && *msg) ? std::string(msg)
                                  : std::string("failed to open PulseAudio stream");
            return nullptr;
        }
        return std::make_unique<PulseSimpleBackend>(std::move(stream));
    }

    bool readFrame(std::span<int16_t> frame, std::string &error) override {
        if (!stream_) {
            error = "PulseAudio stream is closed";
            return false;
        }
        int paError = 0;
        if (pa_simple_read(stream_.get(), frame.data(),
                           frame.size() * sizeof(int16_t), &paError) < 0) {
            const char *msg = pa_strerror(paError);
            error = (msg && *msg) ? std::string(msg)
                                  : std::string("PulseAudio read failed");
            return false;
        }
        return true;
    }

private:
    UniquePaSimple stream_;
};

void reportError(const std::shared_ptr<PcmRingBuffer> &buffer,
                 const CaptureCallbacks &callbacks, uint64_t sessionId,
                 const std::stop_token &st, std::string message) {
    if (buffer) {
        buffer->abort();
    }
    if (!st.stop_requested() && callbacks.onError) {
        callbacks.onError(sessionId, std::move(message));
    }
}

void runCaptureLoop(uint64_t sessionId,
                    const std::shared_ptr<PcmRingBuffer> &buffer,
                    const std::shared_ptr<std::atomic<int>> &tailFrames,
                    const AudioStreamFactory &factory,
                    const CaptureOptions &options,
                    const CaptureCallbacks &callbacks,
                    const std::stop_token &st) {
    std::string error;
    auto backend = factory(error);
    if (!backend) {
        reportError(buffer, callbacks, sessionId, st,
                    error.empty() ? "Failed to open audio stream" : error);
        return;
    }

    std::array<int16_t, PcmRingBuffer::kFrameSamples10ms> frame{};
    SilenceTracker silence;
    silence.configure(options.silenceAutoStop, options.silenceDurationMs,
                      options.speechThresholdRms, options.silenceThresholdRms);
    float smoothedRms = 0.0f;
    int frameCount = 0;

    while (!st.stop_requested()) {
        const int remaining =
            tailFrames ? tailFrames->load(std::memory_order_acquire) : -1;
        if (remaining == 0) {
            break;
        }
        if (!backend->readFrame(frame, error)) {
            if (st.stop_requested()) {
                break;
            }
            reportError(buffer, callbacks, sessionId, st,
                        error.empty() ? "Audio read error" : error);
            return;
        }

        if (buffer) {
            buffer->write(frame);
        }

        if (remaining > 0) {
            tailFrames->fetch_sub(1, std::memory_order_acq_rel);
            continue;
        }

        const float rms = computeRms(frame);
        smoothedRms = smoothedRms * 0.6f + rms * 0.4f;
        if (++frameCount % kLevelEmitEveryFrames == 0 && callbacks.onLevel &&
            !st.stop_requested()) {
            callbacks.onLevel(sessionId, smoothedRms);
        }

        if (silence.observe(rms, kFrameMs) && callbacks.onSilenceTimeout &&
            !st.stop_requested()) {
            callbacks.onSilenceTimeout(sessionId);
        }
    }

    if (buffer) {
        buffer->markEof();
    }
    if (!st.stop_requested() && callbacks.onStopped) {
        callbacks.onStopped(sessionId);
    }
}

} // namespace

AudioStreamFactory makePulseSimpleStreamFactory() {
    return [](std::string &error) -> std::unique_ptr<AudioCaptureBackend> {
        return PulseSimpleBackend::open(error);
    };
}

PulseCapture::PulseCapture(ThreadReaper &reaper, AudioStreamFactory factory)
    : worker_(reaper),
      factory_(factory ? std::move(factory) : makePulseSimpleStreamFactory()) {}

PulseCapture::~PulseCapture() {
    cancel();
}

void PulseCapture::start(uint64_t sessionId,
                         std::shared_ptr<PcmRingBuffer> buffer,
                         CaptureOptions options, CaptureCallbacks callbacks) {
    buffer_ = std::move(buffer);
    tailFrames_ = std::make_shared<std::atomic<int>>(-1);
    auto onErrorCb = callbacks.onError;
    auto task = [sessionId, buf = buffer_, tail = tailFrames_,
                 factory = factory_, options,
                 callbacks = std::move(callbacks)](std::stop_token st) {
        runCaptureLoop(sessionId, buf, tail, factory, options, callbacks, st);
    };
    auto onError = [sessionId, buf = buffer_,
                    onErrorCb = std::move(onErrorCb)](std::string err) {
        if (buf) {
            buf->abort();
        }
        if (onErrorCb) {
            onErrorCb(sessionId, std::move(err));
        }
    };
    worker_.start(std::move(task), std::move(onError));
}

void PulseCapture::stop(int tailMs) {
    if (tailMs > 0 && tailFrames_) {
        const int frames = (tailMs + kFrameMs - 1) / kFrameMs;
        tailFrames_->store(frames, std::memory_order_release);
        return;
    }
    if (tailFrames_) {
        tailFrames_->store(0, std::memory_order_release);
        tailFrames_.reset();
    }
    if (buffer_) {
        buffer_->markEof();
        buffer_.reset();
    }
    worker_.stop();
}

void PulseCapture::cancel() {
    if (tailFrames_) {
        tailFrames_->store(0, std::memory_order_release);
        tailFrames_.reset();
    }
    if (buffer_) {
        buffer_->abort();
        buffer_.reset();
    }
    worker_.stop();
}

} // namespace fcitx::dictation
