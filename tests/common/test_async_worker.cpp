#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "common/async_worker.h"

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
