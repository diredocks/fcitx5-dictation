#include <fcitx5-dictation/utf8_utils.h>

#include <cstdint>

namespace fcitx::dictation {

namespace {

/// Returns byte length (1..4) of a valid UTF-8 sequence starting at data[pos],
/// or 0 if invalid/truncated.
std::size_t validCodepointLen(std::string_view data, std::size_t pos) noexcept {
    if (pos >= data.size()) {
        return 0;
    }
    const auto b0 = static_cast<uint8_t>(data[pos]);
    if (b0 <= 0x7F) {
        return 1;
    }
    auto isCont = [data](std::size_t idx) noexcept -> bool {
        return idx < data.size() &&
               (static_cast<uint8_t>(data[idx]) & 0xC0u) == 0x80u;
    };
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        return isCont(pos + 1) ? 2 : 0;
    }
    if (b0 >= 0xE0 && b0 <= 0xEF) {
        if (!isCont(pos + 1) || !isCont(pos + 2)) {
            return 0;
        }
        const auto b1 = static_cast<uint8_t>(data[pos + 1]);
        if (b0 == 0xE0 && b1 < 0xA0) return 0; // overlong
        if (b0 == 0xED && b1 >= 0xA0) return 0; // UTF-16 surrogate
        return 3;
    }
    if (b0 >= 0xF0 && b0 <= 0xF4) {
        if (!isCont(pos + 1) || !isCont(pos + 2) || !isCont(pos + 3)) {
            return 0;
        }
        const auto b1 = static_cast<uint8_t>(data[pos + 1]);
        if (b0 == 0xF0 && b1 < 0x90) return 0; // overlong
        if (b0 == 0xF4 && b1 >= 0x90) return 0; // > U+10FFFF
        return 4;
    }
    return 0;
}

} // namespace

bool isValidUtf8(std::string_view text) noexcept {
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t len = validCodepointLen(text, pos);
        if (len == 0) {
            return false;
        }
        pos += len;
    }
    return true;
}

std::string sanitizeUtf8(std::string_view text) {
    if (isValidUtf8(text)) {
        return std::string(text);
    }
    std::string out;
    out.reserve(text.size());
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t len = validCodepointLen(text, pos);
        if (len > 0) {
            out.append(text.data() + pos, len);
            pos += len;
        } else {
            ++pos;
        }
    }
    return out;
}

std::size_t clampUtf8Boundary(std::string_view text,
                              std::size_t maxBytes) noexcept {
    if (text.size() <= maxBytes) {
        return text.size();
    }
    std::size_t end = maxBytes;
    while (end > 0 && (static_cast<uint8_t>(text[end]) & 0xC0u) == 0x80u) {
        --end;
    }
    return end;
}

std::string truncateUtf8Tail(std::string_view text, std::size_t maxChars) {
    std::string clean = sanitizeUtf8(text);
    if (maxChars == 0) {
        return clean.empty() ? std::string{} : std::string("...");
    }

    std::size_t count = 0;
    for (std::size_t pos = 0; pos < clean.size();
         pos += validCodepointLen(clean, pos)) {
        ++count;
    }
    if (count <= maxChars) {
        return clean;
    }

    const std::size_t skip = count - maxChars;
    std::size_t pos = 0;
    for (std::size_t i = 0; i < skip; ++i) {
        pos += validCodepointLen(clean, pos);
    }
    return "..." + clean.substr(pos);
}

std::size_t decodeUtf8(std::string_view text, std::size_t pos,
                       char32_t &out) noexcept {
    const std::size_t len = validCodepointLen(text, pos);
    if (len == 0) {
        return 0;
    }
    const auto b = [text, pos](std::size_t offset) noexcept -> char32_t {
        return static_cast<uint8_t>(text[pos + offset]);
    };
    switch (len) {
    case 1:
        out = b(0);
        return 1;
    case 2:
        out = ((b(0) & 0x1Fu) << 6) | (b(1) & 0x3Fu);
        return 2;
    case 3:
        out = ((b(0) & 0x0Fu) << 12) | ((b(1) & 0x3Fu) << 6) | (b(2) & 0x3Fu);
        return 3;
    case 4:
        out = ((b(0) & 0x07u) << 18) | ((b(1) & 0x3Fu) << 12) |
              ((b(2) & 0x3Fu) << 6) | (b(3) & 0x3Fu);
        return 4;
    default:
        return 0;
    }
}

} // namespace fcitx::dictation
