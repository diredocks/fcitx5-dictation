#include "addon/hotkey_tracker.h"

#include <fcitx-utils/keysymgen.h>

namespace fcitx::voice {

fcitx::KeySym HotkeyTracker::canonicalSym(fcitx::KeySym sym) noexcept {
    if (sym >= FcitxKey_A && sym <= FcitxKey_Z) {
        return static_cast<fcitx::KeySym>(sym - FcitxKey_A + FcitxKey_a);
    }
    return sym;
}

bool HotkeyTracker::matchesTriggerKeys(const fcitx::Key &eventKey,
                                       const fcitx::KeyList &triggerKeys) {
    const fcitx::Key norm = eventKey.normalize();
    for (const auto &tk : triggerKeys) {
        if (norm.check(tk.normalize())) {
            return true;
        }
    }
    return false;
}

void HotkeyTracker::reset() noexcept {
    triggerHeld_ = false;
    activeTriggerKey_ = fcitx::Key();
    heldSym_ = FcitxKey_None;
    swallowReleaseSym_ = FcitxKey_None;
    pressTime_ = {};
}

void HotkeyTracker::releaseHold() noexcept {
    triggerHeld_ = false;
    heldSym_ = FcitxKey_None;
}

HotkeyDecision HotkeyTracker::processKey(fcitx::Key rawKey,
                                         fcitx::Key normalizedKey,
                                         bool isRelease,
                                         const fcitx::KeyList &triggerKeys,
                                         TriggerMode mode, SessionPhase phase) {
    const fcitx::KeySym physSym = canonicalSym(rawKey.sym());
    if (isRelease) {
        return handleRelease(physSym, mode, phase);
    }
    return handlePress(physSym, rawKey.isModifier(), normalizedKey, triggerKeys,
                       phase);
}

HotkeyDecision HotkeyTracker::handleRelease(fcitx::KeySym physSym,
                                            TriggerMode mode,
                                            SessionPhase phase) {
    if (swallowReleaseSym_ != FcitxKey_None && physSym == swallowReleaseSym_) {
        swallowReleaseSym_ = FcitxKey_None;
        return {true, HotkeyAction::None};
    }
    if (!triggerHeld_ || physSym != heldSym_) {
        return {false, HotkeyAction::None};
    }

    releaseHold();
    if (phase != SessionPhase::Recording) {
        return {true, HotkeyAction::None};
    }

    switch (mode) {
    case TriggerMode::Hold:
        return {true, HotkeyAction::Stop};
    case TriggerMode::TapOrHold: {
        const auto held = std::chrono::steady_clock::now() - pressTime_;
        return {true, held >= kHoldThreshold ? HotkeyAction::Stop
                                             : HotkeyAction::None};
    }
    case TriggerMode::Toggle:
        return {true, HotkeyAction::None};
    }
    return {true, HotkeyAction::None};
}

HotkeyDecision HotkeyTracker::handlePress(fcitx::KeySym physSym,
                                          bool rawIsModifier,
                                          fcitx::Key normalizedKey,
                                          const fcitx::KeyList &triggerKeys,
                                          SessionPhase phase) {
    const bool matched = matchesTriggerKeys(normalizedKey, triggerKeys);

    if (triggerHeld_) {
        if (physSym == heldSym_ || matched) {
            return {true, HotkeyAction::None}; // Suppress auto-repeat
        }
        if (activeTriggerKey_.isModifier()) {
            releaseHold();
            return {false, HotkeyAction::Cancel}; // Bare modifier chord
        }
    }

    if (matched) {
        if (phase == SessionPhase::Idle) {
            triggerHeld_ = true;
            activeTriggerKey_ = normalizedKey;
            heldSym_ = physSym;
            pressTime_ = std::chrono::steady_clock::now();
            return {true, HotkeyAction::Start};
        }
        swallowReleaseSym_ = physSym;
        return {true, phase == SessionPhase::Recording ? HotkeyAction::Stop
                                                       : HotkeyAction::Cancel};
    }

    if (phase == SessionPhase::Finalizing) {
        if (normalizedKey.check(fcitx::Key(FcitxKey_Escape))) {
            return {true, HotkeyAction::Cancel};
        }
        if (!normalizedKey.isModifier() && !rawIsModifier) {
            return {false, HotkeyAction::Cancel};
        }
        return {false, HotkeyAction::None};
    }

    if (phase != SessionPhase::Recording) {
        return {false, HotkeyAction::None};
    }
    if (normalizedKey.check(fcitx::Key(FcitxKey_Escape))) {
        return {true, HotkeyAction::Cancel};
    }
    const bool isEnter = normalizedKey.check(fcitx::Key(FcitxKey_Return)) ||
                         normalizedKey.check(fcitx::Key(FcitxKey_KP_Enter));
    if (!triggerHeld_ && isEnter) {
        return {true, HotkeyAction::Stop};
    }
    return {false, HotkeyAction::None};
}

} // namespace fcitx::voice
