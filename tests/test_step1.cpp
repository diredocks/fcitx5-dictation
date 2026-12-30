#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <fcitx-config/iniparser.h>
#include <fcitx-config/rawconfig.h>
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

#include "core/addon.h"
#include "core/asr_provider.h"
#include "core/config.h"
#include "core/pulse_capture.h"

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
        const char *old = std::getenv(envName_);
        if (old) {
            hadOld_ = true;
            oldValue_ = old;
        }
        path_ = std::filesystem::temp_directory_path() /
                (prefix + "_" +
                 std::to_string(
                     std::chrono::steady_clock::now().time_since_epoch().count()));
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
    FakeAudioBackend(std::vector<int16_t> amplitudeSchedule)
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
    std::atomic<int> startCount{0};
    std::atomic<int> stopCount{0};
    std::atomic<int> cancelCount{0};
    std::atomic<uint64_t> lastSessionId{0};
    AsrEventCallback lastCallback;
    std::shared_ptr<PcmRingBuffer> lastBuffer;
    std::mutex mutex;
};

class FakeAsrProvider final : public AsrProvider {
public:
    explicit FakeAsrProvider(std::shared_ptr<FakeAsrState> state)
        : state_(std::move(state)) {}

    void start(const AsrSessionParams &params,
               std::shared_ptr<PcmRingBuffer> audioBuffer,
               AsrEventCallback callback) override {
        {
            std::scoped_lock lock(state_->mutex);
            state_->lastSessionId.store(params.session_id);
            state_->lastCallback = callback;
            state_->lastBuffer = audioBuffer;
        }
        state_->startCount.fetch_add(1);
        if (callback) {
            callback(AsrEvent{params.session_id, AsrEventKind::Ready, {}});
            callback(
                AsrEvent{params.session_id, AsrEventKind::Partial, "你好"});
        }
    }

