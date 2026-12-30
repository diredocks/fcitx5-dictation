#include "core/capsule_proxy.h"

namespace fcitx::voice {

bool CapsuleProxy::isAvailable() const noexcept {
    return false;
}

void CapsuleProxy::updateListening(const std::string &, float) {}

void CapsuleProxy::updateFinalizing(const std::string &) {}

void CapsuleProxy::showError(const std::string &) {}

void CapsuleProxy::hide() {}

} // namespace fcitx::voice
