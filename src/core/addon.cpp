#include "core/addon.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include <fcitx-config/iniparser.h>
#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/keysymgen.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/standardpaths.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/addonmanager.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputpanel.h>
#include <fcitx/surroundingtext.h>
#include <fcitx/text.h>

namespace fcitx::voice {

namespace {

constexpr auto kHoldThreshold = std::chrono::milliseconds(300);
constexpr uint64_t kFinalizeTimeoutUsec = 6ULL * 1000ULL * 1000ULL;
constexpr std::array<const char *, 8> kWaveBlocks = {
    "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█"};

fcitx::KeySym canonicalSym(fcitx::KeySym sym) noexcept {
    if (sym >= FcitxKey_A && sym <= FcitxKey_Z) {
        return static_cast<fcitx::KeySym>(sym - FcitxKey_A + FcitxKey_a);
    }
    return sym;
}

bool matchesTriggerKeys(const fcitx::Key &eventKey,
                        const fcitx::KeyList &triggerKeys) {
    const fcitx::Key norm = eventKey.normalize();
    for (const auto &tk : triggerKeys) {
        if (norm.check(tk.normalize())) {
            return true;
        }
    }
    return false;
}

std::unique_ptr<AsrProvider> defaultAsrFactory(AsrEngine engine,
                                               ThreadReaper &reaper) {
    switch (engine) {
    case AsrEngine::AgyCli:
        return createAgyCliProvider(reaper);
    case AsrEngine::DoubaoIme:
    default:
        return createDoubaoImeProvider(reaper);
    }
}

void fillSurroundingText(fcitx::InputContext *ic, AsrSessionParams &params) {
    if (!ic) {
        return;
    }
    params.client_program = ic->program();
    const auto &st = ic->surroundingText();
    if (!st.isValid()) {
        return;
    }
    params.has_surrounding_text = true;
    params.surrounding_text = st.text();
    params.surrounding_cursor = st.cursor();
    params.surrounding_anchor = st.anchor();

    const std::size_t bytePos =
        fcitx::utf8::ncharByteLength(params.surrounding_text.begin(), st.cursor());
    if (bytePos <= params.surrounding_text.size()) {
        params.preceding_text = params.surrounding_text.substr(0, bytePos);
        params.following_text = params.surrounding_text.substr(bytePos);
    }
}

} // namespace

VoiceAddon::VoiceAddon(fcitx::Instance *instance,
                       AudioStreamFactory audioFactory,
                       AsrProviderFactory asrFactory)
    : instance_(instance),
      aliveToken_(std::make_shared<bool>(true)),
      capture_(reaper_, std::move(audioFactory)),
      asrFactory_(asrFactory ? std::move(asrFactory) : defaultAsrFactory) {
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
            if (auto *ic =
                    static_cast<fcitx::InputContextEvent &>(event).inputContext()) {
                lastFocusedIC_ = ic->watch();
            }
        }));

    eventHandlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextFocusOut,
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::Event &event) {
            auto *ic =
                static_cast<fcitx::InputContextEvent &>(event).inputContext();
            if (ic && activeIC_.get() == ic && state_ == SessionState::Recording) {
                triggerKeyHeld_ = false;
                heldTriggerSym_ = FcitxKey_None;
            }
        }));

    eventHandlers_.emplace_back(instance_->watchEvent(
        fcitx::EventType::InputContextDestroyed,
        fcitx::EventWatcherPhase::PreInputMethod,
        [this](fcitx::Event &event) {
            auto *ic =
                static_cast<fcitx::InputContextEvent &>(event).inputContext();
            if (ic && activeIC_.get() == ic) {
                cancelRecording();
            }
            if (ic && lastFocusedIC_.get() == ic) {
                lastFocusedIC_.unwatch();
            }
        }));

    FCITX_INFO() << "fcitx5-voice loaded";
}

VoiceAddon::~VoiceAddon() {
    aliveToken_.reset();
    finalizeTimer_.reset();
    capsuleProxy_.hide();
    capture_.cancel();
    if (activeProvider_) {
        activeProvider_->cancel();
        activeProvider_.reset();
    }
    activeBuffer_.reset();
    dispatcher_.detach();
}

void VoiceAddon::reloadConfig() {
    fcitx::readAsIni(config_, fcitx::StandardPathsType::PkgConfig,
                     "conf/voice.conf");
}

void VoiceAddon::save() {
    fcitx::safeSaveAsIni(config_, fcitx::StandardPathsType::PkgConfig,
                         "conf/voice.conf");
}

void VoiceAddon::setConfig(const fcitx::RawConfig &config) {
    config_.load(config, true);
    save();
}

