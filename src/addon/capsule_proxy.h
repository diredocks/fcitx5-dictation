#pragma once

#include <string_view>

#include "common/capsule_protocol.h"
#include <fcitx5-dictation/fd.h>

namespace fcitx::dictation {

/// Proxy for the out-of-process Qt6 + LayerShellQt capsule helper.
/// Shares common/capsule_protocol.h with fcitx5-dictation-capsule.
/// Helper spawning is not implemented yet, so DictationAddon falls back to
/// Classic UI until socketpair launch is wired up.
class CapsuleProxy {
public:
    bool isAvailable() const noexcept;
    void updateListening(std::string_view text, float rms);
    void updateFinalizing(std::string_view text);
    void showError(std::string_view message);
    void hide();

private:
    bool sendCommand(CapsuleCommandKind kind, std::string_view text,
                     float rms = 0.0f) noexcept;

    UniqueFd socketFd_;
};

} // namespace fcitx::dictation
