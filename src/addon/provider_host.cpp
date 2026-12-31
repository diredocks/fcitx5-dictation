#include "addon/provider_host.h"

#include <algorithm>
#include <array>
#include <utility>

#include <fcitx-utils/i18n.h>
#include <fcitx/addoninfo.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonmanager.h>

#include <fcitx5-dictation/asr_addon.h>

namespace fcitx::dictation {

namespace {

constexpr std::array<std::string_view, 2> kDisplayPrefixes = {
    "Dictation: ",
    "听写：",
};

} // namespace

std::string stripProviderDisplayPrefix(std::string_view name) {
    for (const auto prefix : kDisplayPrefixes) {
        if (name.starts_with(prefix)) {
            return std::string(name.substr(prefix.size()));
        }
    }
    return std::string(name);
}

FcitxAsrProviderHost::FcitxAsrProviderHost(fcitx::AddonManager &addonManager)
    : addonManager_(addonManager) {}

std::vector<DiscoveredAsrProvider> FcitxAsrProviderHost::listProviders() const {
    std::vector<DiscoveredAsrProvider> providers;
    const auto names = addonManager_.addonNames(fcitx::AddonCategory::Module);
    for (const auto &name : names) {
        if (!name.starts_with(kAsrProviderAddonPrefix)) {
            continue;
        }
        const auto *info = addonManager_.addonInfo(name);
        if (!info || !info->isEnabled()) {
            continue;
        }
        std::string label = stripProviderDisplayPrefix(info->name().match());
        if (label.empty()) {
            label = name;
        }
        providers.push_back(DiscoveredAsrProvider{name, std::move(label)});
    }
    std::ranges::sort(providers, [](const auto &a, const auto &b) {
        return a.id < b.id;
    });
    return providers;
}

fcitx::AddonInstance *
FcitxAsrProviderHost::loadEnabledProvider(const std::string &providerId,
                                          std::string &error) {
    if (!providerId.starts_with(kAsrProviderAddonPrefix)) {
        error = _("Invalid ASR provider plugin: {}", providerId);
        return nullptr;
    }
    const auto *info = addonManager_.addonInfo(providerId);
    if (!info) {
        error = _("ASR provider plugin is not installed: {}", providerId);
        return nullptr;
    }
    if (!info->isEnabled()) {
        error = _("ASR provider plugin is disabled: {}", providerId);
        return nullptr;
    }
    auto *addon = addonManager_.addon(providerId, true);
    if (!addon) {
        error = _("Failed to load ASR provider plugin: {}", providerId);
        return nullptr;
    }
    return addon;
}

bool FcitxAsrProviderHost::queryPrivacy(const std::string &providerId,
                                        AsrProviderPrivacy &out,
                                        std::string &error) {
    out = AsrProviderPrivacy{};
    auto *addon = loadEnabledProvider(providerId, error);
    if (!addon) {
        return false;
    }
    out = addon->call<fcitx::IAsrProviderAddon::privacyPolicy>();
    return true;
}

bool FcitxAsrProviderHost::startSession(
    const std::string &providerId, const AsrSessionParams &params,
    std::shared_ptr<PcmRingBuffer> audioBuffer, AsrEventCallback callback,
    std::string &error) {
    auto *addon = loadEnabledProvider(providerId, error);
    if (!addon) {
        return false;
    }
    if (!addon->call<fcitx::IAsrProviderAddon::startSession>(
            params, std::move(audioBuffer), std::move(callback))) {
        error = _("ASR provider plugin failed to start session: {}",
                  providerId);
        return false;
    }
    return true;
}

void FcitxAsrProviderHost::stopSession(const std::string &providerId,
                                       uint64_t sessionId) {
    if (providerId.empty()) {
        return;
    }
    if (auto *addon = addonManager_.lookupAddon(providerId)) {
        addon->call<fcitx::IAsrProviderAddon::stopSession>(sessionId);
    }
}

void FcitxAsrProviderHost::cancelSession(const std::string &providerId,
                                         uint64_t sessionId) {
    if (providerId.empty()) {
        return;
    }
    if (auto *addon = addonManager_.lookupAddon(providerId)) {
        addon->call<fcitx::IAsrProviderAddon::cancelSession>(sessionId);
    }
}

} // namespace fcitx::dictation
