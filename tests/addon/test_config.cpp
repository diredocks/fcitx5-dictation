#include <catch2/catch_test_macros.hpp>

#include <fcitx-config/iniparser.h>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/key.h>

#include "addon/config.h"
#include "support/scoped_temp_dir.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::test;

TEST_CASE("DictationConfig round-trips via INI and emits tooltips",
          "[addon][config]") {
    ScopedTempDir cfgDir("fcitx5_dictation_cfg");
    const auto iniPath = cfgDir.path() / "dictation.conf";

    DictationConfig cfg;
    cfg.triggerKey.setValue(fcitx::KeyList{fcitx::Key("Alt_R")});
    cfg.triggerMode.setValue(TriggerMode::Hold);
    cfg.engine.setValue(AsrEngine::AgyCli);
    cfg.theme.setValue(UiTheme::Capsule);
    cfg.textProcessing.mutableValue()->punctuationMode.setValue(
        PunctuationMode::ReplaceWithSpace);
    cfg.textProcessing.mutableValue()->autoSpace.setValue(false);
    cfg.silenceDetection.mutableValue()->enabled.setValue(true);
    cfg.silenceDetection.mutableValue()->durationMs.setValue(3500);
    cfg.agyCli.mutableValue()->proxyUrl.setValue("http://127.0.0.1:7890");

    REQUIRE(fcitx::safeSaveAsIni(cfg, iniPath.string()));

    DictationConfig loaded;
    fcitx::readAsIni(loaded, iniPath.string());
    REQUIRE(loaded.triggerKey.value().size() == 1);
    CHECK(loaded.triggerKey.value()[0] == fcitx::Key("Alt_R"));
    CHECK(loaded.triggerMode.value() == TriggerMode::Hold);
    CHECK(loaded.engine.value() == AsrEngine::AgyCli);
    CHECK(loaded.theme.value() == UiTheme::Capsule);
    CHECK(loaded.textProcessing->punctuationMode.value() ==
          PunctuationMode::ReplaceWithSpace);
    CHECK_FALSE(loaded.textProcessing->autoSpace.value());
    CHECK(loaded.silenceDetection->enabled.value());
    CHECK(loaded.silenceDetection->durationMs.value() == 3500);
    CHECK(loaded.agyCli->proxyUrl.value() == "http://127.0.0.1:7890");

    fcitx::RawConfig desc;
    cfg.dumpDescription(desc);
    const auto *silenceTooltip = desc.valueByPath(
        "SilenceDetection$SilenceDetectionConfig/DurationMs/Tooltip");
    const auto *agyTooltip =
        desc.valueByPath("AgyCli$AgyCliConfig/ProxyUrl/Tooltip");
    REQUIRE(silenceTooltip != nullptr);
    CHECK_FALSE(silenceTooltip->empty());
    REQUIRE(agyTooltip != nullptr);
    CHECK_FALSE(agyTooltip->empty());

    for (AsrEngine engine :
         {AsrEngine::DoubaoIme, AsrEngine::WeType, AsrEngine::QwenIme,
          AsrEngine::BaiduIme, AsrEngine::SogouIme, AsrEngine::IflytekIme,
          AsrEngine::Chatterfly, AsrEngine::AgyCli}) {
        DictationConfig c;
        c.engine.setValue(engine);
        const auto p = cfgDir.path() /
                       ("engine_" + std::to_string(static_cast<int>(engine)) +
                        ".conf");
        REQUIRE(fcitx::safeSaveAsIni(c, p.string()));
        DictationConfig cLoaded;
        fcitx::readAsIni(cLoaded, p.string());
        CHECK(cLoaded.engine.value() == engine);
    }
}
