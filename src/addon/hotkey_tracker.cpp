#include "addon/hotkey_tracker.h"

#include <algorithm>
#include <fcitx-utils/keysymgen.h>

namespace fcitx::dictation {

fcitx::KeySym HotkeyTracker::canonicalSym(fcitx::KeySym sym) noexcept {
    if (sym >= FcitxKey_A && sym <= FcitxKey_Z) {
        return static_cast<fcitx::KeySym>(sym - FcitxKey_A + FcitxKey_a);
    }
    return sym;
}

bool HotkeyTracker::matchesTriggerKeys(const fcitx::Key &eventKey,
                                       const fcitx::KeyList &triggerKeys) {
    const fcitx::Key norm = eventKey.normalize();
    return std::ranges::any_of(triggerKeys, [&norm](const fcitx::Key &tk) {
        return norm.check(tk.normalize());
    });
}

void HotkeyTracker::reset() noexcept {
    triggerHeld_ = false;
    activeTriggerKey_ = fcitx::Key();
    heldSym_ = FcitxKey_None;
    swallowReleaseSym_ = FcitxKey_None;
    pressTime_ = {};
    lastTriggerPressTime_ = {};
}

void HotkeyTracker::releaseHold() noexcept {
    triggerHeld_ = false;
    heldSym_ = FcitxKey_None;
}

HotkeyDecision HotkeyTracker::processKey(
    fcitx::Key rawKey, fcitx::Key normalizedKey, bool isRelease,
    const fcitx::KeyList &triggerKeys, TriggerMode mode, SessionPhase phase,
    std::chrono::steady_clock::time_point now) {
    const fcitx::KeySym physSym = canonicalSym(rawKey.sym());
    if (isRelease) {
        return handleRelease(physSym, mode, phase, now);
    }
    return handlePress(physSym, rawKey.isModifier(), normalizedKey, triggerKeys,
                       phase, now);
}

HotkeyDecision HotkeyTracker::handleRelease(
    fcitx::KeySym physSym, TriggerMode mode, SessionPhase phase,
    std::chrono::steady_clock::time_point now) {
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
    case TriggerMode::TapOrHold:
        return {true, (now - pressTime_) >= kHoldThreshold
                          ? HotkeyAction::Stop
                          : HotkeyAction::None};
    case TriggerMode::Toggle:
        return {true, HotkeyAction::None};
    }
    return {true, HotkeyAction::None};
}

HotkeyDecision HotkeyTracker::handlePress(
    fcitx::KeySym physSym, bool rawIsModifier, fcitx::Key normalizedKey,
    const fcitx::KeyList &triggerKeys, SessionPhase phase,
    std::chrono::steady_clock::time_point now) {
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
        if (lastTriggerPressTime_ != std::chrono::steady_clock::time_point{} &&
            (now - lastTriggerPressTime_) < kTriggerDebounce) {
            swallowReleaseSym_ = physSym;
            return {true, HotkeyAction::None};
        }
        lastTriggerPressTime_ = now;
        if (phase == SessionPhase::Idle) {
            triggerHeld_ = true;
            activeTriggerKey_ = normalizedKey;
            heldSym_ = physSym;
            pressTime_ = now;
            return {true, HotkeyAction::Start};
        }
        swallowReleaseSym_ = physSym;
        return {true, phase == SessionPhase::Recording ? HotkeyAction::Stop
                                                       : HotkeyAction::Cancel};
    }

    if (phase == SessionPhase::Idle) {
        return {false, HotkeyAction::None};
    }
    if (normalizedKey.check(fcitx::Key(FcitxKey_Escape))) {
        swallowReleaseSym_ = physSym;
        return {true, HotkeyAction::Cancel};
    }
    const bool isEnter = normalizedKey.check(fcitx::Key(FcitxKey_Return)) ||
                         normalizedKey.check(fcitx::Key(FcitxKey_KP_Enter));
    if (phase == SessionPhase::Recording && !triggerHeld_ && isEnter) {
        swallowReleaseSym_ = physSym;
        return {true, HotkeyAction::Stop};
    }
    if (normalizedKey.isModifier() || rawIsModifier) {
        return {false, HotkeyAction::None};
    }
    return {false, HotkeyAction::CommitAndStop};
}

} // namespace fcitx::dictation
