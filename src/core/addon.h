#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <fcitx-utils/event.h>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/handlertable.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/trackableobject.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addoninstance.h>
#include <fcitx/event.h>
#include <fcitx/instance.h>

#include "core/asr_provider.h"
#include "core/capsule_proxy.h"
#include "core/config.h"
#include "core/pulse_capture.h"

namespace fcitx::voice {

enum class WorkerEventKind {
    Level,
    SilenceTimeout,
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

    const VoiceConfig &config() const noexcept { return config_; }
    bool isRecording() const noexcept { return state_ == SessionState::Recording; }
    bool isFinalizing() const noexcept { return state_ == SessionState::Finalizing; }
    uint64_t activeSessionId() const noexcept { return activeSessionId_; }

private:
    enum class SessionState { Idle, Recording, Finalizing };

    void startRecording(fcitx::InputContext *ic);
    void stopRecording();
    void cancelRecording();

    void postWorkerEvent(WorkerEvent event);
    void handleWorkerEvent(const WorkerEvent &event);

    void updateUI(fcitx::InputContext *ic);
    void clearUI(fcitx::InputContext *ic);
    fcitx::InputContext *resolveTargetIC() const;
    bool useCapsuleUI() const noexcept;
    std::string formatWaveform() const;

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

    std::vector<std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>>>
        eventHandlers_;
    std::unique_ptr<fcitx::EventSourceTime> finalizeTimer_;

    fcitx::TrackableObjectReference<fcitx::InputContext> activeIC_;
    fcitx::TrackableObjectReference<fcitx::InputContext> lastFocusedIC_;

    SessionState state_ = SessionState::Idle;
    uint64_t nextSessionId_ = 1;
    uint64_t activeSessionId_ = 0;
    std::string partialText_;
    std::array<float, 5> rmsHistory_{};
    std::size_t rmsWriteIdx_ = 0;

    bool triggerKeyHeld_ = false;
    fcitx::Key activeTriggerKey_;
    fcitx::KeySym heldTriggerSym_ = FcitxKey_None;
    fcitx::KeySym swallowReleaseSym_ = FcitxKey_None;
    std::chrono::steady_clock::time_point pressTime_{};
};

class VoiceAddonFactory final : public fcitx::AddonFactory {
public:
    fcitx::AddonInstance *create(fcitx::AddonManager *manager) override;
};

} // namespace fcitx::voice
