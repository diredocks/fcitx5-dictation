#include <mutex>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/keysymgen.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/inputpanel.h>
#include <fcitx/surroundingtext.h>
#include <fcitx/text.h>

#include "support/addon_test_harness.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::test;

TEST_CASE("Preedit-capable IC tap toggle streams ClientPreedit and commits Final",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);

    h.add(1, [&]() {
        REQUIRE(h.tapKey(ic, h.trigger).consumed());
        REQUIRE(h.addon.isRecording());
        std::scoped_lock lock(h.asrState->mutex);
        CHECK_FALSE(h.asrState->lastParams.has_surrounding_text);
        CHECK(h.asrState->lastParams.client_program.empty());
    });
    h.add(90, [&]() {
        CHECK(ic.lastPreedit == "你好");
        CHECK(ic.inputPanel().auxUp().toString() == "Composing");
        h.tapKey(ic, h.trigger);
    });
    h.add(60, [&]() {
        CHECK_FALSE(h.addon.isRecording());
        CHECK_FALSE(h.addon.isFinalizing());
        CHECK(ic.lastPreedit.empty());
        CHECK(ic.inputPanel().auxUp().toString().empty());
        CHECK(ic.committed == std::vector<std::string>{"你好世界。"});
    });

    h.run();
}

TEST_CASE("Non-Preedit IC shows partial text in AuxUp and commits Final",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlags{});

    h.add(1, [&]() { h.tapKey(ic, h.trigger); });
    h.add(90, [&]() {
        CHECK(ic.lastPreedit.empty());
        CHECK(ic.inputPanel().auxUp().toString() == "Composing: 你好");
        h.tapKey(ic, h.trigger);
    });
    h.add(60, [&]() {
        CHECK(ic.inputPanel().auxUp().toString().empty());
        CHECK(ic.committed == std::vector<std::string>{"你好世界。"});
    });

    h.run();
}

TEST_CASE("Hold-to-Talk ignores auto-repeat and commits on release",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);

    h.add(1, [&]() {
        h.sendKey(ic, h.trigger, false);
        REQUIRE(h.addon.isRecording());
        for (int i = 0; i < 3; ++i) {
            CHECK(h.sendKey(ic, h.trigger, false).consumed());
            CHECK(h.addon.isRecording());
        }
    });
    h.add(340, [&]() { h.sendKey(ic, h.trigger, true); });
    h.add(60, [&]() {
        CHECK_FALSE(h.addon.isRecording());
        CHECK(ic.committed == std::vector<std::string>{"你好世界。"});
    });

    h.run();
}

TEST_CASE("Password and Disable ICs ignore trigger hotkey",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext icPassword(h.instance);
    icPassword.setCapabilityFlags(fcitx::CapabilityFlag::Password);
    TestInputContext icDisable(h.instance);
    icDisable.setCapabilityFlags(fcitx::CapabilityFlag::Disable);

    h.add(1, [&]() {
        CHECK(h.sendKey(icPassword, h.trigger, false).passedThrough());
        CHECK_FALSE(h.addon.isRecording());
        CHECK(h.sendKey(icDisable, h.trigger, false).passedThrough());
        CHECK_FALSE(h.addon.isRecording());
    });

    h.run();
}

TEST_CASE("Long non-Preedit AuxUp truncates and invalid UTF-8 is sanitized",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlags{});
    CapturedSession captured;

    h.add(1, [&]() {
        h.tapKey(ic, h.trigger);
        captured = h.captureSession();
    });
    h.add(50, [&]() {
        std::string longCjk;
        for (int i = 0; i < 40; ++i) {
            longCjk += "中";
        }
        longCjk.push_back(static_cast<char>(0xFF)); // invalid UTF-8 byte
        captured.cb(AsrEvent{captured.id, AsrEventKind::Partial, longCjk});
    });
    h.add(30, [&]() {
        const std::string aux = ic.inputPanel().auxUp().toString();
        CHECK(aux.find("...") != std::string::npos);
        CHECK(fcitx::utf8::validate(aux));
        captured.cb(AsrEvent{captured.id, AsrEventKind::Final,
                             std::string("ok\xFF" "done", 7)});
    });
    h.add(30, [&]() {
        REQUIRE_FALSE(ic.committed.empty());
        CHECK(ic.committed.back() == "okdone");
    });

    h.run();
}

