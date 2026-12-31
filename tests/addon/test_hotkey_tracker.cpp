#include <chrono>

#include <catch2/catch_test_macros.hpp>

#include <fcitx-utils/key.h>
#include <fcitx-utils/keysymgen.h>

#include "addon/hotkey_tracker.h"

using namespace fcitx::dictation;

TEST_CASE("HotkeyTracker TapOrHold matches case-insensitively and debounces",
          "[addon][hotkey]") {
    HotkeyTracker tracker;
    const fcitx::KeyList triggers{fcitx::Key("Control+Alt+M")};
    const fcitx::Key rawLower("Control+Alt+m");
    const auto t0 = std::chrono::steady_clock::now();

    // Case-normalized press starts recording
    auto d = tracker.processKey(rawLower, rawLower.normalize(), false, triggers,
                                TriggerMode::TapOrHold, SessionPhase::Idle, t0);
    CHECK(d.consumeEvent);
    CHECK(d.action == HotkeyAction::Start);

    // Auto-repeat while held is suppressed
    d = tracker.processKey(rawLower, rawLower.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording,
                           t0 + std::chrono::milliseconds(10));
    CHECK(d.consumeEvent);
    CHECK(d.action == HotkeyAction::None);

    // Quick release stays latched in TapOrHold mode
    d = tracker.processKey(rawLower, rawLower.normalize(), true, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording,
                           t0 + std::chrono::milliseconds(20));
    CHECK(d.consumeEvent);
    CHECK(d.action == HotkeyAction::None);

    // Rapid second press within 80ms debounce is swallowed (press + release)
    d = tracker.processKey(rawLower, rawLower.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording,
                           t0 + std::chrono::milliseconds(50));
    CHECK(d.consumeEvent);
    CHECK(d.action == HotkeyAction::None);
    d = tracker.processKey(rawLower, rawLower.normalize(), true, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording,
                           t0 + std::chrono::milliseconds(60));
    CHECK(d.consumeEvent);
    CHECK(d.action == HotkeyAction::None);

    // Press after >= 80ms stops recording
    d = tracker.processKey(rawLower, rawLower.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording,
                           t0 + std::chrono::milliseconds(100));
    CHECK(d.consumeEvent);
    CHECK(d.action == HotkeyAction::Stop);
}

TEST_CASE("HotkeyTracker cancels and passes through on bare modifier chord",
          "[addon][hotkey]") {
    HotkeyTracker tracker;
    const auto t0 = std::chrono::steady_clock::now();
    const fcitx::KeyList modTriggers{fcitx::Key("Alt_R")};
    const fcitx::Key altR("Alt_R");

    auto d = tracker.processKey(altR, altR.normalize(), false, modTriggers,
                                TriggerMode::TapOrHold, SessionPhase::Idle, t0);
    CHECK(d.consumeEvent);
    CHECK(d.action == HotkeyAction::Start);

    const fcitx::Key altT("Alt+t");
    d = tracker.processKey(altT, altT.normalize(), false, modTriggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording,
                           t0 + std::chrono::milliseconds(10));
    CHECK_FALSE(d.consumeEvent);
    CHECK(d.action == HotkeyAction::Cancel);
}

TEST_CASE("HotkeyTracker swallows Escape and Return key-release events",
          "[addon][hotkey]") {
    HotkeyTracker tracker;
    const fcitx::KeyList triggers{fcitx::Key("Control+Alt+M")};
    const auto t0 = std::chrono::steady_clock::now();

    const fcitx::Key esc(FcitxKey_Escape);
    auto d = tracker.processKey(esc, esc.normalize(), false, triggers,
                                TriggerMode::TapOrHold, SessionPhase::Recording,
                                t0);
    CHECK(d.consumeEvent);
    CHECK(d.action == HotkeyAction::Cancel);

    d = tracker.processKey(esc, esc.normalize(), true, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Idle,
                           t0 + std::chrono::milliseconds(10));
    CHECK(d.consumeEvent);
    CHECK(d.action == HotkeyAction::None);

    const fcitx::Key ret(FcitxKey_Return);
    d = tracker.processKey(ret, ret.normalize(), false, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Recording,
                           t0);
    CHECK(d.consumeEvent);
    CHECK(d.action == HotkeyAction::Stop);

    d = tracker.processKey(ret, ret.normalize(), true, triggers,
                           TriggerMode::TapOrHold, SessionPhase::Finalizing,
                           t0 + std::chrono::milliseconds(10));
    CHECK(d.consumeEvent);
    CHECK(d.action == HotkeyAction::None);
}

TEST_CASE("HotkeyTracker shares non-modifier cancellation across active phases",
          "[addon][hotkey]") {
    const fcitx::KeyList triggers{fcitx::Key("Control+Alt+M")};
    const auto t0 = std::chrono::steady_clock::now();
    const fcitx::Key esc(FcitxKey_Escape);
    const fcitx::Key ctrl(FcitxKey_Control_L);
    const fcitx::Key letterA(FcitxKey_a);
    const fcitx::Key left(FcitxKey_Left);
    const fcitx::Key bs(FcitxKey_BackSpace);

    for (SessionPhase phase :
         {SessionPhase::Recording, SessionPhase::Finalizing}) {
        CAPTURE(static_cast<int>(phase));
        HotkeyTracker tracker;

        auto d = tracker.processKey(esc, esc.normalize(), false, triggers,
                                    TriggerMode::TapOrHold, phase, t0);
        CHECK(d.consumeEvent);
        CHECK(d.action == HotkeyAction::Cancel);

        d = tracker.processKey(ctrl, ctrl.normalize(), false, triggers,
                               TriggerMode::TapOrHold, phase, t0);
        CHECK_FALSE(d.consumeEvent);
        CHECK(d.action == HotkeyAction::None);

        for (const fcitx::Key &k : {letterA, left, bs}) {
            d = tracker.processKey(k, k.normalize(), false, triggers,
                                   TriggerMode::TapOrHold, phase, t0);
            CHECK_FALSE(d.consumeEvent);
            CHECK(d.action == HotkeyAction::CommitAndStop);
        }
    }
}
