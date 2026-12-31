#include <fcitx5-dictation/asr_addon.h>

#include <utility>

namespace fcitx::dictation {

AsrProviderAddon::~AsrProviderAddon() {
    if (activeProvider_) {
        activeProvider_->cancel();
        activeProvider_.reset();
    }
    activeSessionId_ = 0;
    reaper_.shutdown();
}

bool AsrProviderAddon::startSession(const AsrSessionParams &params,
                                    std::shared_ptr<PcmRingBuffer> audioBuffer,
                                    AsrEventCallback callback) {
    if (activeProvider_) {
        activeProvider_->cancel();
        activeProvider_.reset();
    }
    activeSessionId_ = 0;
    auto provider = createProvider(reaper_);
    if (!provider) {
        return false;
    }
    activeSessionId_ = params.session_id;
    activeProvider_ = std::move(provider);
    activeProvider_->start(params, std::move(audioBuffer), std::move(callback));
    return true;
}

void AsrProviderAddon::stopSession(uint64_t sessionId) {
    if (activeProvider_ && activeSessionId_ == sessionId) {
        activeProvider_->stop();
    }
}

void AsrProviderAddon::cancelSession(uint64_t sessionId) {
    if (activeProvider_ && activeSessionId_ == sessionId) {
        activeProvider_->cancel();
        activeProvider_.reset();
        activeSessionId_ = 0;
    }
}

} // namespace fcitx::dictation