TEST_CASE("Escape during Recording cancels and rejects stale session Final",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    CapturedSession stale;

    h.add(1, [&]() {
        h.sendKey(ic, h.trigger, false);
        stale = h.captureSession();
    });
    h.add(90, [&]() {
        REQUIRE(h.addon.isRecording());
        CHECK(h.sendKey(ic, fcitx::Key(FcitxKey_Escape), false).consumed());
        CHECK_FALSE(h.addon.isRecording());
        CHECK_FALSE(h.addon.isFinalizing());
        CHECK(ic.lastPreedit.empty());
        CHECK(ic.inputPanel().auxUp().toString().empty());
        CHECK(h.sendKey(ic, fcitx::Key(FcitxKey_Escape), true).consumed());
        if (stale.cb) {
            stale.cb(AsrEvent{stale.id, AsrEventKind::Final, "SHOULD_IGNORE"});
        }
    });
    h.add(30, [&]() { CHECK(ic.committed.empty()); });

    h.run();
}

TEST_CASE("Escape during Finalizing cancels and suppresses late Final",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    CapturedSession stale;

    h.add(1, [&]() {
        h.asrState->autoEmitFinalOnStop.store(false);
        h.tapKey(ic, h.trigger);
    });
    h.add(90, [&]() {
        h.tapKey(ic, h.trigger);
        REQUIRE(h.addon.isFinalizing());
        stale = h.captureSession();
        CHECK(h.sendKey(ic, fcitx::Key(FcitxKey_Escape), false).consumed());
        CHECK_FALSE(h.addon.isRecording());
        CHECK_FALSE(h.addon.isFinalizing());
        CHECK(ic.lastPreedit.empty());
        CHECK(ic.inputPanel().auxUp().toString().empty());
        if (stale.cb) {
            stale.cb(AsrEvent{stale.id, AsrEventKind::Final, "LATE_ESC"});
        }
    });
    h.add(30, [&]() { CHECK(ic.committed.empty()); });

    h.run();
}

TEST_CASE("Manual typing during Finalizing commits partial and passes key through",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    CapturedSession stale;

    h.add(1, [&]() {
        h.asrState->autoEmitFinalOnStop.store(false);
        h.tapKey(ic, h.trigger);
    });
    h.add(90, [&]() {
        h.tapKey(ic, h.trigger);
        REQUIRE(h.addon.isFinalizing());
        stale = h.captureSession();
        CHECK(h.sendKey(ic, fcitx::Key(FcitxKey_a), false).passedThrough());
        CHECK_FALSE(h.addon.isRecording());
        CHECK_FALSE(h.addon.isFinalizing());
        CHECK(ic.lastPreedit.empty());
        CHECK(ic.inputPanel().auxUp().toString().empty());
        CHECK(ic.committed == std::vector<std::string>{"你好"});
        if (stale.cb) {
            stale.cb(AsrEvent{stale.id, AsrEventKind::Final, "LATE_TYPE"});
        }
    });
    h.add(30,
          [&]() { CHECK(ic.committed == std::vector<std::string>{"你好"}); });

    h.run();
}

