#pragma once

#include <string>

namespace fcitx::voice {

/// Proxy for the out-of-process Qt6 + LayerShellQt capsule helper.
/// Step 1 stub reports unavailable so VoiceAddon gracefully falls back to the
/// Classic Fcitx5 InputPanel theme; full socketpair lifecycle is Step 4.
class CapsuleProxy {
public:
    CapsuleProxy() = default;
    ~CapsuleProxy() = default;

    bool isAvailable() const noexcept;
    void updateListening(const std::string &text, float rms);
    void updateFinalizing(const std::string &text);
    void showError(const std::string &message);
    void hide();
};

} // namespace fcitx::voice
