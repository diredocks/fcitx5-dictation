#pragma once

#include <string_view>

#include "common/capsule_protocol.h"
#include "common/fd.h"

namespace fcitx::dictation {

/// Proxy for the out-of-process Qt6 + LayerShellQt capsule helper.
/// Shares common/capsule_protocol.h with fcitx5-dictation-capsule. Step 1 keeps
/// spawning unimplemented so DictationAddon gracefully falls back to Classic UI;
/// Step 4 implements anonymous socketpair spawning and PR_SET_PDEATHSIG.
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
