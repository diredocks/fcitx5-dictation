#pragma once

#include <string>
#include <string_view>

namespace fcitx::dictation {

enum class PunctuationMode {
    Smart,            // Keep ASR punctuation as-is (default)
    StripTrailing,    // Omit sentence-final punctuation at end of text
    StripAll,         // Omit all punctuation
    ReplaceWithSpace, // Replace punctuation with single spaces (trimmed)
};

/// Rewrites or strips punctuation according to mode.
std::string processPunctuation(std::string_view text, PunctuationMode mode);

} // namespace fcitx::dictation
