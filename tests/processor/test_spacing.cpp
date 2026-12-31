#include <string>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

#include "processor/spacing.h"

using namespace fcitx::dictation;

namespace {

void checkSpacing(std::string_view input, std::string_view expected) {
    CAPTURE(input);
    const std::string actual = addCjkLatinSpacing(input);
    CHECK(actual == expected);
    CHECK(addCjkLatinSpacing(actual) == actual); // idempotent
}

} // namespace

TEST_CASE("addCjkLatinSpacing inserts spaces between CJK and ASCII alnum",
          "[processor][spacing]") {
    checkSpacing("你好world", "你好 world");
    checkSpacing("hello世界", "hello 世界");
    checkSpacing("使用fcitx5输入", "使用 fcitx5 输入");
    checkSpacing("共3个", "共 3 个");
    checkSpacing("2024年", "2024 年");
    checkSpacing("第1章", "第 1 章");
}

TEST_CASE("addCjkLatinSpacing preserves existing spaces and idempotent output",
          "[processor][spacing]") {
    checkSpacing("你好 world", "你好 world");
    checkSpacing(" hello世界 ", " hello 世界 ");
    checkSpacing("你好  world", "你好  world");
    checkSpacing("", "");
    checkSpacing("你好", "你好");
    checkSpacing("hello world", "hello world");
}

TEST_CASE("addCjkLatinSpacing does not add spaces around punctuation",
          "[processor][spacing]") {
    checkSpacing("你好，world", "你好，world");
    checkSpacing("hello,世界", "hello,世界");
    checkSpacing("中文(English)", "中文(English)");
    checkSpacing("中文.英文", "中文.英文");
}

TEST_CASE("addCjkLatinSpacing handles non-BMP CJK ideographs",
          "[processor][spacing]") {
    // U+20000 () is CJK Extension B.
    checkSpacing("\U00020000a", "\U00020000 a");
    checkSpacing("a\U00020000", "a \U00020000");
}