TEST_CASE("startRecording clears InputPanel and arrow key commits partial text",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);

    h.add(1, [&]() {
        ic.inputPanel().setPreedit(fcitx::Text("pinyin"));
        ic.inputPanel().setAuxDown(fcitx::Text("cand"));
        h.tapKey(ic, h.trigger);
        REQUIRE(h.addon.isRecording());
        CHECK(ic.inputPanel().preedit().empty());
        CHECK(ic.inputPanel().auxDown().empty());
    });
    h.add(40, [&]() {
        REQUIRE(ic.lastPreedit == "你好");
        CHECK(h.sendKey(ic, fcitx::Key(FcitxKey_Left), false).passedThrough());
        CHECK_FALSE(h.addon.isRecording());
        CHECK_FALSE(h.addon.isFinalizing());
        CHECK(ic.lastPreedit.empty());
        CHECK(ic.inputPanel().auxUp().toString().empty());
        CHECK(ic.committed == std::vector<std::string>{"你好"});
    });

    h.run();
}

TEST_CASE("Cancelling during 150ms tail window aborts without committing",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);

    h.add(1, [&]() {
        h.asrState->autoEmitFinalOnStop.store(false);
        h.tapKey(ic, h.trigger);
    });
    h.add(90, [&]() {
        h.tapKey(ic, h.trigger);
        REQUIRE(h.addon.isFinalizing());
        CHECK(ic.committed.empty());
        h.sendKey(ic, fcitx::Key(FcitxKey_Escape), false);
        CHECK_FALSE(h.addon.isFinalizing());
    });
    h.add(60, [&]() { CHECK(ic.committed.empty()); });

    h.run();
}

TEST_CASE("ASR Error event clears UI and returns to Idle without committing",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    CapturedSession captured;

    h.add(1, [&]() {
        h.tapKey(ic, h.trigger);
        captured = h.captureSession();
    });
    h.add(40, [&]() {
        captured.cb(
            AsrEvent{captured.id, AsrEventKind::Error, "network failed"});
    });
    h.add(30, [&]() {
        CHECK_FALSE(h.addon.isRecording());
        CHECK_FALSE(h.addon.isFinalizing());
        CHECK(ic.lastPreedit.empty());
        CHECK(ic.inputPanel().auxUp().toString().empty());
        CHECK(ic.committed.empty());
    });

    h.run();
}

TEST_CASE("Focus switch during Finalizing cancels and suppresses late Final",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext icA(h.instance);
    icA.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    TestInputContext icB(h.instance);
    icB.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    CapturedSession stale;

    h.add(1, [&]() {
        h.asrState->autoEmitFinalOnStop.store(false);
        h.addon.handleFocusIn(&icA);
        h.tapKey(icA, h.trigger);
    });
    h.add(90, [&]() {
        h.tapKey(icA, h.trigger);
        REQUIRE(h.addon.isFinalizing());
        stale = h.captureSession();
        h.addon.handleFocusOut(&icA);
        h.addon.handleFocusIn(&icB);
        CHECK_FALSE(h.addon.isRecording());
        CHECK_FALSE(h.addon.isFinalizing());
        CHECK(icA.lastPreedit.empty());
        CHECK(icA.inputPanel().auxUp().toString().empty());
        if (stale.cb) {
            stale.cb(AsrEvent{stale.id, AsrEventKind::Final, "LATE_FOCUS"});
        }
    });
    h.add(30, [&]() {
        CHECK(icA.committed.empty());
        CHECK(icB.committed.empty());
    });

    h.run();
}

TEST_CASE("FocusIn(B) without FocusOut(A) during Recording cancels cleanly",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext icA(h.instance);
    icA.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    TestInputContext icB(h.instance);
    icB.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);

    h.add(1, [&]() {
        h.addon.handleFocusIn(&icA);
        h.tapKey(icA, h.trigger);
    });
    h.add(90, [&]() {
        h.addon.handleFocusIn(&icB);
        CHECK_FALSE(h.addon.isRecording());
        CHECK_FALSE(h.addon.isFinalizing());
        CHECK(icA.lastPreedit.empty());
    });
    h.add(30, [&]() {
        CHECK(icA.committed.empty());
        CHECK(icB.committed.empty());
    });

    h.run();
}

