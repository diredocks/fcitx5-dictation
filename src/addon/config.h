#pragma once

#include <string>
#include <utility>
#include <vector>

#include <fcitx-config/configuration.h>
#include <fcitx-config/enum.h>
#include <fcitx-config/iniparser.h>
#include <fcitx-config/option.h>
#include <fcitx-utils/i18n.h>
#include <fcitx-utils/key.h>

#include "addon/provider_host.h"
#include "processor/punctuation.h"

namespace fcitx::dictation {

struct AsrEngineAnnotation {
    void setProviders(std::vector<DiscoveredAsrProvider> providers) {
        providers_ = std::move(providers);
    }

    bool skipDescription() const { return false; }
    bool skipSave() const { return false; }

    void dumpDescription(fcitx::RawConfig &config) const {
        config.setValueByPath("IsEnum", "True");
        for (std::size_t i = 0; i < providers_.size(); ++i) {
            const std::string idx = std::to_string(i);
            config.setValueByPath("Enum/" + idx, providers_[i].id);
            config.setValueByPath("EnumI18n/" + idx, providers_[i].displayName);
        }
    }

private:
    std::vector<DiscoveredAsrProvider> providers_;
};

enum class UiTheme { Classic, Capsule };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(UiTheme, N_("Classic"), N_("Capsule"));

enum class TriggerMode { TapOrHold, Toggle, Hold };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(TriggerMode,
                                 N_("Tap to Toggle / Hold to Talk"),
                                 N_("Toggle"), N_("Hold to Talk"));

FCITX_CONFIG_ENUM_NAME_WITH_I18N(PunctuationMode, N_("Smart"),
                                 N_("Omit Trailing Punctuation"),
                                 N_("Omit All Punctuation"),
                                 N_("Replace Punctuation with Space"));

FCITX_CONFIGURATION(
    TextProcessingConfig,
    fcitx::OptionWithAnnotation<PunctuationMode, PunctuationModeI18NAnnotation>
        punctuationMode{this, "PunctuationMode", _("Punctuation"),
                        PunctuationMode::Smart};
    fcitx::Option<bool> autoSpace{
        this, "AutoSpace", _("Add Space Between Chinese and English"), true};);

FCITX_CONFIGURATION(
    SilenceDetectionConfig,
    fcitx::Option<bool> enabled{this, "Enabled", _("Enable"), false};
    fcitx::Option<int, fcitx::IntConstrain, fcitx::DefaultMarshaller<int>,
                  fcitx::ToolTipAnnotation>
        durationMs{
            this,
            "DurationMs",
            _("Silence Duration (ms)"),
            2000,
            fcitx::IntConstrain(500, 30000),
            fcitx::DefaultMarshaller<int>(),
            fcitx::ToolTipAnnotation(
                _("Only takes effect when silence auto-stop is enabled"))};);

FCITX_CONFIGURATION(
    DictationConfig,
    fcitx::KeyListOption triggerKey{
        this,
        "TriggerKey",
        _("Trigger Hotkey"),
        {fcitx::Key("Control+Alt+M")},
        fcitx::KeyListConstrain(
            {fcitx::KeyConstrainFlag::AllowModifierOnly,
             fcitx::KeyConstrainFlag::AllowModifierLess})};
    fcitx::OptionWithAnnotation<TriggerMode, TriggerModeI18NAnnotation>
        triggerMode{this, "TriggerMode", _("Trigger Mode"),
                    TriggerMode::TapOrHold};
    fcitx::OptionWithAnnotation<std::string, AsrEngineAnnotation> engine{
        this, "Engine", _("ASR Engine"), ""};
    fcitx::OptionWithAnnotation<UiTheme, UiThemeI18NAnnotation> theme{
        this, "Theme", _("UI Theme"), UiTheme::Classic};
    fcitx::Option<TextProcessingConfig> textProcessing{
        this, "TextProcessing", _("Text Processing")};
    fcitx::Option<SilenceDetectionConfig> silenceDetection{
        this, "SilenceDetection", _("Silence Auto-stop")};);

} // namespace fcitx::dictation
