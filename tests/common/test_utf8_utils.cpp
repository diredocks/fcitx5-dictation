#include <string>

#include <catch2/catch_test_macros.hpp>

#include <fcitx5-dictation/utf8_utils.h>

using namespace fcitx::dictation;

TEST_CASE("isValidUtf8 validates well-formed and rejects malformed sequences",
          "[common][utf8]") {
    CHECK(isValidUtf8("hello 你好 \xF0\x9F\x98\x80"));
    CHECK_FALSE(isValidUtf8(std::string("bad\xFF", 4)));
    CHECK_FALSE(isValidUtf8("\xC0\xAF"));     // overlong encoding
    CHECK_FALSE(isValidUtf8("\xED\xA0\x80")); // UTF-16 surrogate
    CHECK_FALSE(isValidUtf8("\xE4\xBD"));     // truncated 3-byte sequence
}

TEST_CASE("sanitizeUtf8 strips invalid bytes and preserves valid codepoints",
          "[common][utf8]") {
    const std::string raw("a\xFF" "中\xED\xA0\x80!", 9);
    REQUIRE(sanitizeUtf8(raw) == "a中!");
}

TEST_CASE("clampUtf8Boundary snaps back to codepoint start", "[common][utf8]") {
    REQUIRE(clampUtf8Boundary("你好", 4) == 3);
}

TEST_CASE("truncateUtf8Tail keeps trailing codepoints with ellipsis",
          "[common][utf8]") {
    std::string longCjk;
    for (int i = 0; i < 10; ++i) {
        longCjk += "中";
    }
    CHECK(truncateUtf8Tail(longCjk, 10) == longCjk);
    CHECK(truncateUtf8Tail(longCjk, 4) == "...中中中中");
}

TEST_CASE("decodeUtf8 decodes multibyte codepoints and rejects invalid bytes",
          "[common][utf8]") {
    char32_t cp = 0;
    REQUIRE(decodeUtf8("中", 0, cp) == 3);
    CHECK(cp == U'\u4E2D');

    REQUIRE(decodeUtf8("\xF0\x9F\x98\x80", 0, cp) == 4);
    CHECK(cp == U'\U0001F600');

    CHECK(decodeUtf8(std::string("\xFF", 1), 0, cp) == 0);
}
