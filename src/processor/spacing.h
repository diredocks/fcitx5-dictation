#pragma once

#include <string>
#include <string_view>

namespace fcitx::dictation {

/// Inserts a single ASCII space between CJK ideographs and adjacent ASCII
/// alphanumerics (e.g. "你好world" -> "你好 world", "2024年" -> "2024 年").
/// Existing text (including whitespace) is preserved; idempotent.
std::string addCjkLatinSpacing(std::string_view text);

} // namespace fcitx::dictation
