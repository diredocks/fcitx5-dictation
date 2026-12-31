#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include <fcitx5-dictation/async_worker.h>

using namespace fcitx::dictation;

TEST_CASE("AsyncWorker catches worker exceptions and reports error callback",
          "[common][async_worker]") {
    ThreadReaper reaper;
    AsyncWorker worker(reaper);
    std::atomic<bool> gotError{false};
    std::string message;

    worker.start(
        [](std::stop_token) { throw std::runtime_error("boom"); },
        [&](std::string err) {
            message = std::move(err);
            gotError.store(true);
        });
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    worker.stop();

    REQUIRE(gotError.load());
    CHECK(message == "boom");
}

TEST_CASE("ThreadReaper shutdown is idempotent and post-shutdown retire joins",
          "[common][async_worker]") {
    ThreadReaper reaper;
    reaper.shutdown();
    reaper.shutdown();

    std::atomic<bool> finished{false};
    std::jthread t([&](std::stop_token st) {
        while (!st.stop_requested()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        finished.store(true);
    });
    reaper.retire(std::move(t));
    CHECK(finished.load());
}
