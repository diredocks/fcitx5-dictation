#include "processor/spacing.h"

#include <cstddef>

#include <fcitx5-dictation/utf8_utils.h>

namespace fcitx::dictation {

namespace {

bool isCjkIdeograph(char32_t cp) noexcept {
    return (cp >= 0x3400 && cp <= 0x4DBF) ||   // Extension A
           (cp >= 0x4E00 && cp <= 0x9FFF) ||   // Unified Ideographs
           (cp >= 0xF900 && cp <= 0xFAFF) ||   // Compatibility Ideographs
           (cp >= 0x20000 && cp <= 0x2EBEF) || // Extensions B-F
           (cp >= 0x30000 && cp <= 0x3134F);   // Extensions G-H
}

bool isAsciiAlnum(char32_t cp) noexcept {
    return (cp >= U'A' && cp <= U'Z') || (cp >= U'a' && cp <= U'z') ||
           (cp >= U'0' && cp <= U'9');
}

} // namespace

std::string addCjkLatinSpacing(std::string_view text) {
    std::string out;
    out.reserve(text.size() + text.size() / 8);

    std::size_t pos = 0;
    bool hasPrev = false;
    char32_t prev = 0;
    while (pos < text.size()) {
        char32_t cp = 0;
        const std::size_t len = decodeUtf8(text, pos, cp);
        if (len == 0) {
            // Should not happen after UTF-8 sanitization; copy the byte as-is.
            out.push_back(text[pos++]);
            continue;
        }
        if (hasPrev && ((isCjkIdeograph(prev) && isAsciiAlnum(cp)) ||
                        (isAsciiAlnum(prev) && isCjkIdeograph(cp)))) {
            out.push_back(' ');
        }
        out.append(text.data() + pos, len);
        prev = cp;
        hasPrev = true;
        pos += len;
    }
    return out;
}

} // namespace fcitx::dictation
