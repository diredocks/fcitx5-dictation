#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <fcitx-utils/event.h>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/handlertable.h>
#include <fcitx-utils/trackableobject.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addoninstance.h>
#include <fcitx/event.h>
#include <fcitx/instance.h>

#include "addon/capsule_proxy.h"
#include "addon/config.h"
#include "addon/hotkey_tracker.h"
#include "asr/asr_provider.h"
#include "audio/pulse_capture.h"
#include "audio/rms.h"
#include "common/async_worker.h"
#include "common/ring_buffer.h"

namespace fcitx::voice {

enum class WorkerEventKind {
    Level,
    SilenceTimeout,
    CaptureStopped,
    Ready,
    Partial,
    Final,
    Error,
};

struct WorkerEvent {
    uint64_t session_id = 0;
    WorkerEventKind kind = WorkerEventKind::Ready;
    std::string text;
    float rms = 0.0f;
};

class VoiceAddon final : public fcitx::AddonInstance {
public:
    explicit VoiceAddon(fcitx::Instance *instance,
                        AudioStreamFactory audioFactory = {},
                        AsrProviderFactory asrFactory = {});
    ~VoiceAddon() override;

    VoiceAddon(const VoiceAddon &) = delete;
    VoiceAddon &operator=(const VoiceAddon &) = delete;

    void reloadConfig() override;
    void save() override;
    const fcitx::Configuration *getConfig() const override { return &config_; }
    void setConfig(const fcitx::RawConfig &config) override;

    void handleKeyEvent(fcitx::KeyEvent &event);
    void handleFocusIn(fcitx::InputContext *ic);
    void handleFocusOut(fcitx::InputContext *ic);
    void handleReset(fcitx::InputContext *ic);

    const VoiceConfig &config() const noexcept { return config_; }
    bool isRecording() const noexcept {
        return state_ == SessionPhase::Recording;
    }
    bool isFinalizing() const noexcept {
        return state_ == SessionPhase::Finalizing;
    }
    uint64_t activeSessionId() const noexcept { return activeSessionId_; }

private:
    void startRecording(fcitx::InputContext *ic);
    void stopRecording(bool withTailDelay = true);
    void cancelRecording();
    void finishSession(const std::string &commitText);
    void failSession(const std::string &errorText);

    void postWorkerEvent(WorkerEvent event);
    void handleWorkerEvent(const WorkerEvent &event);

    void updateUI(fcitx::InputContext *ic);
    void clearUI(fcitx::InputContext *ic);
    fcitx::InputContext *resolveTargetIC() const;
    bool useCapsuleUI() const noexcept;

    fcitx::Instance *instance_;
    VoiceConfig config_;
    fcitx::EventDispatcher dispatcher_;
    std::shared_ptr<bool> aliveToken_;

    ThreadReaper reaper_;
    PulseCapture capture_;
    AsrProviderFactory asrFactory_;
    std::unique_ptr<AsrProvider> activeProvider_;
    std::shared_ptr<PcmRingBuffer> activeBuffer_;
    CapsuleProxy capsuleProxy_;
    HotkeyTracker hotkeys_;
    float latestRms_ = 0.0f;

    std::vector<std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>>>
        eventHandlers_;
    std::unique_ptr<fcitx::EventSourceTime> finalizeTimer_;

    fcitx::TrackableObjectReference<fcitx::InputContext> activeIC_;
    fcitx::TrackableObjectReference<fcitx::InputContext> lastFocusedIC_;

    SessionPhase state_ = SessionPhase::Idle;
    uint64_t nextSessionId_ = 1;
    uint64_t activeSessionId_ = 0;
    std::string partialText_;
};

class VoiceAddonFactory final : public fcitx::AddonFactory {
public:
    fcitx::AddonInstance *create(fcitx::AddonManager *manager) override;
};

} // namespace fcitx::voice
