#include "addon/addon.h"

#include <algorithm>
#include <utility>

#include <fcitx-config/iniparser.h>
#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/i18n.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/standardpaths.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputpanel.h>
#include <fcitx/surroundingtext.h>
#include <fcitx/text.h>
#include <notifications_public.h>

#include <fcitx5-dictation/utf8_utils.h>
#include "processor/text_processor.h"

namespace fcitx::dictation {

namespace {

constexpr int kStopTailMs = 150;
constexpr uint64_t kFinalizeTimeoutUsec = 6ULL * 1000ULL * 1000ULL;
constexpr std::size_t kMaxAuxPreviewChars = 30;

WorkerEventKind toWorkerEventKind(AsrEventKind kind) noexcept {
    switch (kind) {
    case AsrEventKind::Ready:
        return WorkerEventKind::Ready;
    case AsrEventKind::Partial:
        return WorkerEventKind::Partial;
    case AsrEventKind::Final:
        return WorkerEventKind::Final;
    case AsrEventKind::Error:
        return WorkerEventKind::Error;
    }
    return WorkerEventKind::Error;
}

void fillSessionContext(fcitx::InputContext *ic,
                        const AsrProviderPrivacy &privacy,
                        AsrSessionParams &params) {
    if (!ic) {
        return;
    }
    if (privacy.allow_client_program) {
        params.client_program = ic->program();
    }
    if (!privacy.allow_surrounding_text) {
        return;
    }
    const auto &st = ic->surroundingText();
    if (!st.isValid()) {
        return;
    }
    params.has_surrounding_text = true;
    params.surrounding_text = st.text();
    params.surrounding_cursor = st.cursor();
    params.surrounding_anchor = st.anchor();

    const std::size_t bytePos = fcitx::utf8::ncharByteLength(
        params.surrounding_text.begin(), st.cursor());
    if (bytePos <= params.surrounding_text.size()) {
        params.preceding_text = params.surrounding_text.substr(0, bytePos);
        params.following_text = params.surrounding_text.substr(bytePos);
    }
}

std::string formatClassicAux(SessionPhase phase, bool hasPreedit,
                             std::string_view partialText) {
    if (!hasPreedit && !partialText.empty()) {
        return _("Composing: {}",
                 truncateUtf8Tail(partialText, kMaxAuxPreviewChars));
    }
    if (phase == SessionPhase::Recording && partialText.empty()) {
        return _("Recording");
    }
    return _("Composing");
}

} // namespace

DictationAddon::DictationAddon(fcitx::Instance *instance,
                               AudioStreamFactory audioFactory,
                               std::unique_ptr<AsrProviderHost> providerHost)
    : instance_(instance),
      aliveToken_(std::make_shared<bool>(true)),
      capture_(reaper_, std::move(audioFactory)),
      providerHost_(providerHost
                        ? std::move(providerHost)
                        : std::make_unique<FcitxAsrProviderHost>(
                              instance_->addonManager())) {
    dispatcher_.attach(&instance_->eventLoop());
    reloadConfig();

    eventHandlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextKeyEvent,
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::Event &event) {
            handleKeyEvent(static_cast<fcitx::KeyEvent &>(event));
        }));

    eventHandlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextFocusIn,
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::Event &event) {
            handleFocusIn(static_cast<fcitx::InputContextEvent &>(event)
                              .inputContext());
        }));

    eventHandlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextFocusOut,
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::Event &event) {
            handleFocusOut(static_cast<fcitx::InputContextEvent &>(event)
                               .inputContext());
        }));

    eventHandlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextReset,
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::Event &event) {
            handleReset(static_cast<fcitx::InputContextEvent &>(event)
                            .inputContext());
        }));

    eventHandlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextDestroyed,
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::Event &event) {
            cancelIfActive(static_cast<fcitx::InputContextEvent &>(event)
                               .inputContext());
        }));

    FCITX_INFO() << "fcitx5-dictation loaded";
}

