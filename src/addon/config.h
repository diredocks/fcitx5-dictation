#pragma once

#include <string>
#include <vector>

#include <fcitx-config/configuration.h>
#include <fcitx-config/enum.h>
#include <fcitx-config/iniparser.h>
#include <fcitx-config/option.h>
#include <fcitx-utils/i18n.h>
#include <fcitx-utils/key.h>

#include "asr/asr_types.h"

namespace fcitx::voice {

FCITX_CONFIG_ENUM_NAME_WITH_I18N(AsrEngine, N_("Doubao IME"),
                                 N_("Antigravity CLI"));

enum class UiTheme { Classic, Capsule };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(UiTheme, N_("Classic"), N_("Capsule"));

enum class TriggerMode { TapOrHold, Toggle, Hold };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(TriggerMode,
                                 N_("Tap to Toggle / Hold to Talk"),
                                 N_("Toggle"), N_("Hold to Talk"));

FCITX_CONFIGURATION(
    AgyCliConfig,
    fcitx::Option<std::string> proxyUrl{
        this, "ProxyUrl", _("Proxy URL (HTTP/SOCKS5)"), ""};
    fcitx::Option<std::vector<std::string>> vocabulary{
        this, "Vocabulary", _("Custom Vocabulary"), {}};);

FCITX_CONFIGURATION(
    VoiceConfig,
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
    fcitx::OptionWithAnnotation<AsrEngine, AsrEngineI18NAnnotation> engine{
        this, "Engine", _("ASR Engine"), AsrEngine::DoubaoIme};
    fcitx::OptionWithAnnotation<UiTheme, UiThemeI18NAnnotation> theme{
        this, "Theme", _("UI Theme"), UiTheme::Classic};
    fcitx::Option<bool> silenceAutoStop{
        this, "SilenceAutoStop", _("Auto-stop on Silence"), false};
    fcitx::Option<int, fcitx::IntConstrain> silenceDurationMs{
        this, "SilenceDurationMs", _("Silence Duration (ms)"), 2000,
        fcitx::IntConstrain(500, 30000)};
    fcitx::Option<AgyCliConfig> agyCli{
        this, "AgyCli", _("Antigravity CLI")};);

} // namespace fcitx::voice