void VoiceAddon::handleKeyEvent(fcitx::KeyEvent &event) {
    auto *ic = event.inputContext();
    if (!ic) {
        return;
    }

    const fcitx::Key key = event.key();
    const fcitx::KeySym physSym = canonicalSym(event.rawKey().sym());
    const fcitx::KeyList &triggerKeys = config_.triggerKey.value();

    if (event.isRelease()) {
        if (swallowReleaseSym_ != FcitxKey_None &&
            physSym == swallowReleaseSym_) {
            swallowReleaseSym_ = FcitxKey_None;
            event.filterAndAccept();
            return;
        }
        if (triggerKeyHeld_ && physSym == heldTriggerSym_) {
            triggerKeyHeld_ = false;
            heldTriggerSym_ = FcitxKey_None;
            event.filterAndAccept();
            if (state_ == SessionState::Recording) {
                const auto mode = config_.triggerMode.value();
                if (mode == TriggerMode::Hold) {
                    stopRecording();
                } else if (mode == TriggerMode::TapOrHold) {
                    const auto held =
                        std::chrono::steady_clock::now() - pressTime_;
                    if (held >= kHoldThreshold) {
                        stopRecording();
                    }
                }
            }
            return;
        }
        return;
    }

    // Key press
    if (triggerKeyHeld_) {
        if (physSym == heldTriggerSym_ || matchesTriggerKeys(key, triggerKeys)) {
            // Suppress X11/Wayland auto-repeat while the trigger key is held.
            event.filterAndAccept();
            return;
        }
        if (activeTriggerKey_.isModifier()) {
            // Bare modifier used as a chord (e.g. Alt_R + T): cancel and pass through.
            triggerKeyHeld_ = false;
            heldTriggerSym_ = FcitxKey_None;
            cancelRecording();
            return;
        }
    }

    if (matchesTriggerKeys(key, triggerKeys)) {
        if (state_ == SessionState::Idle) {
            triggerKeyHeld_ = true;
            activeTriggerKey_ = key;
            heldTriggerSym_ = physSym;
            pressTime_ = std::chrono::steady_clock::now();
            event.filterAndAccept();
            startRecording(ic);
            return;
        }
        if (state_ == SessionState::Recording) {
            swallowReleaseSym_ = physSym;
            event.filterAndAccept();
            stopRecording();
            return;
        }
        if (state_ == SessionState::Finalizing) {
            swallowReleaseSym_ = physSym;
            event.filterAndAccept();
            cancelRecording();
            return;
        }
    }

    if (state_ == SessionState::Recording) {
        if (key.check(fcitx::Key(FcitxKey_Escape))) {
            event.filterAndAccept();
            cancelRecording();
            return;
        }
        if (!triggerKeyHeld_ &&
            (key.check(fcitx::Key(FcitxKey_Return)) ||
             key.check(fcitx::Key(FcitxKey_KP_Enter)))) {
            event.filterAndAccept();
            stopRecording();
            return;
        }
    }
}

void VoiceAddon::startRecording(fcitx::InputContext *ic) {
    if (!ic) {
        return;
    }

    finalizeTimer_.reset();
    activeIC_ = ic->watch();
    lastFocusedIC_ = ic->watch();
    activeSessionId_ = nextSessionId_++;
    const uint64_t sessionId = activeSessionId_;
    state_ = SessionState::Recording;
    partialText_.clear();
    rmsHistory_.fill(0.0f);
    rmsWriteIdx_ = 0;

    activeBuffer_ = std::make_shared<PcmRingBuffer>();

    CaptureOptions captureOpts;
    captureOpts.silenceAutoStop = config_.silenceAutoStop.value();
    captureOpts.silenceDurationMs = config_.silenceDurationMs.value();

    CaptureCallbacks captureCbs;
    captureCbs.onLevel = [this](uint64_t sid, float rms) {
        postWorkerEvent(WorkerEvent{sid, WorkerEventKind::Level, {}, rms});
    };
    captureCbs.onSilenceTimeout = [this](uint64_t sid) {
        postWorkerEvent(
            WorkerEvent{sid, WorkerEventKind::SilenceTimeout, {}, 0.0f});
    };
    captureCbs.onError = [this](uint64_t sid, std::string err) {
        postWorkerEvent(
            WorkerEvent{sid, WorkerEventKind::Error, std::move(err), 0.0f});
    };

    // Start capture immediately so audio is buffered while ASR connects.
    capture_.start(sessionId, activeBuffer_, captureOpts, std::move(captureCbs));

    AsrSessionParams params;
    params.session_id = sessionId;
    params.proxy_url = config_.proxyUrl.value();
    params.proxy_for_doubao = config_.proxyForDoubao.value();
    params.vocabulary = config_.vocabulary.value();
    fillSurroundingText(ic, params);

    activeProvider_ = asrFactory_(config_.engine.value(), reaper_);
    if (activeProvider_) {
        activeProvider_->start(
            params, activeBuffer_, [this](AsrEvent ev) {
                WorkerEventKind kind = WorkerEventKind::Ready;
                switch (ev.kind) {
                case AsrEventKind::Ready:
                    kind = WorkerEventKind::Ready;
                    break;
                case AsrEventKind::Partial:
                    kind = WorkerEventKind::Partial;
                    break;
                case AsrEventKind::Final:
                    kind = WorkerEventKind::Final;
                    break;
                case AsrEventKind::Error:
                    kind = WorkerEventKind::Error;
                    break;
                }
                postWorkerEvent(WorkerEvent{ev.session_id, kind,
                                            std::move(ev.text), 0.0f});
            });
    }

    updateUI(ic);
}