DictationAddon::~DictationAddon() {
    finalizeTimer_.reset();
    capsuleProxy_.hide();
    capture_.cancel();
    if (!activeProviderId_.empty()) {
        providerHost_->cancelSession(activeProviderId_, activeSessionId_);
        activeProviderId_.clear();
    }
    activeBuffer_.reset();
    reaper_.shutdown();
    aliveToken_.reset();
    dispatcher_.detach();
}

void DictationAddon::reloadConfig() {
    fcitx::readAsIni(config_, fcitx::StandardPathsType::PkgConfig,
                     "conf/dictation.conf");
}

void DictationAddon::save() {
    fcitx::safeSaveAsIni(config_, fcitx::StandardPathsType::PkgConfig,
                         "conf/dictation.conf");
}

const fcitx::Configuration *DictationAddon::getConfig() const {
    config_.engine.annotation().setProviders(providerHost_->listProviders());
    return &config_;
}

void DictationAddon::setConfig(const fcitx::RawConfig &config) {
    config_.load(config, true);
    save();
}

void DictationAddon::handleKeyEvent(fcitx::KeyEvent &event) {
    auto *ic = event.inputContext();
    if (!ic) {
        return;
    }
    if (state_ == SessionPhase::Idle &&
        ic->capabilityFlags().testAny(fcitx::CapabilityFlags{
            fcitx::CapabilityFlag::PasswordOrSensitive,
            fcitx::CapabilityFlag::Disable})) {
        return;
    }

    const HotkeyDecision decision = hotkeys_.processKey(
        event.rawKey(), event.key(), event.isRelease(),
        config_.triggerKey.value(), config_.triggerMode.value(), state_);

    if (decision.consumeEvent) {
        event.filterAndAccept();
    }

    switch (decision.action) {
    case HotkeyAction::None:
        return;
    case HotkeyAction::Start:
        startRecording(ic);
        return;
    case HotkeyAction::Stop:
        stopRecording();
        return;
    case HotkeyAction::Cancel:
        cancelRecording();
        return;
    case HotkeyAction::CommitAndStop:
        finishSession(partialText_);
        return;
    }
}

void DictationAddon::handleFocusIn(fcitx::InputContext *ic) {
    if (ic && state_ != SessionPhase::Idle && activeIC_.get() != ic) {
        cancelRecording();
    }
}

void DictationAddon::handleFocusOut(fcitx::InputContext *ic) {
    cancelIfActive(ic);
}

void DictationAddon::handleReset(fcitx::InputContext *ic) {
    cancelIfActive(ic);
}

void DictationAddon::cancelIfActive(fcitx::InputContext *ic) {
    if (ic && activeIC_.get() == ic && state_ != SessionPhase::Idle) {
        cancelRecording();
    }
}

