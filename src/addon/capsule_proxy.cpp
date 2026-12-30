#include "addon/capsule_proxy.h"

namespace fcitx::dictation {

bool CapsuleProxy::isAvailable() const noexcept {
    return socketFd_.valid();
}

bool CapsuleProxy::sendCommand(CapsuleCommandKind kind, const std::string &text,
                               float rms) noexcept {
    if (!socketFd_.valid()) {
        return false;
    }
    return sendCapsuleCommand(socketFd_.get(), CapsuleCommand{kind, rms, text});
}

void CapsuleProxy::updateListening(const std::string &text, float rms) {
    sendCommand(CapsuleCommandKind::Listening, text, rms);
}

void CapsuleProxy::updateFinalizing(const std::string &text) {
    sendCommand(CapsuleCommandKind::Finalizing, text);
}

void CapsuleProxy::showError(const std::string &message) {
    sendCommand(CapsuleCommandKind::Error, message);
}

void CapsuleProxy::hide() {
    sendCommand(CapsuleCommandKind::Hide, {});
}

} // namespace fcitx::dictation
