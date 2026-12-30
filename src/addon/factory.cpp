#include "addon/addon.h"

#include <fcitx-utils/i18n.h>
#include <fcitx/addonmanager.h>

namespace fcitx::dictation {

fcitx::AddonInstance *DictationAddonFactory::create(fcitx::AddonManager *manager) {
    // Must run before DictationConfig is constructed so option descriptions and
    // enum labels resolve through the addon's gettext domain.
    fcitx::registerDomain(FCITX_GETTEXT_DOMAIN, DICTATION_LOCALEDIR);
    return new DictationAddon(manager->instance());
}

} // namespace fcitx::dictation

FCITX_ADDON_FACTORY_V2_BACKWARDS(dictation, fcitx::dictation::DictationAddonFactory)
