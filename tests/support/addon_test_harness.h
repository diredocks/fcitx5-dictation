#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <fcitx-utils/eventloopinterface.h>
#include <fcitx-utils/key.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>

#include "addon/addon.h"
#include "addon/provider_host.h"
#include "support/fake_audio_backend.h"

namespace fcitx::dictation::test {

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
    std::vector<std::string> events;

protected:
    void commitStringImpl(const std::string &str) override {
        committed.push_back(str);
        events.push_back("commit:" + str);
    }
    void deleteSurroundingTextImpl(int, unsigned int) override {}
    void forwardKeyImpl(const fcitx::ForwardKeyEvent &) override {}
    void updatePreeditImpl() override {
        lastPreedit = inputPanel().clientPreedit().toString();
        events.push_back("preedit:" + lastPreedit);
    }
};

struct FakeAsrState {
    std::atomic<uint64_t> lastSessionId{0};
    std::atomic<bool> autoEmitFinalOnStop{true};
    std::atomic<bool> allowSurroundingText{false};
    std::atomic<bool> allowClientProgram{false};
    std::atomic<int> startCount{0};
    std::atomic<int> stopCount{0};
    std::atomic<int> cancelCount{0};
    std::string lastProviderId;
    std::string queryError;
    std::string startError;
    std::vector<DiscoveredAsrProvider> providers{
        {"dictation_asr_doubao", "Doubao IME"},
        {"dictation_asr_agycli", "Antigravity CLI"},
    };
    AsrSessionParams lastParams;
    AsrEventCallback lastCallback;
    std::mutex mutex;
};

class FakeAsrProviderHost final : public AsrProviderHost {
public:
    explicit FakeAsrProviderHost(std::shared_ptr<FakeAsrState> state)
        : state_(std::move(state)) {}

    std::vector<DiscoveredAsrProvider> listProviders() const override {
        std::scoped_lock lock(state_->mutex);
        return state_->providers;
    }

    bool queryPrivacy(const std::string &providerId, AsrProviderPrivacy &out,
                      std::string &error) override {
        std::scoped_lock lock(state_->mutex);
        state_->lastProviderId = providerId;
        if (!state_->queryError.empty()) {
            error = state_->queryError;
            return false;
        }
        out.allow_surrounding_text = state_->allowSurroundingText.load();
        out.allow_client_program = state_->allowClientProgram.load();
        return true;
    }

    bool startSession(const std::string &providerId,
                      const AsrSessionParams &params,
                      std::shared_ptr<PcmRingBuffer>,
                      AsrEventCallback callback, std::string &error) override {
        {
            std::scoped_lock lock(state_->mutex);
            if (!state_->startError.empty()) {
                error = state_->startError;
                return false;
            }
            state_->startCount.fetch_add(1);
            state_->lastProviderId = providerId;
            state_->lastSessionId.store(params.session_id);
            state_->lastParams = params;
            state_->lastCallback = callback;
        }
        if (callback) {
            callback(AsrEvent{params.session_id, AsrEventKind::Ready, {}});
            callback(
                AsrEvent{params.session_id, AsrEventKind::Partial, "你好"});
        }
        return true;
    }

    void stopSession(const std::string &, uint64_t) override {
        state_->stopCount.fetch_add(1);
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

    void cancelSession(const std::string &, uint64_t) override {
        state_->cancelCount.fetch_add(1);
    }

private:
    std::shared_ptr<FakeAsrState> state_;
};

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
    std::atomic<int> audioOpenCount{0};
    DictationAddon addon;
    StepRunner runner;
    fcitx::Key trigger{"Control+Alt+m"};

    AddonTestHarness()
        : addon(
              &instance,
              [this](std::string &) -> std::unique_ptr<AudioCaptureBackend> {
                  audioOpenCount.fetch_add(1);
                  return std::make_unique<FakeAudioBackend>(
                      std::vector<int16_t>(50, 3000));
              },
              std::make_unique<FakeAsrProviderHost>(asrState)),
          runner(instance.eventLoop()) {
        fcitx::RawConfig raw;
        raw.setValueByPath("Engine", "dictation_asr_doubao");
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

} // namespace fcitx::dictation::test
