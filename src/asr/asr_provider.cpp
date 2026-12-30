#include "asr/asr_provider.h"

#include <utility>

namespace fcitx::voice {

StreamingAsrBase::StreamingAsrBase(ThreadReaper &reaper) : worker_(reaper) {}

StreamingAsrBase::~StreamingAsrBase() {
    cancel();
}

void StreamingAsrBase::start(const AsrSessionParams &params,
                             std::shared_ptr<PcmRingBuffer> audioBuffer,
                             AsrEventCallback callback) {
    buffer_ = std::move(audioBuffer);
    const uint64_t sessionId = params.session_id;
    auto task = [this, params, buffer = buffer_, callback](std::stop_token st) {
        if (!buffer) {
            return;
        }
        runSession(params, *buffer, callback, st);
    };
    auto onError = [sessionId, callback](std::string err) {
        if (callback) {
            callback(AsrEvent{sessionId, AsrEventKind::Error, std::move(err)});
        }
    };
    worker_.start(std::move(task), std::move(onError));
}

void StreamingAsrBase::stop() {
    if (buffer_) {
        buffer_->markEof();
    }
    worker_.stop();
    buffer_.reset();
}

void StreamingAsrBase::cancel() {
    if (buffer_) {
        buffer_->abort();
    }
    worker_.stop();
    buffer_.reset();
}

std::unique_ptr<AsrProvider> createAsrProvider(AsrEngine engine,
                                               ThreadReaper &reaper) {
    switch (engine) {
    case AsrEngine::DoubaoIme:
        return createDoubaoImeProvider(reaper);
    case AsrEngine::AgyCli:
        return createAgyCliProvider(reaper);
    }
    return createDoubaoImeProvider(reaper);
}

} // namespace fcitx::voice
