#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace fcitx::dictation {

/// Strict RFC 3629 UTF-8 validation (rejects overlongs, surrogates, > U+10FFFF).
bool isValidUtf8(std::string_view text) noexcept;

/// Returns text unchanged when valid, otherwise drops invalid byte sequences.
std::string sanitizeUtf8(std::string_view text);

/// Clamps maxBytes down to the nearest UTF-8 codepoint boundary.
std::size_t clampUtf8Boundary(std::string_view text,
                              std::size_t maxBytes) noexcept;

/// Sanitizes text and keeps at most the trailing maxChars codepoints,
/// prefixing "..." when truncated.
std::string truncateUtf8Tail(std::string_view text, std::size_t maxChars);

/// Decodes one valid RFC 3629 UTF-8 codepoint starting at text[pos].
/// Returns the byte length (1..4) and writes the scalar value to out,
/// or returns 0 if invalid/truncated.
std::size_t decodeUtf8(std::string_view text, std::size_t pos,
                       char32_t &out) noexcept;

} // namespace fcitx::dictation
