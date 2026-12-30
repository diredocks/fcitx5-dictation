#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <fcitx-config/iniparser.h>
#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/eventloopinterface.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/keysymgen.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>
#include <fcitx/text.h>

#include "addon/addon.h"
#include "addon/config.h"
#include "addon/hotkey_tracker.h"
#include "asr/asr_provider.h"
#include "audio/pulse_capture.h"

namespace {

using namespace fcitx::dictation;

void expect(bool cond, const char *msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

class ScopedEnvDir {
public:
    explicit ScopedEnvDir(const char *envName, const std::string &prefix)
        : envName_(envName) {
        if (const char *old = std::getenv(envName_)) {
            hadOld_ = true;
            oldValue_ = old;
        }
        path_ = std::filesystem::temp_directory_path() /
                (prefix + "_" +
                 std::to_string(std::chrono::steady_clock::now()
                                    .time_since_epoch()
                                    .count()));
        std::filesystem::create_directories(path_);
        setenv(envName_, path_.c_str(), 1);
    }

    ~ScopedEnvDir() {
        if (hadOld_) {
            setenv(envName_, oldValue_.c_str(), 1);
        } else {
            unsetenv(envName_);
        }
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    const std::filesystem::path &path() const noexcept { return path_; }

private:
    const char *envName_;
    bool hadOld_ = false;
    std::string oldValue_;
    std::filesystem::path path_;
};

class StepRunner {
public:
    explicit StepRunner(fcitx::EventLoop &loop) : loop_(loop) {}

    void add(int delayMs, std::function<void()> fn) {
        steps_.emplace_back(delayMs, std::move(fn));
    }

    void run() {
        scheduleNext();
        loop_.exec();
        timer_.reset();
        if (error_) {
            std::rethrow_exception(error_);
        }
    }

private:
    void scheduleNext() {
        if (idx_ >= steps_.size()) {
            loop_.exit();
            return;
        }
        const std::size_t cur = idx_++;
        const int delayMs = steps_[cur].first;
        timer_ = loop_.addTimeEvent(
            CLOCK_MONOTONIC,
            fcitx::now(CLOCK_MONOTONIC) +
                static_cast<uint64_t>(delayMs) * 1000ULL,
            0, [this, cur](fcitx::EventSourceTime *, uint64_t) {
                try {
                    steps_[cur].second();
                } catch (...) {
                    error_ = std::current_exception();
                    loop_.exit();
                    return false;
                }
                scheduleNext();
                return false;
            });
    }

    fcitx::EventLoop &loop_;
    std::vector<std::pair<int, std::function<void()>>> steps_;
    std::size_t idx_ = 0;
    std::unique_ptr<fcitx::EventSourceTime> timer_;
    std::exception_ptr error_;
};

class TestInputContext final : public fcitx::InputContext {
public:
    explicit TestInputContext(fcitx::Instance &instance,
                              const std::string &program = "test-app")
        : fcitx::InputContext(instance.inputContextManager(), program) {
        created();
    }
    ~TestInputContext() override { destroy(); }

    const char *frontend() const override { return "test"; }

    std::vector<std::string> committed;
    std::string lastPreedit;

protected:
    void commitStringImpl(const std::string &str) override {
        committed.push_back(str);
    }
    void deleteSurroundingTextImpl(int, unsigned int) override {}
    void forwardKeyImpl(const fcitx::ForwardKeyEvent &) override {}
    void updatePreeditImpl() override {
        lastPreedit = inputPanel().clientPreedit().toString();
    }
};

class FakeAudioBackend final : public AudioCaptureBackend {
public:
    explicit FakeAudioBackend(std::vector<int16_t> amplitudeSchedule)
        : schedule_(std::move(amplitudeSchedule)) {}

    bool readFrame(std::span<int16_t> frame, std::string &) override {
        const int16_t amp =
            idx_ < schedule_.size() ? schedule_[idx_++] : int16_t{0};
        for (std::size_t i = 0; i < frame.size(); ++i) {
            frame[i] = (i % 2 == 0) ? amp : static_cast<int16_t>(-amp);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return true;
    }

private:
    std::vector<int16_t> schedule_;
    std::size_t idx_ = 0;
};

struct FakeAsrState {
    std::atomic<uint64_t> lastSessionId{0};
    std::atomic<bool> autoEmitFinalOnStop{true};
    AsrSessionParams lastParams;
    AsrEventCallback lastCallback;
    std::mutex mutex;
};

class FakeAsrProvider final : public AsrProvider {
public:
    explicit FakeAsrProvider(std::shared_ptr<FakeAsrState> state)
        : state_(std::move(state)) {}

    void start(const AsrSessionParams &params, std::shared_ptr<PcmRingBuffer>,
               AsrEventCallback callback) override {
        {
            std::scoped_lock lock(state_->mutex);
            state_->lastSessionId.store(params.session_id);
            state_->lastParams = params;
            state_->lastCallback = callback;
        }
        if (callback) {
            callback(AsrEvent{params.session_id, AsrEventKind::Ready, {}});
            callback(
                AsrEvent{params.session_id, AsrEventKind::Partial, "你好"});
        }
    }

    void stop() override {
        if (!state_->autoEmitFinalOnStop.load()) {
            return;
        }
        AsrEventCallback cb;
        uint64_t sid = 0;
        {
            std::scoped_lock lock(state_->mutex);
            cb = state_->lastCallback;
            sid = state_->lastSessionId.load();
        }
        if (cb) {
            cb(AsrEvent{sid, AsrEventKind::Final, "你好世界。"});
        }
    }

    void cancel() override {}

private:
    std::shared_ptr<FakeAsrState> state_;
};

void testConfigRoundTrip() {
    ScopedEnvDir cfgDir("XDG_CONFIG_HOME", "fcitx5_dictation_cfg");
    const auto iniPath = cfgDir.path() / "dictation.conf";

    DictationConfig cfg;
    cfg.triggerKey.setValue(fcitx::KeyList{fcitx::Key("Alt_R")});
    cfg.triggerMode.setValue(TriggerMode::Hold);
    cfg.engine.setValue(AsrEngine::AgyCli);
    cfg.theme.setValue(UiTheme::Capsule);
    cfg.textProcessing.mutableValue()->punctuationMode.setValue(
        PunctuationMode::ReplaceWithSpace);
    cfg.silenceDetection.mutableValue()->enabled.setValue(true);
    cfg.silenceDetection.mutableValue()->durationMs.setValue(3500);
    cfg.agyCli.mutableValue()->proxyUrl.setValue("http://127.0.0.1:7890");

    expect(fcitx::safeSaveAsIni(cfg, iniPath.string()),
           "safeSaveAsIni must succeed");

    DictationConfig loaded;
    fcitx::readAsIni(loaded, iniPath.string());
    expect(loaded.triggerKey.value().size() == 1 &&
               loaded.triggerKey.value()[0] == fcitx::Key("Alt_R"),
           "triggerKey round-trip mismatch");
    expect(loaded.triggerMode.value() == TriggerMode::Hold,
           "triggerMode round-trip mismatch");
    expect(loaded.engine.value() == AsrEngine::AgyCli,
           "engine round-trip mismatch");
    expect(loaded.theme.value() == UiTheme::Capsule,
           "theme round-trip mismatch");
    expect(loaded.textProcessing->punctuationMode.value() ==
               PunctuationMode::ReplaceWithSpace,
           "punctuationMode round-trip mismatch");
    expect(loaded.silenceDetection->enabled.value(),
           "silenceDetection.enabled mismatch");
    expect(loaded.silenceDetection->durationMs.value() == 3500,
           "silenceDetection.durationMs mismatch");
    expect(loaded.agyCli->proxyUrl.value() == "http://127.0.0.1:7890",
           "agyCli.proxyUrl round-trip mismatch");

    fcitx::RawConfig desc;
    cfg.dumpDescription(desc);
    const auto *silenceTooltip = desc.valueByPath(
        "SilenceDetection$SilenceDetectionConfig/DurationMs/Tooltip");
    const auto *agyTooltip =
        desc.valueByPath("AgyCli$AgyCliConfig/ProxyUrl/Tooltip");
    expect(silenceTooltip && !silenceTooltip->empty(),
           "SilenceDetectionConfig/DurationMs must emit Tooltip");
    expect(agyTooltip && !agyTooltip->empty(),
           "AgyCliConfig/ProxyUrl must emit Tooltip");
    std::cout << "[PASS] testConfigRoundTrip\n";
}

void testHotkeyTracker() {
    HotkeyTracker tracker;
    const fcitx::KeyList triggers{fcitx::Key("Control+Alt+M")};
    const fcitx::Key rawLower("Control+Alt+m");
    const auto t0 = std::chrono::steady_clock::now();

    // Case-normalized press starts recording
    auto d = tracker.processKey(rawLower, rawLower.normalize(), false, triggers,
                                TriggerMode::TapOrHold, SessionPhase::Idle, t0);
    expect(d.consumeEvent && d.action == HotkeyAction::Start,
           "lowercase chord must match normalized trigger");

    // Auto-repeat while held is suppressed
    d = tracker.processKey(rawLower, rawLower.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording,
                           t0 + std::chrono::milliseconds(10));
    expect(d.consumeEvent && d.action == HotkeyAction::None,
           "auto-repeat must be swallowed");

    // Quick release stays latched in TapOrHold mode
    d = tracker.processKey(rawLower, rawLower.normalize(), true, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording,
                           t0 + std::chrono::milliseconds(20));
    expect(d.consumeEvent && d.action == HotkeyAction::None,
           "quick tap release must stay latched");

    // Rapid second press within 80ms debounce is swallowed (press + release)
    d = tracker.processKey(rawLower, rawLower.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording,
                           t0 + std::chrono::milliseconds(50));
    expect(d.consumeEvent && d.action == HotkeyAction::None,
           "trigger bounce within 80ms must be debounced");
    d = tracker.processKey(rawLower, rawLower.normalize(), true, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording,
                           t0 + std::chrono::milliseconds(60));
    expect(d.consumeEvent && d.action == HotkeyAction::None,
           "debounced trigger release must be swallowed");

    // Press after >= 80ms stops recording
    d = tracker.processKey(rawLower, rawLower.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording,
                           t0 + std::chrono::milliseconds(100));
    expect(d.consumeEvent && d.action == HotkeyAction::Stop,
           "trigger press after debounce must stop recording");

    // Bare modifier chord interruption cancels and passes through
    tracker.reset();
    const fcitx::KeyList modTriggers{fcitx::Key("Alt_R")};
    const fcitx::Key altR("Alt_R");
    d = tracker.processKey(altR, altR.normalize(), false, modTriggers,
                           TriggerMode::TapOrHold, SessionPhase::Idle, t0);
    expect(d.consumeEvent && d.action == HotkeyAction::Start,
           "Alt_R starts recording");
    const fcitx::Key altT("Alt+t");
    d = tracker.processKey(altT, altT.normalize(), false, modTriggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording,
                           t0 + std::chrono::milliseconds(10));
    expect(!d.consumeEvent && d.action == HotkeyAction::Cancel,
           "Alt_R + T chord must cancel and pass through");

    // Escape & Return swallow their subsequent key-release events
    tracker.reset();
    const fcitx::Key esc(FcitxKey_Escape);
    d = tracker.processKey(esc, esc.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording, t0);
    expect(d.consumeEvent && d.action == HotkeyAction::Cancel,
           "Escape during Recording must cancel and consume");
    d = tracker.processKey(esc, esc.normalize(), true, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Idle,
                           t0 + std::chrono::milliseconds(10));
    expect(d.consumeEvent && d.action == HotkeyAction::None,
           "Escape release must be swallowed");

    const fcitx::Key ret(FcitxKey_Return);
    d = tracker.processKey(ret, ret.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording, t0);
    expect(d.consumeEvent && d.action == HotkeyAction::Stop,
           "Return during Recording must stop and consume");
    d = tracker.processKey(ret, ret.normalize(), true, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Finalizing,
                           t0 + std::chrono::milliseconds(10));
    expect(d.consumeEvent && d.action == HotkeyAction::None,
           "Return release must be swallowed");

    // Recording & Finalizing share unified non-modifier cancellation
    const fcitx::Key ctrl(FcitxKey_Control_L);
    const fcitx::Key letterA(FcitxKey_a);
    const fcitx::Key left(FcitxKey_Left);
    const fcitx::Key bs(FcitxKey_BackSpace);
    for (SessionPhase phase :
         {SessionPhase::Recording, SessionPhase::Finalizing}) {
        tracker.reset();
        d = tracker.processKey(esc, esc.normalize(), false, triggers,
                               TriggerMode::TapOrHold, phase, t0);
        expect(d.consumeEvent && d.action == HotkeyAction::Cancel,
               "Escape during active phase must cancel and consume");
        d = tracker.processKey(ctrl, ctrl.normalize(), false, triggers,
                               TriggerMode::TapOrHold, phase, t0);
        expect(!d.consumeEvent && d.action == HotkeyAction::None,
               "pure modifier during active phase must not cancel");
        for (const fcitx::Key &k : {letterA, left, bs}) {
            d = tracker.processKey(k, k.normalize(), false, triggers,
                                   TriggerMode::TapOrHold, phase, t0);
            expect(!d.consumeEvent && d.action == HotkeyAction::CommitAndStop,
                   "non-modifier key during active phase must commit-and-stop and pass through");
        }
    }

    std::cout << "[PASS] testHotkeyTracker\n";
}

struct KeyOutcome {
    bool filtered = false;
    bool accepted = false;
    bool consumed() const noexcept { return filtered && accepted; }
    bool passedThrough() const noexcept { return !filtered && !accepted; }
};

struct CapturedSession {
    uint64_t id = 0;
    AsrEventCallback cb;
};

struct AddonTestHarness {
    char arg0[11] = "test-addon";
    char arg1[14] = "--disable=all";
    char *argv[3] = {arg0, arg1, nullptr};
    fcitx::Instance instance{2, argv};
    std::shared_ptr<FakeAsrState> asrState = std::make_shared<FakeAsrState>();
    DictationAddon addon;
    StepRunner runner;
    fcitx::Key trigger{"Control+Alt+m"};

    AddonTestHarness()
        : addon(
              &instance,
              [](std::string &) -> std::unique_ptr<AudioCaptureBackend> {
                  return std::make_unique<FakeAudioBackend>(
                      std::vector<int16_t>(50, 3000));
              },
              [state = asrState](AsrEngine, ThreadReaper &)
                  -> std::unique_ptr<AsrProvider> {
                  return std::make_unique<FakeAsrProvider>(state);
              }),
          runner(instance.eventLoop()) {
        fcitx::RawConfig raw;
        raw.setValueByPath("Engine", "DoubaoIme");
        raw.setValueByPath("AgyCli/ProxyUrl", "http://127.0.0.1:7890");
        addon.setConfig(raw);
    }

    KeyOutcome sendKey(fcitx::InputContext &ic, const fcitx::Key &key,
                       bool isRelease) {
        fcitx::KeyEvent ev(&ic, key, isRelease);
        addon.handleKeyEvent(ev);
        return {ev.filtered(), ev.accepted()};
    }

    KeyOutcome tapKey(fcitx::InputContext &ic, const fcitx::Key &key) {
        const auto press = sendKey(ic, key, false);
        sendKey(ic, key, true);
        return press;
    }

    CapturedSession captureSession() {
        CapturedSession out;
        out.id = addon.activeSessionId();
        std::scoped_lock lock(asrState->mutex);
        out.cb = asrState->lastCallback;
        return out;
    }

    void add(int delayMs, std::function<void()> fn) {
        runner.add(delayMs, std::move(fn));
    }

    void run() { runner.run(); }
};

void testAddonBasicFlows() {
    AddonTestHarness h;
    TestInputContext icPreedit(h.instance);
    icPreedit.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    TestInputContext icNoPreedit(h.instance);
    icNoPreedit.setCapabilityFlags(fcitx::CapabilityFlags{});
    TestInputContext icHold(h.instance);
    icHold.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    TestInputContext icPassword(h.instance);
    icPassword.setCapabilityFlags(fcitx::CapabilityFlag::Password);
    TestInputContext icDisable(h.instance);
    icDisable.setCapabilityFlags(fcitx::CapabilityFlag::Disable);
    CapturedSession captured;

    // 1. Preedit-capable IC: tap toggle -> streaming ClientPreedit + AuxUp -> commit
    h.add(1, [&]() {
        expect(h.tapKey(icPreedit, h.trigger).consumed(),
               "trigger press must be accepted");
        expect(h.addon.isRecording(), "tap release must keep recording active");
        std::scoped_lock lock(h.asrState->mutex);
        expect(h.asrState->lastParams.proxy_url.empty(),
               "Doubao session must not receive AgyCli proxy_url");
    });
    h.add(90, [&]() {
        expect(icPreedit.lastPreedit == "你好",
               "Preedit-capable IC must show streaming ClientPreedit");
        expect(icPreedit.inputPanel().auxUp().toString() == "Composing",
               "Classic AuxUp must show Composing while partial text streams");
        h.tapKey(icPreedit, h.trigger);
    });
    h.add(60, [&]() {
        expect(!h.addon.isRecording() && !h.addon.isFinalizing(),
               "addon must return to Idle after Final");
        expect(icPreedit.lastPreedit.empty(),
               "ClientPreedit must be cleared on Final");
        expect(icPreedit.inputPanel().auxUp().toString().empty(),
               "AuxUp must be cleared on Final");
        expect(icPreedit.committed == std::vector<std::string>{"你好世界。"},
               "final text must be committed once");
    });

    // 2. Non-Preedit IC: ClientPreedit stays empty, AuxUp shows partial text
    h.add(90, [&]() { h.tapKey(icNoPreedit, h.trigger); });
    h.add(90, [&]() {
        expect(icNoPreedit.lastPreedit.empty(),
               "Non-Preedit IC must keep ClientPreedit empty");
        expect(icNoPreedit.inputPanel().auxUp().toString() == "Composing: 你好",
               "Non-Preedit IC must show Composing + partial text in AuxUp");
        h.tapKey(icNoPreedit, h.trigger);
    });
    h.add(60, [&]() {
        expect(icNoPreedit.inputPanel().auxUp().toString().empty(),
               "Non-Preedit AuxUp must be cleared on Final");
        expect(icNoPreedit.committed == std::vector<std::string>{"你好世界。"},
               "Non-Preedit IC must commit final text once");
    });

    // 3. Hold-to-Talk with auto-repeat immunity
    h.add(90, [&]() {
        h.sendKey(icHold, h.trigger, false);
        expect(h.addon.isRecording(), "press starts recording");
        for (int i = 0; i < 3; ++i) {
            expect(h.sendKey(icHold, h.trigger, false).consumed(),
                   "auto-repeat must be swallowed");
            expect(h.addon.isRecording(),
                   "auto-repeat must not stop recording");
        }
    });
    h.add(340, [&]() { h.sendKey(icHold, h.trigger, true); });
    h.add(60, [&]() {
        expect(!h.addon.isRecording(),
               "releasing after hold threshold must stop recording");
        expect(icHold.committed == std::vector<std::string>{"你好世界。"},
               "hold-to-talk release must commit final text");
    });

    // 10. Password / Disable ICs ignore trigger hotkey
    h.add(90, [&]() {
        expect(h.sendKey(icPassword, h.trigger, false).passedThrough(),
               "Password IC must not consume trigger hotkey");
        expect(!h.addon.isRecording(), "Password IC must not start recording");
        expect(h.sendKey(icDisable, h.trigger, false).passedThrough(),
               "Disable IC must not consume trigger hotkey");
        expect(!h.addon.isRecording(), "Disable IC must not start recording");
    });

    // 12. Long non-Preedit AuxUp preview truncates with "..." and invalid UTF-8 is sanitized
    h.add(90, [&]() {
        h.tapKey(icNoPreedit, h.trigger);
        captured = h.captureSession();
    });
    h.add(50, [&]() {
        std::string longCjk;
        for (int i = 0; i < 40; ++i) {
            longCjk += "中";
        }
        longCjk.push_back(static_cast<char>(0xFF)); // invalid UTF-8 byte
        captured.cb(AsrEvent{captured.id, AsrEventKind::Partial, longCjk});
    });
    h.add(30, [&]() {
        const std::string aux = icNoPreedit.inputPanel().auxUp().toString();
        expect(aux.find("...") != std::string::npos,
               "long non-Preedit AuxUp must be truncated with ellipsis");
        expect(fcitx::utf8::validate(aux),
               "sanitized AuxUp must be valid UTF-8");
        captured.cb(AsrEvent{captured.id, AsrEventKind::Final,
                             std::string("ok\xFF" "done", 7)});
    });
    h.add(30, [&]() {
        expect(!icNoPreedit.committed.empty() &&
                   icNoPreedit.committed.back() == "okdone",
               "invalid UTF-8 bytes must be stripped from committed text");
    });

    h.run();
    std::cout << "[PASS] testAddonBasicFlows\n";
}

void testAddonCancelAndInterruptFlows() {
    AddonTestHarness h;
    TestInputContext icCancel(h.instance);
    icCancel.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    TestInputContext icFinEsc(h.instance);
    icFinEsc.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    TestInputContext icFinType(h.instance);
    icFinType.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    TestInputContext icPanel(h.instance);
    icPanel.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    TestInputContext icTail(h.instance);
    icTail.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    CapturedSession stale;

    // 4. Escape cancel + stale session event rejection
    h.add(1, [&]() {
        h.sendKey(icCancel, h.trigger, false);
        stale = h.captureSession();
    });
    h.add(90, [&]() {
        expect(h.addon.isRecording(), "recording active before Escape");
        expect(h.sendKey(icCancel, fcitx::Key(FcitxKey_Escape), false).consumed(),
               "Escape must be accepted");
        expect(!h.addon.isRecording() && !h.addon.isFinalizing(),
               "Escape must cancel immediately");
        expect(icCancel.lastPreedit.empty(),
               "Escape must clear ClientPreedit");
        expect(icCancel.inputPanel().auxUp().toString().empty(),
               "Escape must clear AuxUp");
        expect(h.sendKey(icCancel, fcitx::Key(FcitxKey_Escape), true).consumed(),
               "Escape release must be swallowed");
        if (stale.cb) {
            stale.cb(AsrEvent{stale.id, AsrEventKind::Final, "SHOULD_IGNORE"});
        }
    });
    h.add(30, [&]() {
        expect(icCancel.committed.empty(),
               "stale session event must never commit text");
    });

    // 5. Finalizing cancelled by Escape suppresses late Final
    h.add(90, [&]() {
        h.asrState->autoEmitFinalOnStop.store(false);
        h.tapKey(icFinEsc, h.trigger);
    });
    h.add(90, [&]() {
        h.tapKey(icFinEsc, h.trigger);
        expect(h.addon.isFinalizing(), "must enter Finalizing");
        stale = h.captureSession();
        expect(h.sendKey(icFinEsc, fcitx::Key(FcitxKey_Escape), false).consumed(),
               "Escape during Finalizing must be accepted");
        expect(!h.addon.isRecording() && !h.addon.isFinalizing(),
               "Escape during Finalizing must return to Idle");
        expect(icFinEsc.lastPreedit.empty() &&
                   icFinEsc.inputPanel().auxUp().toString().empty(),
               "Escape during Finalizing must clear UI");
        if (stale.cb) {
            stale.cb(AsrEvent{stale.id, AsrEventKind::Final, "LATE_ESC"});
        }
    });
    h.add(30, [&]() {
        expect(icFinEsc.committed.empty(),
               "late Final after Escape in Finalizing must not commit");
    });

    // 6. Finalizing cancelled by manual typing passes key through & suppresses late Final
    h.add(90, [&]() { h.tapKey(icFinType, h.trigger); });
    h.add(90, [&]() {
        h.tapKey(icFinType, h.trigger);
        expect(h.addon.isFinalizing(), "must enter Finalizing");
        stale = h.captureSession();
        expect(h.sendKey(icFinType, fcitx::Key(FcitxKey_a), false).passedThrough(),
               "manual typing key during Finalizing must pass through");
        expect(!h.addon.isRecording() && !h.addon.isFinalizing(),
               "manual typing during Finalizing must return to Idle");
        expect(icFinType.lastPreedit.empty() &&
                   icFinType.inputPanel().auxUp().toString().empty(),
               "manual typing during Finalizing must clear UI");
        expect(icFinType.committed == std::vector<std::string>{"你好"},
               "manual typing during Finalizing must commit partial text");
        if (stale.cb) {
            stale.cb(AsrEvent{stale.id, AsrEventKind::Final, "LATE_TYPE"});
        }
    });
    h.add(30, [&]() {
        h.asrState->autoEmitFinalOnStop.store(true);
        expect(icFinType.committed == std::vector<std::string>{"你好"},
               "late Final after manual typing in Finalizing must not commit again");
    });

    // 11. Pre-existing InputPanel state is cleared on startRecording,
    // and arrow key during Recording commits current partial text, stops, and passes through.
    h.add(90, [&]() {
        icPanel.inputPanel().setPreedit(fcitx::Text("pinyin"));
        icPanel.inputPanel().setAuxDown(fcitx::Text("cand"));
        h.tapKey(icPanel, h.trigger);
        expect(h.addon.isRecording(), "icPanel must start recording");
        expect(icPanel.inputPanel().preedit().empty() &&
                   icPanel.inputPanel().auxDown().empty(),
               "startRecording must reset pre-existing InputPanel state");
    });
    h.add(40, [&]() {
        expect(icPanel.lastPreedit == "你好",
               "icPanel must have active partial text before arrow key");
        expect(h.sendKey(icPanel, fcitx::Key(FcitxKey_Left), false).passedThrough(),
               "arrow key during Recording must pass through");
        expect(!h.addon.isRecording() && !h.addon.isFinalizing(),
               "arrow key during Recording must stop immediately");
        expect(icPanel.lastPreedit.empty() &&
                   icPanel.inputPanel().auxUp().toString().empty(),
               "arrow key during Recording must clear UI");
        expect(icPanel.committed == std::vector<std::string>{"你好"},
               "arrow key during Recording must commit partial text");
    });

    // 13. Cancelling during the 150ms tail window aborts cleanly without committing
    h.add(90, [&]() { h.tapKey(icTail, h.trigger); });
    h.add(90, [&]() {
        h.tapKey(icTail, h.trigger);
        expect(h.addon.isFinalizing(), "must enter Finalizing tail window");
        expect(icTail.committed.empty(),
               "must not commit immediately during 150ms tail window");
        h.sendKey(icTail, fcitx::Key(FcitxKey_Escape), false);
        expect(!h.addon.isFinalizing(), "Escape cancels during tail window");
    });
    h.add(60, [&]() {
        expect(icTail.committed.empty(),
               "cancelled tail window must never commit");
    });

    // Error event clears UI, returns to Idle, and tolerates missing notifications addon
    h.add(90, [&]() {
        h.tapKey(icCancel, h.trigger);
        stale = h.captureSession();
    });
    h.add(40, [&]() {
        stale.cb(AsrEvent{stale.id, AsrEventKind::Error, "network failed"});
    });
    h.add(30, [&]() {
        expect(!h.addon.isRecording() && !h.addon.isFinalizing(),
               "Error event must return addon to Idle");
        expect(icCancel.lastPreedit.empty() &&
                   icCancel.inputPanel().auxUp().toString().empty(),
               "Error event must clear UI");
        expect(icCancel.committed.empty(),
               "Error event must never commit text");
    });

    h.run();
    std::cout << "[PASS] testAddonCancelAndInterruptFlows\n";
}

void testAddonFocusAndResetFlows() {
    AddonTestHarness h;
    TestInputContext icFocusA(h.instance);
    icFocusA.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    TestInputContext icFocusB(h.instance);
    icFocusB.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    TestInputContext icReset(h.instance);
    icReset.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    CapturedSession stale;

    // 7. Focus switch during Finalizing cancels and never commits to either IC
    h.add(1, [&]() {
        h.asrState->autoEmitFinalOnStop.store(false);
        h.addon.handleFocusIn(&icFocusA);
        h.tapKey(icFocusA, h.trigger);
    });
    h.add(90, [&]() {
        h.tapKey(icFocusA, h.trigger);
        expect(h.addon.isFinalizing(), "must enter Finalizing");
        stale = h.captureSession();
        h.addon.handleFocusOut(&icFocusA);
        h.addon.handleFocusIn(&icFocusB);
        expect(!h.addon.isRecording() && !h.addon.isFinalizing(),
               "focusOut during Finalizing must cancel immediately");
        expect(icFocusA.lastPreedit.empty() &&
                   icFocusA.inputPanel().auxUp().toString().empty(),
               "focusOut during Finalizing must clear UI on original IC");
        if (stale.cb) {
            stale.cb(AsrEvent{stale.id, AsrEventKind::Final, "LATE_FOCUS"});
        }
    });
    h.add(30, [&]() {
        expect(icFocusA.committed.empty() && icFocusB.committed.empty(),
               "late Final after focus switch must not commit to either IC");
    });

    // 8. Focus switch during Recording (even FocusIn(B) without FocusOut(A)) cancels cleanly
    h.add(90, [&]() {
        h.asrState->autoEmitFinalOnStop.store(true);
        h.addon.handleFocusIn(&icFocusA);
        h.tapKey(icFocusA, h.trigger);
    });
    h.add(90, [&]() {
        h.addon.handleFocusIn(&icFocusB);
        expect(!h.addon.isRecording() && !h.addon.isFinalizing(),
               "FocusIn(B) without FocusOut(A) must cancel Recording");
        expect(icFocusA.lastPreedit.empty(),
               "FocusIn(B) must clear UI on original IC");
    });
    h.add(30, [&]() {
        expect(icFocusA.committed.empty() && icFocusB.committed.empty(),
               "cancelled session on FocusIn(B) must not commit");
    });

    // 9. Client InputContextReset (e.g., arrow key / click) cancels active session
    // so re-activating starts fresh instead of committing the previous text.
    h.add(90, [&]() {
        h.asrState->autoEmitFinalOnStop.store(true);
        h.tapKey(icReset, h.trigger);
    });
    h.add(90, [&]() {
        expect(icReset.lastPreedit == "你好",
               "reset test must have active preedit before reset");
        h.addon.handleReset(&icReset);
        expect(!h.addon.isRecording() && !h.addon.isFinalizing(),
               "InputContextReset during Recording must cancel immediately");
        expect(icReset.lastPreedit.empty() &&
                   icReset.inputPanel().auxUp().toString().empty(),
               "InputContextReset must clear UI");
        expect(icReset.committed.empty(),
               "InputContextReset must not commit previous recognition");
    });
    h.add(90, [&]() {
        // Re-activating starts a fresh recording instead of stopping/committing old one.
        h.asrState->autoEmitFinalOnStop.store(false);
        h.tapKey(icReset, h.trigger);
        expect(h.addon.isRecording(),
               "trigger after reset must start a new recording session");
    });
    h.add(90, [&]() {
        expect(icReset.committed.empty(),
               "re-activating after reset must not commit previous text");

        // Also verify reset cancels Finalizing and suppresses late Final.
        h.tapKey(icReset, h.trigger);
        expect(h.addon.isFinalizing(), "must enter Finalizing");
        stale = h.captureSession();
        h.addon.handleReset(&icReset);
        expect(!h.addon.isRecording() && !h.addon.isFinalizing(),
               "InputContextReset during Finalizing must cancel immediately");
        if (stale.cb) {
            stale.cb(AsrEvent{stale.id, AsrEventKind::Final, "LATE_RESET"});
        }
    });
    h.add(30, [&]() {
        h.asrState->autoEmitFinalOnStop.store(true);
        expect(icReset.committed.empty(),
               "late Final after reset in Finalizing must not commit");
    });

    h.run();
    std::cout << "[PASS] testAddonFocusAndResetFlows\n";
}

void testAddonPunctuationModes() {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    CapturedSession cap;

    auto setMode = [&](const char *mode) {
        fcitx::RawConfig raw;
        raw.setValueByPath("Engine", "DoubaoIme");
        raw.setValueByPath("TextProcessing/PunctuationMode", mode);
        h.addon.setConfig(raw);
    };

    // StripTrailing filters both Partial preedit and Final commit
    h.add(1, [&]() {
        setMode("Omit Trailing Punctuation");
        h.tapKey(ic, h.trigger);
        cap = h.captureSession();
    });
    h.add(40, [&]() {
        cap.cb(AsrEvent{cap.id, AsrEventKind::Partial, "明天去那里玩？"});
    });
    h.add(30, [&]() {
        expect(ic.lastPreedit == "明天去那里玩",
               "StripTrailing must filter Partial preedit");
        cap.cb(AsrEvent{cap.id, AsrEventKind::Final, "你好。"});
    });
    h.add(30, [&]() {
        expect(ic.committed.size() == 1 && ic.committed.back() == "你好",
               "StripTrailing must filter Final commit");
    });

    // StripAll filters both Partial preedit and Final commit
    h.add(90, [&]() {
        setMode("Omit All Punctuation");
        h.tapKey(ic, h.trigger);
        cap = h.captureSession();
    });
    h.add(40, [&]() {
        cap.cb(AsrEvent{cap.id, AsrEventKind::Partial, "天啊！他是谁？"});
    });
    h.add(30, [&]() {
        expect(ic.lastPreedit == "天啊他是谁",
               "StripAll must filter Partial preedit");
        cap.cb(AsrEvent{cap.id, AsrEventKind::Final, "天啊！他是谁？"});
    });
    h.add(30, [&]() {
        expect(ic.committed.size() == 2 && ic.committed.back() == "天啊他是谁",
               "StripAll must filter Final commit");
    });

    // ReplaceWithSpace filters both Partial preedit and Final commit
    h.add(90, [&]() {
        setMode("Replace Punctuation with Space");
        h.tapKey(ic, h.trigger);
        cap = h.captureSession();
    });
    h.add(40, [&]() {
        cap.cb(AsrEvent{cap.id, AsrEventKind::Partial, "天啊！他是谁？"});
    });
    h.add(30, [&]() {
        expect(ic.lastPreedit == "天啊 他是谁",
               "ReplaceWithSpace must filter Partial preedit");
        cap.cb(AsrEvent{cap.id, AsrEventKind::Final, "天啊！他是谁？"});
    });
    h.add(30, [&]() {
        expect(ic.committed.size() == 3 && ic.committed.back() == "天啊 他是谁",
               "ReplaceWithSpace must filter Final commit");
    });

    h.run();
    std::cout << "[PASS] testAddonPunctuationModes\n";
}

} // namespace

int main() {
    try {
        testConfigRoundTrip();
        testHotkeyTracker();
        ScopedEnvDir cfgDir("XDG_CONFIG_HOME", "fcitx5_dictation_addon_cfg");
        ScopedEnvDir dataDir("XDG_DATA_HOME", "fcitx5_dictation_addon_data");
        testAddonBasicFlows();
        testAddonCancelAndInterruptFlows();
        testAddonFocusAndResetFlows();
        testAddonPunctuationModes();
        std::cout << "ALL ADDON TESTS PASSED\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "TEST FAILED: " << e.what() << "\n";
        return 1;
    }
}
