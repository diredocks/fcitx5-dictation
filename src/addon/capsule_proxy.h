#pragma once

#include <string>

#include "common/capsule_protocol.h"
#include "common/fd.h"

namespace fcitx::dictation {

/// Proxy for the out-of-process Qt6 + LayerShellQt capsule helper.
/// Shares common/capsule_protocol.h with fcitx5-dictation-capsule. Step 1 keeps
/// spawning unimplemented so DictationAddon gracefully falls back to Classic UI;
/// Step 4 implements anonymous socketpair spawning and PR_SET_PDEATHSIG.
class CapsuleProxy {
public:
    CapsuleProxy() = default;
    ~CapsuleProxy() = default;

    bool isAvailable() const noexcept;
    void updateListening(const std::string &text, float rms);
    void updateFinalizing(const std::string &text);
    void showError(const std::string &message);
    void hide();

private:
    bool sendCommand(CapsuleCommandKind kind, const std::string &text,
                     float rms = 0.0f) noexcept;

    UniqueFd socketFd_;
};

} // namespace fcitx::dictation
