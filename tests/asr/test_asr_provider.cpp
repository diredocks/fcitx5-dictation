#include <catch2/catch_test_macros.hpp>

#include "asr/asr_provider.h"
#include "common/async_worker.h"

using namespace fcitx::dictation;

TEST_CASE("createAsrProvider returns live provider instances",
          "[asr][provider]") {
    ThreadReaper reaper;
    auto doubao = createAsrProvider(AsrEngine::DoubaoIme, reaper);
    REQUIRE(doubao != nullptr);
    auto agy = createAsrProvider(AsrEngine::AgyCli, reaper);
    REQUIRE(agy != nullptr);
}