void DictationAddon::startRecording(fcitx::InputContext *ic) {
    std::string providerId = config_.engine.value();
    if (providerId.empty()) {
        const auto available = providerHost_->listProviders();
        if (available.empty()) {
            failSession(_("No ASR provider plugin is enabled"));
            return;
        }
        providerId = available.front().id;
    }

    AsrProviderPrivacy privacy;
    std::string error;
    if (!providerHost_->queryPrivacy(providerId, privacy, error)) {
        failSession(error);
        return;
    }

    finalizeTimer_.reset();
    ic->inputPanel().reset();
    activeIC_ = ic->watch();
    activeSessionId_ = nextSessionId_++;
    const uint64_t sessionId = activeSessionId_;

    state_ = SessionPhase::Recording;
    partialText_.clear();
    latestRms_ = 0.0f;
    activeBuffer_ = std::make_shared<PcmRingBuffer>();

    CaptureOptions captureOpts;
    captureOpts.silenceAutoStop = config_.silenceDetection->enabled.value();
    captureOpts.silenceDurationMs = config_.silenceDetection->durationMs.value();

    std::weak_ptr<bool> weakAlive = aliveToken_;

    CaptureCallbacks captureCbs;
    captureCbs.onLevel = [this, weakAlive](uint64_t sid, float rms) {
        postWorkerEvent(weakAlive,
                        WorkerEvent{sid, WorkerEventKind::Level, {}, rms});
    };
    captureCbs.onSilenceTimeout = [this, weakAlive](uint64_t sid) {
        postWorkerEvent(
            weakAlive,
            WorkerEvent{sid, WorkerEventKind::SilenceTimeout, {}, 0.0f});
    };
    captureCbs.onStopped = [this, weakAlive](uint64_t sid) {
        postWorkerEvent(
            weakAlive,
            WorkerEvent{sid, WorkerEventKind::CaptureStopped, {}, 0.0f});
    };
    captureCbs.onError = [this, weakAlive](uint64_t sid, std::string err) {
        postWorkerEvent(
            weakAlive,
            WorkerEvent{sid, WorkerEventKind::Error, std::move(err), 0.0f});
    };

    capture_.start(sessionId, activeBuffer_, captureOpts, std::move(captureCbs));

    AsrSessionParams params;
    params.session_id = sessionId;
    fillSessionContext(ic, privacy, params);

    activeProviderId_ = providerId;
    if (!providerHost_->startSession(
            providerId, params, activeBuffer_,
            [this, weakAlive](AsrEvent ev) {
                postWorkerEvent(
                    weakAlive,
                    WorkerEvent{ev.session_id, toWorkerEventKind(ev.kind),
                                std::move(ev.text), 0.0f});
            },
            error)) {
        failSession(error);
        return;
    }

    updateUI(ic);
}

void DictationAddon::stopRecording(bool withTailDelay) {
    if (state_ != SessionPhase::Recording) {
        return;
    }
    if (!activeIC_.get()) {
        cancelRecording();
        return;
    }

    state_ = SessionPhase::Finalizing;
    capture_.stop(withTailDelay ? kStopTailMs : 0);
    if (!withTailDelay && !activeProviderId_.empty()) {
        providerHost_->stopSession(activeProviderId_, activeSessionId_);
    }
    updateUI(activeIC_.get());

    const uint64_t sessionId = activeSessionId_;
    std::weak_ptr<bool> weakAlive = aliveToken_;
    finalizeTimer_ = instance_->eventLoop().addTimeEvent(
        CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + kFinalizeTimeoutUsec, 0,
        [this, weakAlive, sessionId](fcitx::EventSourceTime *, uint64_t) {
            if (weakAlive.expired() || sessionId != activeSessionId_ ||
                state_ != SessionPhase::Finalizing) {
                return false;
            }
            const std::string fallback = partialText_;
            finishSession(fallback);
            return false;
        });
}

fcitx::InputContext *DictationAddon::resetSessionState(bool cancelCapture) {
    const uint64_t prevSessionId = activeSessionId_;
    const std::string prevProviderId = std::move(activeProviderId_);
    activeProviderId_.clear();
    activeSessionId_ = nextSessionId_++;
    finalizeTimer_.reset();
    state_ = SessionPhase::Idle;
    hotkeys_.releaseHold();

    if (cancelCapture) {
        capture_.cancel();
    } else {
        capture_.stop();
    }
    if (!prevProviderId.empty()) {
        providerHost_->cancelSession(prevProviderId, prevSessionId);
    }
    activeBuffer_.reset();

    auto *ic = activeIC_.get();
    activeIC_.unwatch();
    partialText_.clear();
    return ic;
}

void DictationAddon::cancelRecording() {
    if (state_ == SessionPhase::Idle) {
        return;
    }
    auto *ic = resetSessionState(true);
    capsuleProxy_.hide();
    clearUI(ic);
}

void DictationAddon::finishSession(std::string commitText) {
    auto *ic = resetSessionState(false);
    capsuleProxy_.hide();
    commitText = processText(
        commitText,
        ProcessOptions{config_.textProcessing->punctuationMode.value(),
                       config_.textProcessing->autoSpace.value()});
    if (!ic) {
        return;
    }
    // Match Fcitx5 Pinyin/Rime order: commit while the client composition is
    // still active, then emit the empty preedit update to prevent double
    // commits in clients like VS Code's xterm.js terminal.
    ic->inputPanel().reset();
    if (!commitText.empty()) {
        ic->commitString(commitText);
    }
    ic->updatePreedit();
    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
}

