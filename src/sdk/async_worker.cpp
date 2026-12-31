#include <fcitx5-dictation/async_worker.h>

#include <exception>
#include <utility>

namespace fcitx::dictation {

ThreadReaper::ThreadReaper()
    : reaper_([this] { run(); }) {}

ThreadReaper::~ThreadReaper() {
    shutdown();
}

void ThreadReaper::shutdown() {
    {
        std::scoped_lock lock(mutex_);
        shuttingDown_ = true;
    }
    cv_.notify_all();
    if (reaper_.joinable()) {
        reaper_.join();
    }
}

void ThreadReaper::retire(std::jthread &&thread) {
    if (!thread.joinable()) {
        return;
    }
    thread.request_stop();
    {
        std::unique_lock lock(mutex_);
        if (!shuttingDown_) {
            pending_.push_back(std::move(thread));
            lock.unlock();
            cv_.notify_one();
            return;
        }
    }
    thread.join();
}

void ThreadReaper::run() {
    while (true) {
        std::jthread current;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return shuttingDown_ || !pending_.empty(); });
            if (pending_.empty()) {
                return;
            }
            current = std::move(pending_.front());
            pending_.pop_front();
        }
        if (current.joinable()) {
            current.join();
        }
    }
}

AsyncWorker::AsyncWorker(ThreadReaper &reaper) : reaper_(reaper) {}

AsyncWorker::~AsyncWorker() {
    stop();
}

void AsyncWorker::start(TaskFn task, ErrorFn onError) {
    stop();
    worker_ = std::jthread([task = std::move(task),
                            onError = std::move(onError)](std::stop_token st) {
        try {
            if (task) {
                task(st);
            }
        } catch (const std::exception &e) {
            if (!st.stop_requested() && onError) {
                onError(e.what());
            }
        } catch (...) {
            if (!st.stop_requested() && onError) {
                onError("Unknown worker thread error");
            }
        }
    });
}

void AsyncWorker::stop() {
    if (!worker_.joinable()) {
        return;
    }
    reaper_.retire(std::move(worker_));
}

} // namespace fcitx::dictation
