#pragma once

#include <cstdint>
#include <memory>
#include <string_view>

#include <fcitx/addonfactory.h>
#include <fcitx/addoninstance.h>

#include <fcitx5-dictation/asr_provider.h>
#include <fcitx5-dictation/asr_types.h>
#include <fcitx5-dictation/async_worker.h>
#include <fcitx5-dictation/ring_buffer.h>

FCITX_ADDON_DECLARE_FUNCTION(AsrProviderAddon, privacyPolicy,
                             fcitx::dictation::AsrProviderPrivacy());
FCITX_ADDON_DECLARE_FUNCTION(
    AsrProviderAddon, startSession,
    bool(const fcitx::dictation::AsrSessionParams &,
         std::shared_ptr<fcitx::dictation::PcmRingBuffer>,
         fcitx::dictation::AsrEventCallback));
FCITX_ADDON_DECLARE_FUNCTION(AsrProviderAddon, stopSession, void(uint64_t));
FCITX_ADDON_DECLARE_FUNCTION(AsrProviderAddon, cancelSession, void(uint64_t));

namespace fcitx::dictation {

inline constexpr std::string_view kAsrProviderAddonPrefix = "dictation_asr_";

/// Base Fcitx5 addon for standalone ASR provider plugins.
/// Each provider plugin owns its own ThreadReaper so worker threads and
/// provider vtables are always torn down before the plugin DSO unloads.
class AsrProviderAddon : public fcitx::AddonInstance {
public:
    AsrProviderAddon() = default;
    ~AsrProviderAddon() override;

    AsrProviderAddon(const AsrProviderAddon &) = delete;
    AsrProviderAddon &operator=(const AsrProviderAddon &) = delete;
    AsrProviderAddon(AsrProviderAddon &&) = delete;
    AsrProviderAddon &operator=(AsrProviderAddon &&) = delete;

    virtual AsrProviderPrivacy privacyPolicy() const { return {}; }

    bool startSession(const AsrSessionParams &params,
                      std::shared_ptr<PcmRingBuffer> audioBuffer,
                      AsrEventCallback callback);
    void stopSession(uint64_t sessionId);
    void cancelSession(uint64_t sessionId);

    FCITX_ADDON_EXPORT_FUNCTION(AsrProviderAddon, privacyPolicy);
    FCITX_ADDON_EXPORT_FUNCTION(AsrProviderAddon, startSession);
    FCITX_ADDON_EXPORT_FUNCTION(AsrProviderAddon, stopSession);
    FCITX_ADDON_EXPORT_FUNCTION(AsrProviderAddon, cancelSession);

protected:
    virtual std::unique_ptr<AsrProvider> createProvider(ThreadReaper &reaper) = 0;

private:
    ThreadReaper reaper_;
    std::unique_ptr<AsrProvider> activeProvider_;
    uint64_t activeSessionId_ = 0;
};

} // namespace fcitx::dictation
