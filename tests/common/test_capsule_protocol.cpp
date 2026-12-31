#include <cmath>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "common/capsule_protocol.h"
#include <fcitx5-dictation/fd.h>

using namespace fcitx::dictation;

TEST_CASE("CapsuleCommand round-trips UTF-8 text and clamps RMS",
          "[common][capsule_protocol]") {
    UniqueFd parent;
    UniqueFd child;
    REQUIRE(createDatagramSocketPair(parent, child));

    CapsuleCommand cmd{CapsuleCommandKind::Listening, 1.5f, "正在聆听你好"};
    REQUIRE(sendCapsuleCommand(parent.get(), cmd));

    const auto received = recvCapsuleCommand(child.get());
    REQUIRE(received.has_value());
    CHECK(received->kind == CapsuleCommandKind::Listening);
    CHECK(received->rms == 1.0f);
    CHECK(received->text == "正在聆听你好");
}

TEST_CASE("CapsuleCommand truncation respects UTF-8 codepoint boundaries",
          "[common][capsule_protocol]") {
    std::string longUtf8;
    while (longUtf8.size() < kMaxCapsuleTextBytes + 30) {
        longUtf8 += "中"; // 3 bytes each
    }
    const auto encoded =
        encodeCapsuleCommand({CapsuleCommandKind::Finalizing, 0.25f, longUtf8});
    const auto decoded = decodeCapsuleCommand(encoded);
    REQUIRE(decoded.has_value());
    CHECK(decoded->text.size() <= kMaxCapsuleTextBytes);
    CHECK(decoded->text.size() % 3 == 0);
}

TEST_CASE("CapsuleEvent round-trips on reverse channel",
          "[common][capsule_protocol]") {
    UniqueFd parent;
    UniqueFd child;
    REQUIRE(createDatagramSocketPair(parent, child));

    REQUIRE(sendCapsuleEvent(child.get(), {CapsuleEventKind::RequestStop}));
    const auto ev = recvCapsuleEvent(parent.get());
    REQUIRE(ev.has_value());
    CHECK(ev->kind == CapsuleEventKind::RequestStop);
}

TEST_CASE("CapsuleCommand sanitizes non-finite RMS to zero",
          "[common][capsule_protocol]") {
    const auto encoded = encodeCapsuleCommand(
        {CapsuleCommandKind::Listening, std::nanf(""), "hi"});
    const auto decoded = decodeCapsuleCommand(encoded);
    REQUIRE(decoded.has_value());
    CHECK(decoded->rms == 0.0f);
    CHECK(decoded->text == "hi");
}
