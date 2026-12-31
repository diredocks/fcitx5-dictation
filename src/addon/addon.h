#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <fcitx-utils/event.h>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/handlertable.h>
#include <fcitx-utils/trackableobject.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonmanager.h>
#include <fcitx/event.h>
#include <fcitx/instance.h>

#include "addon/capsule_proxy.h"
#include "addon/config.h"
#include "addon/hotkey_tracker.h"
#include "addon/provider_host.h"
#include "audio/pulse_capture.h"
#include <fcitx5-dictation/async_worker.h>
#include <fcitx5-dictation/ring_buffer.h>

namespace fcitx::dictation {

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

class DictationAddon final : public fcitx::AddonInstance {
public:
    explicit DictationAddon(fcitx::Instance *instance,
                            AudioStreamFactory audioFactory = {},
                            std::unique_ptr<AsrProviderHost> providerHost = nullptr);
    ~DictationAddon() override;

    DictationAddon(const DictationAddon &) = delete;
    DictationAddon &operator=(const DictationAddon &) = delete;
    DictationAddon(DictationAddon &&) = delete;
    DictationAddon &operator=(DictationAddon &&) = delete;

    void reloadConfig() override;
    void save() override;
    const fcitx::Configuration *getConfig() const override;
    void setConfig(const fcitx::RawConfig &config) override;

    void handleKeyEvent(fcitx::KeyEvent &event);
    void handleFocusIn(fcitx::InputContext *ic);
    void handleFocusOut(fcitx::InputContext *ic);
    void handleReset(fcitx::InputContext *ic);

    const DictationConfig &config() const noexcept { return config_; }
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
    void cancelIfActive(fcitx::InputContext *ic);
    void finishSession(std::string commitText);
    void failSession(std::string_view errorText);
    fcitx::InputContext *resetSessionState(bool cancelCapture);

    void postWorkerEvent(std::weak_ptr<bool> weakAlive, WorkerEvent event);
    void handleWorkerEvent(const WorkerEvent &event);

    void updateUI(fcitx::InputContext *ic);
    void clearUI(fcitx::InputContext *ic);
    bool useCapsuleUI() const noexcept;
    FCITX_ADDON_DEPENDENCY_LOADER(notifications, instance_->addonManager());

    fcitx::Instance *instance_;
    mutable DictationConfig config_;
    fcitx::EventDispatcher dispatcher_;
    std::shared_ptr<bool> aliveToken_;

    ThreadReaper reaper_;
    PulseCapture capture_;
    std::unique_ptr<AsrProviderHost> providerHost_;
    std::string activeProviderId_;
    std::shared_ptr<PcmRingBuffer> activeBuffer_;
    CapsuleProxy capsuleProxy_;
    HotkeyTracker hotkeys_;
    float latestRms_ = 0.0f;

    std::vector<std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>>>
        eventHandlers_;
    std::unique_ptr<fcitx::EventSourceTime> finalizeTimer_;

    fcitx::TrackableObjectReference<fcitx::InputContext> activeIC_;

    SessionPhase state_ = SessionPhase::Idle;
    uint64_t nextSessionId_ = 1;
    uint64_t activeSessionId_ = 0;
    std::string partialText_;
};

class DictationAddonFactory final : public fcitx::AddonFactory {
public:
    fcitx::AddonInstance *create(fcitx::AddonManager *manager) override;
};

} // namespace fcitx::dictation
