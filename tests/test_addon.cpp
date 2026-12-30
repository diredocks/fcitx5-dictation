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

using namespace fcitx::voice;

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
    ScopedEnvDir cfgDir("XDG_CONFIG_HOME", "fcitx5_voice_cfg");
    const auto iniPath = cfgDir.path() / "voice.conf";

    VoiceConfig cfg;
    cfg.triggerKey.setValue(fcitx::KeyList{fcitx::Key("Alt_R")});
    cfg.triggerMode.setValue(TriggerMode::Hold);
    cfg.engine.setValue(AsrEngine::AgyCli);
    cfg.theme.setValue(UiTheme::Capsule);
    cfg.silenceAutoStop.setValue(true);
    cfg.silenceDurationMs.setValue(3500);
    cfg.agyCliProxyUrl.setValue("http://127.0.0.1:7890");

    expect(fcitx::safeSaveAsIni(cfg, iniPath.string()),
           "safeSaveAsIni must succeed");

    VoiceConfig loaded;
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
    expect(loaded.silenceAutoStop.value(), "silenceAutoStop mismatch");
    expect(loaded.silenceDurationMs.value() == 3500,
           "silenceDurationMs mismatch");
    expect(loaded.agyCliProxyUrl.value() == "http://127.0.0.1:7890",
           "agyCliProxyUrl round-trip mismatch");
    std::cout << "[PASS] testConfigRoundTrip\n";
}

void testHotkeyTracker() {
    HotkeyTracker tracker;
    const fcitx::KeyList triggers{fcitx::Key("Control+Alt+M")};
    const fcitx::Key rawLower("Control+Alt+m");

    // Case-normalized press starts recording
    auto d = tracker.processKey(rawLower, rawLower.normalize(), false, triggers,
                                TriggerMode::TapOrHold, SessionPhase::Idle);
    expect(d.consumeEvent && d.action == HotkeyAction::Start,
           "lowercase chord must match normalized trigger");

    // Auto-repeat while held is suppressed
    d = tracker.processKey(rawLower, rawLower.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording);
    expect(d.consumeEvent && d.action == HotkeyAction::None,
           "auto-repeat must be swallowed");

    // Quick release stays latched in TapOrHold mode
    d = tracker.processKey(rawLower, rawLower.normalize(), true, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording);
    expect(d.consumeEvent && d.action == HotkeyAction::None,
           "quick tap release must stay latched");

    // Bare modifier chord interruption cancels and passes through
    tracker.reset();
    const fcitx::KeyList modTriggers{fcitx::Key("Alt_R")};
    const fcitx::Key altR("Alt_R");
    d = tracker.processKey(altR, altR.normalize(), false, modTriggers,
                           TriggerMode::TapOrHold, SessionPhase::Idle);
    expect(d.consumeEvent && d.action == HotkeyAction::Start,
           "Alt_R starts recording");
    const fcitx::Key altT("Alt+t");
    d = tracker.processKey(altT, altT.normalize(), false, modTriggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording);
    expect(!d.consumeEvent && d.action == HotkeyAction::Cancel,
           "Alt_R + T chord must cancel and pass through");

    // Finalizing: Escape cancels and consumes; pure modifier is ignored;
    // manual typing cancels and passes through.
    tracker.reset();
    const fcitx::Key esc(FcitxKey_Escape);
    d = tracker.processKey(esc, esc.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Finalizing);
    expect(d.consumeEvent && d.action == HotkeyAction::Cancel,
           "Escape during Finalizing must cancel and consume");

    const fcitx::Key ctrl(FcitxKey_Control_L);
    d = tracker.processKey(ctrl, ctrl.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Finalizing);
    expect(!d.consumeEvent && d.action == HotkeyAction::None,
           "pure modifier during Finalizing must not cancel");

    const fcitx::Key letterA(FcitxKey_a);
    d = tracker.processKey(letterA, letterA.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Finalizing);
    expect(!d.consumeEvent && d.action == HotkeyAction::Cancel,
           "typing key during Finalizing must cancel and pass through");

    const fcitx::Key bs(FcitxKey_BackSpace);
    d = tracker.processKey(bs, bs.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Finalizing);
    expect(!d.consumeEvent && d.action == HotkeyAction::Cancel,
           "BackSpace during Finalizing must cancel and pass through");

    std::cout << "[PASS] testHotkeyTracker\n";
}

