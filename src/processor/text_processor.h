#pragma once

#include <string>
#include <string_view>

#include "processor/punctuation.h"

namespace fcitx::dictation {

struct ProcessOptions {
    PunctuationMode punctuation = PunctuationMode::Smart;
};

/// Runs the dictation text processing pipeline (UTF-8 sanitization ->
/// punctuation processing). Idempotent across all modes.
std::string processText(std::string_view text,
                        const ProcessOptions &options = {});

} // namespace fcitx::dictation
