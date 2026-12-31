#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>

namespace fcitx::dictation {

/// Joins retired std::jthread instances off the caller's thread so stop/cancel
/// never blocks the Fcitx5 event loop, while joining everything on teardown.
class ThreadReaper {
public:
    ThreadReaper();
    ~ThreadReaper();

    ThreadReaper(const ThreadReaper &) = delete;
    ThreadReaper &operator=(const ThreadReaper &) = delete;
    ThreadReaper(ThreadReaper &&) = delete;
    ThreadReaper &operator=(ThreadReaper &&) = delete;

    void retire(std::jthread &&thread);
    void shutdown();

private:
    void run();

    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::jthread> pending_;
    bool shuttingDown_ = false;
    std::jthread reaper_;
};

/// Single-slot managed worker thread shared by audio capture and ASR providers.
/// Enforces a top-level try/catch boundary and non-blocking retirement.
class AsyncWorker {
public:
    using TaskFn = std::function<void(std::stop_token)>;
    using ErrorFn = std::function<void(std::string)>;

    explicit AsyncWorker(ThreadReaper &reaper);
    ~AsyncWorker();

    AsyncWorker(const AsyncWorker &) = delete;
    AsyncWorker &operator=(const AsyncWorker &) = delete;
    AsyncWorker(AsyncWorker &&) = delete;
    AsyncWorker &operator=(AsyncWorker &&) = delete;

    void start(TaskFn task, ErrorFn onError = {});
    void stop();
    bool active() const noexcept { return worker_.joinable(); }

private:
    ThreadReaper &reaper_;
    std::jthread worker_;
};

} // namespace fcitx::dictation
