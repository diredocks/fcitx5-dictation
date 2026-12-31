#include <catch2/catch_test_macros.hpp>

#include "asr/asr_provider.h"
#include "common/async_worker.h"

using namespace fcitx::dictation;

TEST_CASE("createAsrProvider returns live provider instances",
          "[asr][provider]") {
    ThreadReaper reaper;
    for (AsrEngine engine : {AsrEngine::DoubaoIme, AsrEngine::WeType,
                             AsrEngine::QwenIme, AsrEngine::BaiduIme,
                             AsrEngine::SogouIme, AsrEngine::IflytekIme,
                             AsrEngine::Chatterfly, AsrEngine::AgyCli}) {
        auto provider = createAsrProvider(engine, reaper);
        REQUIRE(provider != nullptr);
    }
}
