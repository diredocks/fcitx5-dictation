#include "addon/addon.h"

#include <fcitx-utils/i18n.h>
#include <fcitx/addonmanager.h>

namespace fcitx::voice {

fcitx::AddonInstance *VoiceAddonFactory::create(fcitx::AddonManager *manager) {
    // Must run before VoiceConfig is constructed so option descriptions and
    // enum labels resolve through the addon's gettext domain.
    fcitx::registerDomain(FCITX_GETTEXT_DOMAIN, VOICE_LOCALEDIR);
    return new VoiceAddon(manager->instance());
}

} // namespace fcitx::voice

FCITX_ADDON_FACTORY_V2_BACKWARDS(dictation, fcitx::voice::VoiceAddonFactory)
