#pragma once

#include <string>
#include <string_view>

#include "processor/punctuation.h"

namespace fcitx::dictation {

struct ProcessOptions {
    PunctuationMode punctuation = PunctuationMode::Smart;
    bool autoSpace = true;
};

/// Runs the dictation text processing pipeline (UTF-8 sanitization ->
/// punctuation processing -> CJK/Latin spacing). Idempotent across all modes.
std::string processText(std::string_view text,
                        const ProcessOptions &options = {});

} // namespace fcitx::dictation