void VoiceAddon::stopRecording() {
    if (state_ != SessionState::Recording) {
        return;
    }

    state_ = SessionState::Finalizing;
    capture_.stop();
    if (activeBuffer_) {
        activeBuffer_->markEof();
    }
    if (activeProvider_) {
        activeProvider_->stop();
    }

    if (auto *ic = resolveTargetIC()) {
        updateUI(ic);
    }

    const uint64_t sessionId = activeSessionId_;
    std::weak_ptr<bool> weakAlive = aliveToken_;
    finalizeTimer_ = instance_->eventLoop().addTimeEvent(
        CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + kFinalizeTimeoutUsec, 0,
        [this, weakAlive, sessionId](fcitx::EventSourceTime *, uint64_t) {
            if (weakAlive.expired() || sessionId != activeSessionId_ ||
                state_ != SessionState::Finalizing) {
                return false;
            }
            const std::string fallback = partialText_;
            if (activeProvider_) {
                activeProvider_->cancel();
                activeProvider_.reset();
            }
            activeBuffer_.reset();
            auto *ic = resolveTargetIC();
            if (auto *orig = activeIC_.get()) {
                clearUI(orig);
            }
            if (ic) {
                clearUI(ic);
                if (!fallback.empty()) {
                    ic->commitString(fallback);
                }
            }
            capsuleProxy_.hide();
            activeIC_.unwatch();
            partialText_.clear();
            state_ = SessionState::Idle;
            finalizeTimer_.reset();
            return false;
        });
}

void VoiceAddon::cancelRecording() {
    if (state_ == SessionState::Idle) {
        return;
    }

    const uint64_t prevId = activeSessionId_;
    activeSessionId_ = nextSessionId_++;
    (void)prevId;

    state_ = SessionState::Idle;
    finalizeTimer_.reset();
    triggerKeyHeld_ = false;
    heldTriggerSym_ = FcitxKey_None;

    capture_.cancel();
    if (activeProvider_) {
        activeProvider_->cancel();
        activeProvider_.reset();
    }
    activeBuffer_.reset();

    capsuleProxy_.hide();
    if (auto *orig = activeIC_.get()) {
        clearUI(orig);
    }
    if (auto *ic = resolveTargetIC()) {
        clearUI(ic);
    }
    activeIC_.unwatch();
    partialText_.clear();
}

void VoiceAddon::postWorkerEvent(WorkerEvent event) {
    std::weak_ptr<bool> weakAlive = aliveToken_;
    dispatcher_.schedule([this, weakAlive, ev = std::move(event)]() {
        if (weakAlive.expired()) {
            return;
        }
        handleWorkerEvent(ev);
    });
}

