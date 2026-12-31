#include <fcitx5-dictation/asr_provider.h>

#include <utility>

namespace fcitx::dictation {

StreamingAsrBase::StreamingAsrBase(ThreadReaper &reaper) : worker_(reaper) {}

StreamingAsrBase::~StreamingAsrBase() {
    cancel();
}

void StreamingAsrBase::start(const AsrSessionParams &params,
                             std::shared_ptr<PcmRingBuffer> audioBuffer,
                             AsrEventCallback callback) {
    buffer_ = std::move(audioBuffer);
    const uint64_t sessionId = params.session_id;
    auto onErrorCb = callback;
    auto task = [this, params, buffer = buffer_,
                 callback = std::move(callback)](std::stop_token st) {
        if (!buffer) {
            return;
        }
        runSession(params, *buffer, callback, std::move(st));
    };
    auto onError = [sessionId, onErrorCb = std::move(onErrorCb)](std::string err) {
        if (onErrorCb) {
            onErrorCb(
                AsrEvent{sessionId, AsrEventKind::Error, std::move(err)});
        }
    };
    worker_.start(std::move(task), std::move(onError));
}

void StreamingAsrBase::stop() {
    if (buffer_) {
        buffer_->markEof();
    }
}

void StreamingAsrBase::cancel() {
    if (buffer_) {
        buffer_->abort();
    }
    worker_.stop();
    buffer_.reset();
}

} // namespace fcitx::dictation
