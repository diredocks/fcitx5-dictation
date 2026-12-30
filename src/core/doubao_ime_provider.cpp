#include "core/asr_provider.h"

#include <exception>
#include <thread>
#include <utility>
#include <vector>

namespace fcitx::voice {

namespace {

/// Step 1 placeholder: drains PCM frames cleanly so microphone capture,
/// ring-buffer flow, live Classic UI RMS meter, and silence auto-stop work
/// end-to-end. Full Doubao WebSocket + Opus + Protobuf protocol is Step 2.
class DoubaoImeProvider final : public AsrProvider {
public:
    explicit DoubaoImeProvider(ThreadReaper &reaper) : reaper_(reaper) {}
    ~DoubaoImeProvider() override { cancel(); }

    void start(const AsrSessionParams &params,
               std::shared_ptr<PcmRingBuffer> audioBuffer,
               AsrEventCallback callback) override {
        if (worker_.joinable()) {
            reaper_.retire(std::move(worker_));
        }
        buffer_ = std::move(audioBuffer);
        worker_ = std::jthread([sessionId = params.session_id,
                                buffer = buffer_,
                                cb = std::move(callback)](std::stop_token st) {
            try {
                if (cb) {
                    cb(AsrEvent{sessionId, AsrEventKind::Ready, {}});
                }
                std::vector<int16_t> chunk;
                while (!st.stop_requested() && buffer) {
                    const auto status = buffer->read(
                        chunk, PcmRingBuffer::kFrameSamples10ms * 10, st);
                    if (status == PcmRingBuffer::ReadStatus::Eof) {
                        if (cb) {
                            cb(AsrEvent{sessionId, AsrEventKind::Final, {}});
                        }
                        return;
                    }
                    if (status == PcmRingBuffer::ReadStatus::Aborted) {
                        return;
                    }
                }
            } catch (const std::exception &e) {
                if (cb) {
                    cb(AsrEvent{sessionId, AsrEventKind::Error, e.what()});
                }
            } catch (...) {
                if (cb) {
                    cb(AsrEvent{sessionId, AsrEventKind::Error,
                                "Unknown Doubao provider error"});
                }
            }
        });
    }

    void stop() override {
        if (buffer_) {
            buffer_->markEof();
        }
        if (worker_.joinable()) {
            reaper_.retire(std::move(worker_));
        }
        buffer_.reset();
    }

    void cancel() override {
        if (buffer_) {
            buffer_->abort();
        }
        if (worker_.joinable()) {
            reaper_.retire(std::move(worker_));
        }
        buffer_.reset();
    }

private:
    ThreadReaper &reaper_;
    std::shared_ptr<PcmRingBuffer> buffer_;
    std::jthread worker_;
};

} // namespace

std::unique_ptr<AsrProvider> createDoubaoImeProvider(ThreadReaper &reaper) {
    return std::make_unique<DoubaoImeProvider>(reaper);
}

} // namespace fcitx::voice