void VoiceAddon::handleWorkerEvent(const WorkerEvent &ev) {
    if (ev.session_id != activeSessionId_ || state_ == SessionState::Idle) {
        return;
    }

    auto *ic = resolveTargetIC();

    switch (ev.kind) {
    case WorkerEventKind::Level:
        if (state_ == SessionState::Recording) {
            rmsHistory_[rmsWriteIdx_] = std::clamp(ev.rms, 0.0f, 1.0f);
            rmsWriteIdx_ = (rmsWriteIdx_ + 1) % rmsHistory_.size();
            if (ic) {
                updateUI(ic);
            }
        }
        break;

    case WorkerEventKind::SilenceTimeout:
        if (state_ == SessionState::Recording) {
            stopRecording();
        }
        break;

    case WorkerEventKind::Ready:
        break;

    case WorkerEventKind::Partial:
        if (state_ == SessionState::Recording ||
            state_ == SessionState::Finalizing) {
            partialText_ = ev.text;
            if (ic) {
                updateUI(ic);
            }
        }
        break;

    case WorkerEventKind::Final: {
        finalizeTimer_.reset();
        state_ = SessionState::Idle;
        triggerKeyHeld_ = false;
        heldTriggerSym_ = FcitxKey_None;
        capture_.stop();
        activeProvider_.reset();
        activeBuffer_.reset();
        capsuleProxy_.hide();

        if (auto *orig = activeIC_.get()) {
            clearUI(orig);
        }
        if (ic) {
            clearUI(ic);
            if (!ev.text.empty()) {
                ic->commitString(ev.text);
            }
        }
        activeIC_.unwatch();
        partialText_.clear();
        break;
    }

    case WorkerEventKind::Error: {
        finalizeTimer_.reset();
        state_ = SessionState::Idle;
        triggerKeyHeld_ = false;
        heldTriggerSym_ = FcitxKey_None;
        capture_.cancel();
        if (activeProvider_) {
            activeProvider_->cancel();
            activeProvider_.reset();
        }
        activeBuffer_.reset();

        if (auto *orig = activeIC_.get()) {
            clearUI(orig);
        }
        if (useCapsuleUI()) {
            capsuleProxy_.showError(ev.text);
        } else if (ic) {
            clearUI(ic);
            instance_->showCustomInputMethodInformation(
                ic, "语音输入错误: " + ev.text);
        }
        activeIC_.unwatch();
        partialText_.clear();
        break;
    }
    }
}

void VoiceAddon::updateUI(fcitx::InputContext *ic) {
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
        ic->updatePreedit();
    } else {
        panel.setClientPreedit(fcitx::Text());
        ic->updatePreedit();
    }

    if (useCapsuleUI()) {
        if (state_ == SessionState::Recording) {
            const float latestRms =
                rmsHistory_[(rmsWriteIdx_ + rmsHistory_.size() - 1) %
                            rmsHistory_.size()];
            capsuleProxy_.updateListening(partialText_, latestRms);
        } else if (state_ == SessionState::Finalizing) {
            capsuleProxy_.updateFinalizing(partialText_);
        }
        return;
    }

    // Classic Theme: InputPanel::setAuxUp
    if (state_ == SessionState::Recording) {
        const std::string wave = formatWaveform();
        if (hasPreedit) {
            panel.setAuxUp(fcitx::Text("🎤 聆听中 " + wave));
        } else {
            panel.setAuxUp(fcitx::Text(
                partialText_.empty() ? ("🎤 聆听中 " + wave)
                                     : ("🎤 " + wave + " " + partialText_)));
        }
    } else if (state_ == SessionState::Finalizing) {
        if (hasPreedit || partialText_.empty()) {
            panel.setAuxUp(fcitx::Text("⏳ 识别中..."));
        } else {
            panel.setAuxUp(fcitx::Text("⏳ " + partialText_));
        }
    }
    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
}

void VoiceAddon::clearUI(fcitx::InputContext *ic) {
    if (!ic) {
        return;
    }
    auto &panel = ic->inputPanel();
    panel.setClientPreedit(fcitx::Text());
    panel.setAuxUp(fcitx::Text());
    ic->updatePreedit();
    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
}

fcitx::InputContext *VoiceAddon::resolveTargetIC() const {
    if (auto *ic = activeIC_.get()) {
        return ic;
    }
    if (instance_) {
        if (auto *ic = instance_->lastFocusedInputContext()) {
            return ic;
        }
    }
    return lastFocusedIC_.get();
}

bool VoiceAddon::useCapsuleUI() const noexcept {
    return config_.theme.value() == UiTheme::Capsule &&
           capsuleProxy_.isAvailable();
}

std::string VoiceAddon::formatWaveform() const {
    std::string out;
    out.reserve(rmsHistory_.size() * 4);
    for (std::size_t i = 0; i < rmsHistory_.size(); ++i) {
        const std::size_t idx = (rmsWriteIdx_ + i) % rmsHistory_.size();
        const float perceptual = std::sqrt(std::clamp(rmsHistory_[idx], 0.0f, 1.0f));
        const int level =
            std::clamp(static_cast<int>(std::lround(perceptual * 7.0f)), 0, 7);
        out += kWaveBlocks[static_cast<std::size_t>(level)];
    }
    return out;
}

fcitx::AddonInstance *VoiceAddonFactory::create(fcitx::AddonManager *manager) {
    return new VoiceAddon(manager->instance());
}

} // namespace fcitx::voice

FCITX_ADDON_FACTORY_V2_BACKWARDS(voice, fcitx::voice::VoiceAddonFactory)
