#include <catch2/catch_test_macros.hpp>

#include <fcitx-config/iniparser.h>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/key.h>

#include "addon/config.h"
#include "addon/provider_host.h"
#include "support/scoped_temp_dir.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::test;

TEST_CASE("DictationConfig round-trips via INI and dumps dynamic engine enum",
          "[addon][config]") {
    ScopedTempDir cfgDir("fcitx5_dictation_cfg");
    const auto iniPath = cfgDir.path() / "dictation.conf";

    DictationConfig cfg;
    cfg.triggerKey.setValue(fcitx::KeyList{fcitx::Key("Alt_R")});
    cfg.triggerMode.setValue(TriggerMode::Hold);
    cfg.engine.setValue("dictation_asr_agycli");
    cfg.theme.setValue(UiTheme::Capsule);
    cfg.textProcessing.mutableValue()->punctuationMode.setValue(
        PunctuationMode::ReplaceWithSpace);
    cfg.textProcessing.mutableValue()->autoSpace.setValue(false);
    cfg.silenceDetection.mutableValue()->enabled.setValue(true);
    cfg.silenceDetection.mutableValue()->durationMs.setValue(3500);

    REQUIRE(fcitx::safeSaveAsIni(cfg, iniPath.string()));

    DictationConfig loaded;
    fcitx::readAsIni(loaded, iniPath.string());
    REQUIRE(loaded.triggerKey.value().size() == 1);
    CHECK(loaded.triggerKey.value()[0] == fcitx::Key("Alt_R"));
    CHECK(loaded.triggerMode.value() == TriggerMode::Hold);
    CHECK(loaded.engine.value() == "dictation_asr_agycli");
    CHECK(loaded.theme.value() == UiTheme::Capsule);
    CHECK(loaded.textProcessing->punctuationMode.value() ==
          PunctuationMode::ReplaceWithSpace);
    CHECK_FALSE(loaded.textProcessing->autoSpace.value());
    CHECK(loaded.silenceDetection->enabled.value());
    CHECK(loaded.silenceDetection->durationMs.value() == 3500);

    cfg.engine.annotation().setProviders({
        {"dictation_asr_agycli", "Antigravity CLI"},
        {"dictation_asr_doubao", "Doubao IME"},
    });

    fcitx::RawConfig desc;
    cfg.dumpDescription(desc);
    const auto *silenceTooltip = desc.valueByPath(
        "SilenceDetection$SilenceDetectionConfig/DurationMs/Tooltip");
    REQUIRE(silenceTooltip != nullptr);
    CHECK_FALSE(silenceTooltip->empty());
    REQUIRE(desc.valueByPath("DictationConfig/Engine/IsEnum") != nullptr);
    CHECK(*desc.valueByPath("DictationConfig/Engine/IsEnum") == "True");
    REQUIRE(desc.valueByPath("DictationConfig/Engine/Enum/0") != nullptr);
    CHECK(*desc.valueByPath("DictationConfig/Engine/Enum/0") ==
          "dictation_asr_agycli");
    REQUIRE(desc.valueByPath("DictationConfig/Engine/EnumI18n/0") != nullptr);
    CHECK(*desc.valueByPath("DictationConfig/Engine/EnumI18n/0") ==
          "Antigravity CLI");
    REQUIRE(desc.valueByPath("DictationConfig/Engine/Enum/1") != nullptr);
    CHECK(*desc.valueByPath("DictationConfig/Engine/Enum/1") ==
          "dictation_asr_doubao");
    REQUIRE(desc.valueByPath("DictationConfig/Engine/EnumI18n/1") != nullptr);
    CHECK(*desc.valueByPath("DictationConfig/Engine/EnumI18n/1") ==
          "Doubao IME");
}

TEST_CASE("stripProviderDisplayPrefix trims grouping prefixes",
          "[addon][config]") {
    CHECK(stripProviderDisplayPrefix("Dictation: Doubao IME") == "Doubao IME");
    CHECK(stripProviderDisplayPrefix("听写：豆包输入法") == "豆包输入法");
    CHECK(stripProviderDisplayPrefix("Custom Provider") == "Custom Provider");
}