TEST_CASE("InputContextReset cancels Recording and Finalizing cleanly",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    CapturedSession stale;

    h.add(1, [&]() { h.tapKey(ic, h.trigger); });
    h.add(90, [&]() {
        REQUIRE(ic.lastPreedit == "你好");
        h.addon.handleReset(&ic);
        CHECK_FALSE(h.addon.isRecording());
        CHECK_FALSE(h.addon.isFinalizing());
        CHECK(ic.lastPreedit.empty());
        CHECK(ic.inputPanel().auxUp().toString().empty());
        CHECK(ic.committed.empty());
    });
    h.add(90, [&]() {
        // Re-activating starts a fresh recording instead of stopping/committing old one.
        h.asrState->autoEmitFinalOnStop.store(false);
        h.tapKey(ic, h.trigger);
        CHECK(h.addon.isRecording());
    });
    h.add(90, [&]() {
        CHECK(ic.committed.empty());
        // Also verify reset cancels Finalizing and suppresses late Final.
        h.tapKey(ic, h.trigger);
        REQUIRE(h.addon.isFinalizing());
        stale = h.captureSession();
        h.addon.handleReset(&ic);
        CHECK_FALSE(h.addon.isRecording());
        CHECK_FALSE(h.addon.isFinalizing());
        if (stale.cb) {
            stale.cb(AsrEvent{stale.id, AsrEventKind::Final, "LATE_RESET"});
        }
    });
    h.add(30, [&]() { CHECK(ic.committed.empty()); });

    h.run();
}

TEST_CASE("Configured punctuation modes filter both Partial preedit and Final commit",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    CapturedSession cap;

    auto setMode = [&](const char *mode) {
        fcitx::RawConfig raw;
        raw.setValueByPath("Engine", "dictation_asr_doubao");
        raw.setValueByPath("TextProcessing/PunctuationMode", mode);
        h.addon.setConfig(raw);
    };

    SECTION("Omit Trailing Punctuation") {
        h.add(1, [&]() {
            setMode("Omit Trailing Punctuation");
            h.tapKey(ic, h.trigger);
            cap = h.captureSession();
        });
        h.add(40, [&]() {
            cap.cb(AsrEvent{cap.id, AsrEventKind::Partial, "明天去那里玩？"});
        });
        h.add(30, [&]() {
            CHECK(ic.lastPreedit == "明天去那里玩");
            cap.cb(AsrEvent{cap.id, AsrEventKind::Final, "你好。"});
        });
        h.add(30, [&]() {
            CHECK(ic.committed == std::vector<std::string>{"你好"});
        });
        h.run();
    }

    SECTION("Omit All Punctuation") {
        h.add(1, [&]() {
            setMode("Omit All Punctuation");
            h.tapKey(ic, h.trigger);
            cap = h.captureSession();
        });
        h.add(40, [&]() {
            cap.cb(AsrEvent{cap.id, AsrEventKind::Partial, "天啊！他是谁？"});
        });
        h.add(30, [&]() {
            CHECK(ic.lastPreedit == "天啊他是谁");
            cap.cb(AsrEvent{cap.id, AsrEventKind::Final, "天啊！他是谁？"});
        });
        h.add(30, [&]() {
            CHECK(ic.committed == std::vector<std::string>{"天啊他是谁"});
        });
        h.run();
    }

    SECTION("Replace Punctuation with Space") {
        h.add(1, [&]() {
            setMode("Replace Punctuation with Space");
            h.tapKey(ic, h.trigger);
            cap = h.captureSession();
        });
        h.add(40, [&]() {
            cap.cb(AsrEvent{cap.id, AsrEventKind::Partial, "天啊！他是谁？"});
        });
        h.add(30, [&]() {
            CHECK(ic.lastPreedit == "天啊 他是谁");
            cap.cb(AsrEvent{cap.id, AsrEventKind::Final, "天啊！他是谁？"});
        });
        h.add(30, [&]() {
            CHECK(ic.committed == std::vector<std::string>{"天啊 他是谁"});
        });
        h.run();
    }
}