void DictationAddon::failSession(std::string_view errorText) {
    auto *ic = resetSessionState(true);
    clearUI(ic);
    if (useCapsuleUI()) {
        capsuleProxy_.showError(errorText);
        return;
    }
    FCITX_WARN() << "fcitx5-dictation error: " << errorText;
    if (auto *notif = notifications()) {
        notif->call<fcitx::INotifications::showTip>(
            "fcitx5-dictation-error", "fcitx5-dictation", "dialog-error",
            _("Dictation"),
            _("Voice input error: {}", std::string(errorText)), 5000);
    }
}

void DictationAddon::postWorkerEvent(std::weak_ptr<bool> weakAlive,
                                     WorkerEvent event) {
    dispatcher_.schedule(
        [this, weakAlive = std::move(weakAlive), ev = std::move(event)] {
            if (weakAlive.expired()) {
                return;
            }
            handleWorkerEvent(ev);
        });
}

void DictationAddon::handleWorkerEvent(const WorkerEvent &ev) {
    if (ev.session_id != activeSessionId_ || state_ == SessionPhase::Idle) {
        return;
    }

    switch (ev.kind) {
    case WorkerEventKind::Ready:
        return;
    case WorkerEventKind::Level:
        if (state_ != SessionPhase::Recording) {
            return;
        }
        latestRms_ = std::clamp(ev.rms, 0.0f, 1.0f);
        if (useCapsuleUI()) {
            capsuleProxy_.updateListening(partialText_, latestRms_);
        }
        return;
    case WorkerEventKind::SilenceTimeout:
        if (state_ == SessionPhase::Recording && !hotkeys_.isTriggerHeld()) {
            stopRecording(false);
        }
        return;
    case WorkerEventKind::CaptureStopped:
        if (state_ == SessionPhase::Finalizing && !activeProviderId_.empty()) {
            providerHost_->stopSession(activeProviderId_, activeSessionId_);
        }
        return;
    case WorkerEventKind::Partial:
        partialText_ = processText(
            ev.text,
            ProcessOptions{config_.textProcessing->punctuationMode.value(),
                           config_.textProcessing->autoSpace.value()});
        updateUI(activeIC_.get());
        return;
    case WorkerEventKind::Final:
        finishSession(ev.text);
        return;
    case WorkerEventKind::Error:
        failSession(ev.text);
        return;
    }
}

void DictationAddon::updateUI(fcitx::InputContext *ic) {
    if (!ic) {
        return;
    }

    const bool hasPreedit =
        ic->capabilityFlags().test(fcitx::CapabilityFlag::Preedit);
    auto &panel = ic->inputPanel();

    if (hasPreedit) {
        fcitx::Text preedit(partialText_, fcitx::TextFormatFlag::Underline);
        preedit.setCursor(static_cast<int>(partialText_.size()));
        panel.setClientPreedit(preedit);
    } else {
        panel.setClientPreedit(fcitx::Text());
    }
    ic->updatePreedit();

    if (useCapsuleUI()) {
        if (state_ == SessionPhase::Recording) {
            capsuleProxy_.updateListening(partialText_, latestRms_);
        } else if (state_ == SessionPhase::Finalizing) {
            capsuleProxy_.updateFinalizing(partialText_);
        }
        return;
    }

    panel.setAuxUp(
        fcitx::Text(formatClassicAux(state_, hasPreedit, partialText_)));
    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
}

void DictationAddon::clearUI(fcitx::InputContext *ic) {
    if (!ic) {
        return;
    }
    ic->inputPanel().reset();
    ic->updatePreedit();
    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
}

bool DictationAddon::useCapsuleUI() const noexcept {
    return config_.theme.value() == UiTheme::Capsule &&
           capsuleProxy_.isAvailable();
}

} // namespace fcitx::dictation
