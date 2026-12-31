#include <string>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

#include "processor/text_processor.h"

using namespace fcitx::dictation;

namespace {

void checkMode(PunctuationMode mode, std::string_view input,
               std::string_view expected) {
    CAPTURE(input);
    const std::string actual = processPunctuation(input, mode);
    CHECK(actual == expected);
    CHECK(processPunctuation(actual, mode) == actual); // idempotent
}

} // namespace

TEST_CASE("Smart mode preserves punctuation", "[processor][punctuation]") {
    checkMode(PunctuationMode::Smart, "天啊！他是谁？", "天啊！他是谁？");
}

TEST_CASE("StripTrailing removes only trailing sentence/pause punctuation",
          "[processor][punctuation]") {
    checkMode(PunctuationMode::StripTrailing, "你好。", "你好");
    checkMode(PunctuationMode::StripTrailing, "明天去那里玩？", "明天去那里玩");
    checkMode(PunctuationMode::StripTrailing, "天啊！他是谁？", "天啊！他是谁");
    checkMode(PunctuationMode::StripTrailing, "等等……", "等等");
    checkMode(PunctuationMode::StripTrailing, "你好。  ", "你好");
    checkMode(PunctuationMode::StripTrailing, "《三体》。", "《三体》");
    checkMode(PunctuationMode::StripTrailing, "3.14", "3.14");
    checkMode(PunctuationMode::StripTrailing, "C++", "C++");
    checkMode(PunctuationMode::StripTrailing, "。？！", "");
}

TEST_CASE("StripAll removes punctuation while keeping decimals and word spaces",
          "[processor][punctuation]") {
    checkMode(PunctuationMode::StripAll, "天啊！他是谁？", "天啊他是谁");
    checkMode(PunctuationMode::StripAll, "你好，世界。", "你好世界");
    checkMode(PunctuationMode::StripAll, "Hello, world!", "Hello world");
    checkMode(PunctuationMode::StripAll, "a , b", "a b");
    checkMode(PunctuationMode::StripAll, "他说：“你好！”", "他说你好");
    checkMode(PunctuationMode::StripAll, "圆周率是3.14，时间是10:30！",
              "圆周率是3.14时间是10:30");
    checkMode(PunctuationMode::StripAll, "don't stop!", "don't stop");
    checkMode(PunctuationMode::StripAll, "C++ 50% Wi-Fi", "C++ 50% Wi-Fi");
    checkMode(PunctuationMode::StripAll, "？！。", "");
}

TEST_CASE("ReplaceWithSpace replaces punctuation with collapsed trimmed spaces",
          "[processor][punctuation]") {
    checkMode(PunctuationMode::ReplaceWithSpace, "天啊！他是谁？",
              "天啊 他是谁");
    checkMode(PunctuationMode::ReplaceWithSpace, "你好。", "你好");
    checkMode(PunctuationMode::ReplaceWithSpace, "天啊！！他是谁？！",
              "天啊 他是谁");
    checkMode(PunctuationMode::ReplaceWithSpace, "Hello, world!",
              "Hello world");
    checkMode(PunctuationMode::ReplaceWithSpace, "“你好”，他说。",
              "你好 他说");
    checkMode(PunctuationMode::ReplaceWithSpace, "圆周率是3.14，时间是10:30！",
              "圆周率是3.14 时间是10:30");
    checkMode(PunctuationMode::ReplaceWithSpace, "don't stop!", "don't stop");
    checkMode(PunctuationMode::ReplaceWithSpace, "？！。", "");
}

TEST_CASE("processText chains UTF-8 sanitization and punctuation processing",
          "[processor][text_processor]") {
    static constexpr char kRawInvalid[] = "天啊！\xFF" "他是谁？";
    const std::string rawInvalid(kRawInvalid, sizeof(kRawInvalid) - 1);

    CHECK(processText(rawInvalid, ProcessOptions{PunctuationMode::Smart}) ==
          "天啊！他是谁？");
    CHECK(processText(rawInvalid,
                      ProcessOptions{PunctuationMode::ReplaceWithSpace}) ==
          "天啊 他是谁");
}

TEST_CASE("processText adds CJK/Latin spacing unless disabled",
          "[processor][text_processor]") {
    CHECK(processText("我用了fcitx5输入", ProcessOptions{PunctuationMode::Smart}) ==
          "我用了 fcitx5 输入");
    CHECK(processText("我用了fcitx5输入",
                      ProcessOptions{PunctuationMode::Smart, false}) ==
          "我用了fcitx5输入");
    CHECK(processText("圆周率是3.14，时间是10:30！",
                      ProcessOptions{PunctuationMode::StripAll}) ==
          "圆周率是 3.14 时间是 10:30");
    const std::string once =
        processText("你好world，2024年", ProcessOptions{PunctuationMode::Smart});
    CHECK(once == "你好 world，2024 年");
    CHECK(processText(once, ProcessOptions{PunctuationMode::Smart}) == once);
}