TEST_CASE("finishSession commits string before clearing client preedit",
          "[addon][integration]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);

    h.add(1, [&]() { h.tapKey(ic, h.trigger); });
    h.add(90, [&]() {
        REQUIRE(ic.lastPreedit == "你好");
        h.tapKey(ic, h.trigger);
    });
    h.add(60, [&]() {
        REQUIRE(ic.events.size() >= 3);
        const std::size_t n = ic.events.size();
        CHECK(ic.events[n - 2] == "commit:你好世界。");
        CHECK(ic.events[n - 1] == "preedit:");

        auto lastPartialIt = ic.events.rend();
        for (auto it = ic.events.rbegin() + 2; it != ic.events.rend(); ++it) {
            if (*it == "preedit:你好") {
                lastPartialIt = it;
                break;
            }
        }
        REQUIRE(lastPartialIt != ic.events.rend());
        for (auto it = ic.events.rbegin() + 2; it != lastPartialIt; ++it) {
            CHECK(*it != "preedit:");
        }
    });

    h.run();
}

TEST_CASE("Privacy gate only forwards surrounding text and client program when "
          "allowed by provider policy",
          "[addon][privacy]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance, "secret-editor");
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
    ic.surroundingText().setText("hello world", 5, 5);

    h.add(1, [&]() {
        h.asrState->allowSurroundingText.store(false);
        h.asrState->allowClientProgram.store(false);
        h.tapKey(ic, h.trigger);
        std::scoped_lock lock(h.asrState->mutex);
        CHECK_FALSE(h.asrState->lastParams.has_surrounding_text);
        CHECK(h.asrState->lastParams.surrounding_text.empty());
        CHECK(h.asrState->lastParams.client_program.empty());
    });
    h.add(350, [&]() {
        h.tapKey(ic, fcitx::Key(FcitxKey_Escape));
        h.asrState->allowSurroundingText.store(true);
        h.asrState->allowClientProgram.store(true);
        REQUIRE(h.tapKey(ic, h.trigger).consumed());
        REQUIRE(h.addon.isRecording());
        std::scoped_lock lock(h.asrState->mutex);
        CHECK(h.asrState->lastParams.has_surrounding_text);
        CHECK(h.asrState->lastParams.surrounding_text == "hello world");
        CHECK(h.asrState->lastParams.preceding_text == "hello");
        CHECK(h.asrState->lastParams.following_text == " world");
        CHECK(h.asrState->lastParams.client_program == "secret-editor");
    });

    h.run();
}

TEST_CASE("Disabled or missing configured provider fails without opening audio "
          "or falling back",
          "[addon][privacy]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);

    h.add(1, [&]() {
        {
            std::scoped_lock lock(h.asrState->mutex);
            h.asrState->queryError = "ASR provider plugin is disabled";
        }
        h.tapKey(ic, h.trigger);
        CHECK_FALSE(h.addon.isRecording());
        CHECK_FALSE(h.addon.isFinalizing());
        CHECK(h.audioOpenCount.load() == 0);
        CHECK(h.asrState->startCount.load() == 0);
    });

    h.run();
}

TEST_CASE("Empty Engine auto-selects the first enabled provider",
          "[addon][config]") {
    AddonTestHarness h;
    TestInputContext ic(h.instance);
    ic.setCapabilityFlags(fcitx::CapabilityFlag::Preedit);

    h.add(1, [&]() {
        fcitx::RawConfig raw;
        raw.setValueByPath("Engine", "");
        h.addon.setConfig(raw);
        h.tapKey(ic, h.trigger);
        std::scoped_lock lock(h.asrState->mutex);
        CHECK(h.asrState->lastProviderId == "dictation_asr_doubao");
    });

    h.run();
}