void testVoiceAddonFlows() {
    ScopedEnvDir cfgDir("XDG_CONFIG_HOME", "fcitx5_voice_addon_cfg");
    ScopedEnvDir dataDir("XDG_DATA_HOME", "fcitx5_voice_addon_data");

    char arg0[] = "test-addon";
    char arg1[] = "--disable=all";
    char *argv[] = {arg0, arg1, nullptr};

    fcitx::Instance instance(2, argv);
    auto asrState = std::make_shared<FakeAsrState>();
    auto audioFactory = [](std::string &) -> std::unique_ptr<AudioCaptureBackend> {
        return std::make_unique<FakeAudioBackend>(
            std::vector<int16_t>(50, 3000));
    };
    auto asrFactory =
        [asrState](AsrEngine, ThreadReaper &) -> std::unique_ptr<AsrProvider> {
        return std::make_unique<FakeAsrProvider>(asrState);
    };

    VoiceAddon addon(&instance, audioFactory, asrFactory);
    {
        fcitx::RawConfig raw;
        raw.setValueByPath("Engine", "DoubaoIme");
        raw.setValueByPath("AgyCliProxyUrl", "http://127.0.0.1:7890");
        addon.setConfig(raw);
    }
    const fcitx::Key trigger("Control+Alt+m");

    TestInputContext icPreedit(instance);
    icPreedit.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    TestInputContext icNoPreedit(instance);
    icNoPreedit.setCapabilityFlags(fcitx::CapabilityFlags{});
    TestInputContext icHold(instance);
    icHold.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    TestInputContext icCancel(instance);
    icCancel.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);

    uint64_t staleSid = 0;
    AsrEventCallback staleCb;

    StepRunner runner(instance.eventLoop());

    // 1. Preedit-capable IC: tap toggle -> streaming ClientPreedit + AuxUp -> commit
    runner.add(1, [&]() {
        fcitx::KeyEvent press1(&icPreedit, trigger, false);
        addon.handleKeyEvent(press1);
        expect(press1.filtered() && press1.accepted(),
               "trigger press must be accepted");
        fcitx::KeyEvent rel1(&icPreedit, trigger, true);
        addon.handleKeyEvent(rel1);
        expect(addon.isRecording(), "tap release must keep recording active");
        {
            std::scoped_lock lock(asrState->mutex);
            expect(asrState->lastParams.proxy_url.empty(),
                   "Doubao session must not receive AgyCli proxy_url");
        }
    });
    runner.add(40, [&]() {
        expect(icPreedit.lastPreedit == "你好",
               "Preedit-capable IC must show streaming ClientPreedit");
        expect(icPreedit.inputPanel().auxUp().toString() == "Composing",
               "Classic AuxUp must show Composing while partial text streams");

        fcitx::KeyEvent press2(&icPreedit, trigger, false);
        addon.handleKeyEvent(press2);
        fcitx::KeyEvent rel2(&icPreedit, trigger, true);
        addon.handleKeyEvent(rel2);
    });
    runner.add(40, [&]() {
        expect(!addon.isRecording() && !addon.isFinalizing(),
               "addon must return to Idle after Final");
        expect(icPreedit.lastPreedit.empty(),
               "ClientPreedit must be cleared on Final");
        expect(icPreedit.inputPanel().auxUp().toString().empty(),
               "AuxUp must be cleared on Final");
        expect(icPreedit.committed == std::vector<std::string>{"你好世界。"},
               "final text must be committed once");
    });

    // 2. Non-Preedit IC: ClientPreedit stays empty, AuxUp shows partial text
    runner.add(10, [&]() {
        fcitx::KeyEvent press1(&icNoPreedit, trigger, false);
        addon.handleKeyEvent(press1);
        fcitx::KeyEvent rel1(&icNoPreedit, trigger, true);
        addon.handleKeyEvent(rel1);
    });
    runner.add(40, [&]() {
        expect(icNoPreedit.lastPreedit.empty(),
               "Non-Preedit IC must keep ClientPreedit empty");
        expect(icNoPreedit.inputPanel().auxUp().toString() == "Composing: 你好",
               "Non-Preedit IC must show Composing + partial text in AuxUp");

        fcitx::KeyEvent press2(&icNoPreedit, trigger, false);
        addon.handleKeyEvent(press2);
        fcitx::KeyEvent rel2(&icNoPreedit, trigger, true);
        addon.handleKeyEvent(rel2);
    });
    runner.add(40, [&]() {
        expect(icNoPreedit.inputPanel().auxUp().toString().empty(),
               "Non-Preedit AuxUp must be cleared on Final");
        expect(icNoPreedit.committed == std::vector<std::string>{"你好世界。"},
               "Non-Preedit IC must commit final text once");
    });

    // 3. Hold-to-Talk with auto-repeat immunity
    runner.add(10, [&]() {
        fcitx::KeyEvent press(&icHold, trigger, false);
        addon.handleKeyEvent(press);
        expect(addon.isRecording(), "press starts recording");
        for (int i = 0; i < 3; ++i) {
            fcitx::KeyEvent repeat(&icHold, trigger, false);
            addon.handleKeyEvent(repeat);
            expect(repeat.filtered() && repeat.accepted(),
                   "auto-repeat must be swallowed");
            expect(addon.isRecording(),
                   "auto-repeat must not stop recording");
        }
    });
    runner.add(340, [&]() {
        fcitx::KeyEvent release(&icHold, trigger, true);
        addon.handleKeyEvent(release);
    });
    runner.add(40, [&]() {
        expect(!addon.isRecording(),
               "releasing after hold threshold must stop recording");
        expect(icHold.committed == std::vector<std::string>{"你好世界。"},
               "hold-to-talk release must commit final text");
    });

    // 4. Escape cancel + stale session event rejection
    runner.add(10, [&]() {
        fcitx::KeyEvent press(&icCancel, trigger, false);
        addon.handleKeyEvent(press);
        staleSid = addon.activeSessionId();
        std::scoped_lock lock(asrState->mutex);
        staleCb = asrState->lastCallback;
    });
    runner.add(30, [&]() {
        expect(addon.isRecording(), "recording active before Escape");
        fcitx::KeyEvent esc(&icCancel, fcitx::Key(FcitxKey_Escape), false);
        addon.handleKeyEvent(esc);
        expect(esc.filtered() && esc.accepted(), "Escape must be accepted");
        expect(!addon.isRecording() && !addon.isFinalizing(),
               "Escape must cancel immediately");
        expect(icCancel.lastPreedit.empty(),
               "Escape must clear ClientPreedit");
        expect(icCancel.inputPanel().auxUp().toString().empty(),
               "Escape must clear AuxUp");
        if (staleCb) {
            staleCb(AsrEvent{staleSid, AsrEventKind::Final, "SHOULD_IGNORE"});
        }
    });
    runner.add(30, [&]() {
        expect(icCancel.committed.empty(),
               "stale session event must never commit text");
    });

    // 5. Finalizing cancelled by Escape suppresses late Final
    TestInputContext icFinEsc(instance);
    icFinEsc.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    runner.add(10, [&]() {
        asrState->autoEmitFinalOnStop.store(false);
        fcitx::KeyEvent press1(&icFinEsc, trigger, false);
        addon.handleKeyEvent(press1);
        fcitx::KeyEvent rel1(&icFinEsc, trigger, true);
        addon.handleKeyEvent(rel1);
    });
    runner.add(40, [&]() {
        fcitx::KeyEvent press2(&icFinEsc, trigger, false);
        addon.handleKeyEvent(press2);
        fcitx::KeyEvent rel2(&icFinEsc, trigger, true);
        addon.handleKeyEvent(rel2);
        expect(addon.isFinalizing(), "must enter Finalizing");
        staleSid = addon.activeSessionId();
        {
            std::scoped_lock lock(asrState->mutex);
            staleCb = asrState->lastCallback;
        }
        fcitx::KeyEvent esc(&icFinEsc, fcitx::Key(FcitxKey_Escape), false);
        addon.handleKeyEvent(esc);
        expect(esc.filtered() && esc.accepted(),
               "Escape during Finalizing must be accepted");
        expect(!addon.isRecording() && !addon.isFinalizing(),
               "Escape during Finalizing must return to Idle");
        expect(icFinEsc.lastPreedit.empty() &&
                   icFinEsc.inputPanel().auxUp().toString().empty(),
               "Escape during Finalizing must clear UI");
        if (staleCb) {
            staleCb(AsrEvent{staleSid, AsrEventKind::Final, "LATE_ESC"});
        }
    });
    runner.add(30, [&]() {
        expect(icFinEsc.committed.empty(),
               "late Final after Escape in Finalizing must not commit");
    });

    // 6. Finalizing cancelled by manual typing passes key through & suppresses late Final
    TestInputContext icFinType(instance);
    icFinType.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    runner.add(10, [&]() {
        fcitx::KeyEvent press1(&icFinType, trigger, false);
        addon.handleKeyEvent(press1);
        fcitx::KeyEvent rel1(&icFinType, trigger, true);
        addon.handleKeyEvent(rel1);
    });
    runner.add(40, [&]() {
        fcitx::KeyEvent press2(&icFinType, trigger, false);
        addon.handleKeyEvent(press2);
        fcitx::KeyEvent rel2(&icFinType, trigger, true);
        addon.handleKeyEvent(rel2);
        expect(addon.isFinalizing(), "must enter Finalizing");
        staleSid = addon.activeSessionId();
        {
            std::scoped_lock lock(asrState->mutex);
            staleCb = asrState->lastCallback;
        }
        fcitx::KeyEvent keyA(&icFinType, fcitx::Key(FcitxKey_a), false);
        addon.handleKeyEvent(keyA);
        expect(!keyA.filtered() && !keyA.accepted(),
               "manual typing key during Finalizing must pass through");
        expect(!addon.isRecording() && !addon.isFinalizing(),
               "manual typing during Finalizing must return to Idle");
        expect(icFinType.lastPreedit.empty() &&
                   icFinType.inputPanel().auxUp().toString().empty(),
               "manual typing during Finalizing must clear UI");
        if (staleCb) {
            staleCb(AsrEvent{staleSid, AsrEventKind::Final, "LATE_TYPE"});
        }
    });
    runner.add(30, [&]() {
        asrState->autoEmitFinalOnStop.store(true);
        expect(icFinType.committed.empty(),
               "late Final after manual typing in Finalizing must not commit");
    });

    // 7. Focus switch during Finalizing cancels and never commits to either IC
    TestInputContext icFocusA(instance);
    icFocusA.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    TestInputContext icFocusB(instance);
    icFocusB.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    runner.add(10, [&]() {
        asrState->autoEmitFinalOnStop.store(false);
        addon.handleFocusIn(&icFocusA);
        fcitx::KeyEvent press1(&icFocusA, trigger, false);
        addon.handleKeyEvent(press1);
        fcitx::KeyEvent rel1(&icFocusA, trigger, true);
        addon.handleKeyEvent(rel1);
    });
    runner.add(40, [&]() {
        fcitx::KeyEvent press2(&icFocusA, trigger, false);
        addon.handleKeyEvent(press2);
        fcitx::KeyEvent rel2(&icFocusA, trigger, true);
        addon.handleKeyEvent(rel2);
        expect(addon.isFinalizing(), "must enter Finalizing");
        staleSid = addon.activeSessionId();
        {
            std::scoped_lock lock(asrState->mutex);
            staleCb = asrState->lastCallback;
        }
        addon.handleFocusOut(&icFocusA);
        addon.handleFocusIn(&icFocusB);
        expect(!addon.isRecording() && !addon.isFinalizing(),
               "focusOut during Finalizing must cancel immediately");
        expect(icFocusA.lastPreedit.empty() &&
                   icFocusA.inputPanel().auxUp().toString().empty(),
               "focusOut during Finalizing must clear UI on original IC");
        if (staleCb) {
            staleCb(AsrEvent{staleSid, AsrEventKind::Final, "LATE_FOCUS"});
        }
    });
    runner.add(30, [&]() {
        expect(icFocusA.committed.empty() && icFocusB.committed.empty(),
               "late Final after focus switch must not commit to either IC");
    });

    // 8. Focus switch during Recording then stop cancels cleanly
    runner.add(10, [&]() {
        asrState->autoEmitFinalOnStop.store(true);
        addon.handleFocusIn(&icFocusA);
        fcitx::KeyEvent press1(&icFocusA, trigger, false);
        addon.handleKeyEvent(press1);
        fcitx::KeyEvent rel1(&icFocusA, trigger, true);
        addon.handleKeyEvent(rel1);
    });
    runner.add(40, [&]() {
        addon.handleFocusOut(&icFocusA);
        addon.handleFocusIn(&icFocusB);
        expect(icFocusA.lastPreedit.empty(),
               "focusOut during Recording must clear UI on original IC");
        fcitx::KeyEvent press2(&icFocusB, trigger, false);
        addon.handleKeyEvent(press2);
        fcitx::KeyEvent rel2(&icFocusB, trigger, true);
        addon.handleKeyEvent(rel2);
        expect(!addon.isRecording() && !addon.isFinalizing(),
               "stopping after focusOut must cancel instead of finalizing");
    });
    runner.add(30, [&]() {
        expect(icFocusA.committed.empty() && icFocusB.committed.empty(),
               "stopping unfocused IC must not commit to either IC");
    });

    // 9. Client InputContextReset (e.g., arrow key / click) cancels active session
    // so re-activating starts fresh instead of committing the previous text.
    TestInputContext icReset(instance);
    icReset.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    runner.add(10, [&]() {
        asrState->autoEmitFinalOnStop.store(true);
        fcitx::KeyEvent press1(&icReset, trigger, false);
        addon.handleKeyEvent(press1);
        fcitx::KeyEvent rel1(&icReset, trigger, true);
        addon.handleKeyEvent(rel1);
    });
    runner.add(40, [&]() {
        expect(icReset.lastPreedit == "你好",
               "reset test must have active preedit before reset");
        addon.handleReset(&icReset);
        expect(!addon.isRecording() && !addon.isFinalizing(),
               "InputContextReset during Recording must cancel immediately");
        expect(icReset.lastPreedit.empty() &&
                   icReset.inputPanel().auxUp().toString().empty(),
               "InputContextReset must clear UI");
        expect(icReset.committed.empty(),
               "InputContextReset must not commit previous recognition");

        // Re-activating starts a fresh recording instead of stopping/committing old one.
        asrState->autoEmitFinalOnStop.store(false);
        fcitx::KeyEvent press2(&icReset, trigger, false);
        addon.handleKeyEvent(press2);
        fcitx::KeyEvent rel2(&icReset, trigger, true);
        addon.handleKeyEvent(rel2);
        expect(addon.isRecording(),
               "trigger after reset must start a new recording session");
    });
    runner.add(40, [&]() {
        expect(icReset.committed.empty(),
               "re-activating after reset must not commit previous text");

        // Also verify reset cancels Finalizing and suppresses late Final.
        fcitx::KeyEvent press3(&icReset, trigger, false);
        addon.handleKeyEvent(press3);
        fcitx::KeyEvent rel3(&icReset, trigger, true);
        addon.handleKeyEvent(rel3);
        expect(addon.isFinalizing(), "must enter Finalizing");
        staleSid = addon.activeSessionId();
        {
            std::scoped_lock lock(asrState->mutex);
            staleCb = asrState->lastCallback;
        }
        addon.handleReset(&icReset);
        expect(!addon.isRecording() && !addon.isFinalizing(),
               "InputContextReset during Finalizing must cancel immediately");
        if (staleCb) {
            staleCb(AsrEvent{staleSid, AsrEventKind::Final, "LATE_RESET"});
        }
    });
    runner.add(30, [&]() {
        asrState->autoEmitFinalOnStop.store(true);
        expect(icReset.committed.empty(),
               "late Final after reset in Finalizing must not commit");
    });

    runner.run();
    std::cout << "[PASS] testVoiceAddonFlows\n";
}

} // namespace

int main() {
    try {
        testConfigRoundTrip();
        testHotkeyTracker();
        testVoiceAddonFlows();
        std::cout << "ALL ADDON TESTS PASSED\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "TEST FAILED: " << e.what() << "\n";
        return 1;
    }
}
