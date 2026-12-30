#include "addon/addon.h"

#include <fcitx/addonmanager.h>

namespace fcitx::voice {

fcitx::AddonInstance *VoiceAddonFactory::create(fcitx::AddonManager *manager) {
    return new VoiceAddon(manager->instance());
}

} // namespace fcitx::voice

FCITX_ADDON_FACTORY_V2_BACKWARDS(voice, fcitx::voice::VoiceAddonFactory)