    void stop() override {
        state_->stopCount.fetch_add(1);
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

    void cancel() override { state_->cancelCount.fetch_add(1); }

private:
    std::shared_ptr<FakeAsrState> state_;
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

void testConfigRoundTrip() {
    ScopedEnvDir cfgDir("XDG_CONFIG_HOME", "fcitx5_voice_cfg");
    const auto iniPath = cfgDir.path() / "voice.conf";

    VoiceConfig cfg;
    cfg.triggerKey.setValue(fcitx::KeyList{fcitx::Key("Alt_R")});
    cfg.triggerMode.setValue(TriggerMode::Hold);
    cfg.engine.setValue(AsrEngine::AgyCli);
    cfg.theme.setValue(UiTheme::Capsule);
    cfg.proxyUrl.setValue("http://127.0.0.1:7890");
    cfg.proxyForDoubao.setValue(true);
    cfg.silenceAutoStop.setValue(true);
    cfg.silenceDurationMs.setValue(3500);
    cfg.vocabulary.setValue(std::vector<std::string>{"Fcitx5", "Antigravity"});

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
    expect(loaded.proxyUrl.value() == "http://127.0.0.1:7890",
           "proxyUrl round-trip mismatch");
    expect(loaded.proxyForDoubao.value() == true,
           "proxyForDoubao round-trip mismatch");
    expect(loaded.silenceAutoStop.value() == true,
           "silenceAutoStop round-trip mismatch");
    expect(loaded.silenceDurationMs.value() == 3500,
           "silenceDurationMs round-trip mismatch");
    expect(loaded.vocabulary.value().size() == 2 &&
               loaded.vocabulary.value()[0] == "Fcitx5" &&
               loaded.vocabulary.value()[1] == "Antigravity",
           "vocabulary round-trip mismatch");
    std::cout << "[PASS] testConfigRoundTrip\n";
}

void testRmsAndRingBuffer() {
    std::vector<int16_t> silence(160, 0);
    expect(computeRms(silence) == 0.0f, "RMS of silence must be 0");

    std::vector<int16_t> fullScale(160, 32767);
    const float fullRms = computeRms(fullScale);
    expect(fullRms > 0.99f && fullRms <= 1.0f,
           "RMS of full-scale square wave must be ~1.0");

    std::vector<int16_t> sine(1600);
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = static_cast<int16_t>(
            16384.0 * std::sin(2.0 * 3.14159265358979 * i / 160.0));
    }
    const float sineRms = computeRms(sine);
    expect(sineRms > 0.34f && sineRms < 0.37f,
           "RMS of half-scale sine wave must be ~0.3535");

    // Wrap-around and overflow oldest-drop
    PcmRingBuffer buf(10);
    std::vector<int16_t> first = {1, 2, 3, 4, 5, 6};
    buf.write(first);
    expect(buf.available() == 6, "buffer available should be 6");
    std::vector<int16_t> drain;
    std::stop_source ss;
    expect(buf.read(drain, 4, ss.get_token()) == PcmRingBuffer::ReadStatus::Ok,
           "read 4 should succeed");
    expect(drain.size() == 4 && drain[0] == 1 && drain[3] == 4,
           "first read contents mismatch");

    // Write 8 more -> 2 remaining + 8 new = 10 (exact wrap-around)
    std::vector<int16_t> second = {7, 8, 9, 10, 11, 12, 13, 14};
    buf.write(second);
    expect(buf.available() == 10, "wrap-around available should be 10");
    expect(buf.droppedSamples() == 0, "no samples dropped yet");

    // Write 3 more -> drops oldest 3 (5, 6, 7)
    std::vector<int16_t> third = {15, 16, 17};
    buf.write(third);
    expect(buf.available() == 10, "overflow available capped at capacity");
    expect(buf.droppedSamples() == 3, "3 oldest samples must be dropped");

    const auto all = buf.drainAll();
    expect(all.size() == 10 && all.front() == 8 && all.back() == 17,
           "overflow should preserve newest samples");

    // readFrame + partial EOF frame
    std::vector<int16_t> frameData = {10, 20, 30, 40, 50};
    buf.write(frameData);
    buf.markEof();
    std::array<int16_t, 4> frame{};
    std::size_t n = 0;
    expect(buf.readFrame(frame, n, ss.get_token()) ==
               PcmRingBuffer::ReadStatus::Ok &&
               n == 4 && frame[0] == 10 && frame[3] == 40,
           "first readFrame mismatch");
    expect(buf.readFrame(frame, n, ss.get_token()) ==
               PcmRingBuffer::ReadStatus::Ok &&
               n == 1 && frame[0] == 50,
           "trailing partial frame mismatch");
    expect(buf.readFrame(frame, n, ss.get_token()) ==
               PcmRingBuffer::ReadStatus::Eof,
           "subsequent readFrame must return Eof");

    // abort behavior
    PcmRingBuffer abortedBuf(10);
    abortedBuf.abort();
    expect(abortedBuf.read(drain, 4, ss.get_token()) ==
               PcmRingBuffer::ReadStatus::Aborted,
           "aborted buffer must return Aborted");

    std::cout << "[PASS] testRmsAndRingBuffer\n";
}

void testPulseCaptureLifecycle() {
    ThreadReaper reaper;

    // 1. Speech followed by silence triggers onLevel and onSilenceTimeout
    std::vector<int16_t> schedule;
    for (int i = 0; i < 6; ++i) {
        schedule.push_back(4000); // ~60ms loud speech
    }
    for (int i = 0; i < 15; ++i) {
        schedule.push_back(0); // 150ms silence
    }

    auto buffer = std::make_shared<PcmRingBuffer>();
    std::atomic<int> levels{0};
    std::atomic<int> timeouts{0};
    std::atomic<int> errors{0};

    PulseCapture capture(reaper, [schedule](std::string &) {
        return std::make_unique<FakeAudioBackend>(schedule);
    });
    CaptureOptions opts;
    opts.silenceAutoStop = true;
    opts.silenceDurationMs = 80;
    CaptureCallbacks cbs;
    cbs.onLevel = [&](uint64_t, float) { levels.fetch_add(1); };
    cbs.onSilenceTimeout = [&](uint64_t) { timeouts.fetch_add(1); };
    cbs.onError = [&](uint64_t, std::string) { errors.fetch_add(1); };

    capture.start(42, buffer, opts, std::move(cbs));
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    capture.stop();

    expect(levels.load() > 0, "PulseCapture must emit RMS level updates");
    expect(timeouts.load() == 1,
           "PulseCapture must emit exactly one post-speech silence timeout");
    expect(errors.load() == 0, "unexpected capture error");

    // 2. Stream open failure reports error and aborts buffer
    auto errBuffer = std::make_shared<PcmRingBuffer>();
    std::atomic<bool> gotErr{false};
    PulseCapture failingCapture(reaper, [](std::string &err) {
        err = "simulated pulse open failure";
        return nullptr;
    });
    CaptureCallbacks errCbs;
    errCbs.onError = [&](uint64_t sid, std::string msg) {
        if (sid == 99 && msg == "simulated pulse open failure") {
            gotErr.store(true);
        }
    };
    failingCapture.start(99, errBuffer, CaptureOptions{}, std::move(errCbs));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    failingCapture.stop();
    expect(gotErr.load(), "PulseCapture must report stream open failure");

    std::vector<int16_t> out;
    std::stop_source ss;
    expect(errBuffer->read(out, 160, ss.get_token()) ==
               PcmRingBuffer::ReadStatus::Aborted,
           "failed open must abort ring buffer");

    std::cout << "[PASS] testPulseCaptureLifecycle\n";
}

void testVoiceAddonFlows() {
    ScopedEnvDir cfgDir("XDG_CONFIG_HOME", "fcitx5_voice_addon_cfg");
    ScopedEnvDir dataDir("XDG_DATA_HOME", "fcitx5_voice_addon_data");

    char arg0[] = "test-step1";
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
    });
    runner.add(40, [&]() {
        expect(icPreedit.lastPreedit == "你好",
               "Preedit-capable IC must show streaming ClientPreedit");
        const std::string aux = icPreedit.inputPanel().auxUp().toString();
        expect(aux.find("🎤") != std::string::npos,
               "Classic AuxUp must show listening indicator");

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
        const std::string aux = icNoPreedit.inputPanel().auxUp().toString();
        expect(aux.find("你好") != std::string::npos,
               "Non-Preedit IC must show partial text in AuxUp");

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

    runner.run();

    std::cout << "[PASS] testVoiceAddonFlows\n";
}

} // namespace

int main() {
    try {
        testConfigRoundTrip();
        testRmsAndRingBuffer();
        testPulseCaptureLifecycle();
        testVoiceAddonFlows();
        std::cout << "ALL STEP 1 TESTS PASSED\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "TEST FAILED: " << e.what() << "\n";
        return 1;
    }
}
