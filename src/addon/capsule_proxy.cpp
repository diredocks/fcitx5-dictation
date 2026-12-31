#include "addon/capsule_proxy.h"

namespace fcitx::dictation {

bool CapsuleProxy::isAvailable() const noexcept {
    return socketFd_.valid();
}

bool CapsuleProxy::sendCommand(CapsuleCommandKind kind, std::string_view text,
                               float rms) noexcept {
    if (!socketFd_.valid()) {
        return false;
    }
    return sendCapsuleCommand(socketFd_.get(),
                              CapsuleCommand{kind, rms, std::string(text)});
}

void CapsuleProxy::updateListening(std::string_view text, float rms) {
    sendCommand(CapsuleCommandKind::Listening, text, rms);
}

void CapsuleProxy::updateFinalizing(std::string_view text) {
    sendCommand(CapsuleCommandKind::Finalizing, text);
}

void CapsuleProxy::showError(std::string_view message) {
    sendCommand(CapsuleCommandKind::Error, message);
}

void CapsuleProxy::hide() {
    sendCommand(CapsuleCommandKind::Hide, {});
}

} // namespace fcitx::dictation
