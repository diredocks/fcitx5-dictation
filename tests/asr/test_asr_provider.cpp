#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "asr/asr_provider.h"
#include "common/async_worker.h"
#include "common/ring_buffer.h"

using namespace fcitx::dictation;

TEST_CASE("createAsrProvider returns a live DoubaoIme provider instance",
          "[asr][provider]") {
    ThreadReaper reaper;
    auto doubao = createAsrProvider(AsrEngine::DoubaoIme, reaper);
    REQUIRE(doubao != nullptr);
}

TEST_CASE("skeleton AgyCli provider emits Ready and Final", "[asr][provider]") {
    ThreadReaper reaper;
    auto asrBuf = std::make_shared<PcmRingBuffer>();
    std::atomic<bool> sawReady{false};
    std::atomic<bool> sawFinal{false};
    auto provider = createAsrProvider(AsrEngine::AgyCli, reaper);

    AsrSessionParams params;
    params.session_id = 7;
    provider->start(params, asrBuf, [&](AsrEvent ev) {
        if (ev.kind == AsrEventKind::Ready) {
            sawReady.store(true);
        } else if (ev.kind == AsrEventKind::Final) {
            sawFinal.store(true);
        }
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    provider->stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    CHECK(sawReady.load());
    CHECK(sawFinal.load());
}
