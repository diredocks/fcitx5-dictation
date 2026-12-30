#pragma once

#include <chrono>

#include <fcitx-utils/key.h>

#include "addon/config.h"

namespace fcitx::voice {

enum class SessionPhase { Idle, Recording, Finalizing };
enum class HotkeyAction { None, Start, Stop, Cancel };

struct HotkeyDecision {
    bool consumeEvent = false;
    HotkeyAction action = HotkeyAction::None;
};

/// Pure hotkey state helper that keeps trigger normalization, auto-repeat
/// suppression, bare-modifier chord cancellation, and TapOrHold timing out of
/// VoiceAddon.
class HotkeyTracker {
public:
    static constexpr auto kHoldThreshold = std::chrono::milliseconds(300);

    HotkeyDecision processKey(fcitx::Key rawKey, fcitx::Key normalizedKey,
                              bool isRelease,
                              const fcitx::KeyList &triggerKeys,
                              TriggerMode mode, SessionPhase phase);

    void reset() noexcept;
    void releaseHold() noexcept;
    bool isTriggerHeld() const noexcept { return triggerHeld_; }

    static fcitx::KeySym canonicalSym(fcitx::KeySym sym) noexcept;
    static bool matchesTriggerKeys(const fcitx::Key &eventKey,
                                   const fcitx::KeyList &triggerKeys);

private:
    HotkeyDecision handleRelease(fcitx::KeySym physSym, TriggerMode mode,
                                 SessionPhase phase);
    HotkeyDecision handlePress(fcitx::KeySym physSym, bool rawIsModifier,
                               fcitx::Key normalizedKey,
                               const fcitx::KeyList &triggerKeys,
                               SessionPhase phase);

    bool triggerHeld_ = false;
    fcitx::Key activeTriggerKey_;
    fcitx::KeySym heldSym_ = FcitxKey_None;
    fcitx::KeySym swallowReleaseSym_ = FcitxKey_None;
    std::chrono::steady_clock::time_point pressTime_{};
};

} // namespace fcitx::voice
