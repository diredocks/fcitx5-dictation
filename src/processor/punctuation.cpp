#include "processor/punctuation.h"

#include <cstddef>
#include <span>
#include <vector>

#include <fcitx5-dictation/utf8_utils.h>

namespace fcitx::dictation {

namespace {

struct CodepointSpan {
    char32_t cp = 0;
    std::size_t start = 0;
    std::size_t len = 0;
};

bool isWhitespace(char32_t cp) noexcept {
    switch (cp) {
    case U' ':
    case U'\t':
    case U'\r':
    case U'\n':
    case U'\u00A0': // NBSP
    case U'\u3000': // Ideographic space
        return true;
    default:
        return false;
    }
}

bool isAsciiDigit(char32_t cp) noexcept {
    return cp >= U'0' && cp <= U'9';
}

bool isAsciiAlpha(char32_t cp) noexcept {
    return (cp >= U'A' && cp <= U'Z') || (cp >= U'a' && cp <= U'z');
}

bool isTrailingPunctuation(char32_t cp) noexcept {
    switch (cp) {
    // ASCII
    case U'.':
    case U',':
    case U'?':
    case U'!':
    case U';':
    case U':':
    // CJK / fullwidth
    case U'\u3002': // 。
    case U'\uFF0C': // ，
    case U'\u3001': // 、
    case U'\uFF1F': // ？
    case U'\uFF01': // ！
    case U'\uFF1B': // ；
    case U'\uFF1A': // ：
    case U'\u2026': // …
    case U'\uFF0E': // ．
    case U'\uFF61': // ｡
    case U'\uFF64': // ､
        return true;
    default:
        return false;
    }
}

bool isPunctuation(char32_t cp, char32_t prev, char32_t next) noexcept {
    if ((cp == U'.' || cp == U',' || cp == U':') && isAsciiDigit(prev) &&
        isAsciiDigit(next)) {
        return false;
    }
    if ((cp == U'\'' || cp == U'\u2019') && isAsciiAlpha(prev) &&
        isAsciiAlpha(next)) {
        return false;
    }
    if (isTrailingPunctuation(cp)) {
        return true;
    }
    switch (cp) {
    // ASCII prose punctuation, quotes, brackets
    case U'\'':
    case U'"':
    case U'(':
    case U')':
    case U'[':
    case U']':
    case U'{':
    case U'}':
    case U'~':
    // Typographic / CJK quotes, dashes, brackets
    case U'\u2014': // —
    case U'\u2018': // ‘
    case U'\u2019': // ’
    case U'\u201C': // “
    case U'\u201D': // ”
    case U'\u00B7': // ·
    case U'\uFF5E': // ～
    case U'\uFF08': // （
    case U'\uFF09': // ）
    case U'\u300A': // 《
    case U'\u300B': // 》
    case U'\u3008': // 〈
    case U'\u3009': // 〉
    case U'\u300C': // 「
    case U'\u300D': // 」
    case U'\u300E': // 『
    case U'\u300F': // 』
    case U'\u3010': // 【
    case U'\u3011': // 】
    case U'\u3014': // 〔
    case U'\u3015': // 〕
        return true;
    default:
        return false;
    }
}

std::vector<CodepointSpan> decodeAll(std::string_view text) {
    std::vector<CodepointSpan> cps;
    cps.reserve(text.size());
    std::size_t pos = 0;
    while (pos < text.size()) {
        char32_t cp = 0;
        const std::size_t len = decodeUtf8(text, pos, cp);
        if (len == 0) {
            ++pos;
            continue;
        }
        cps.push_back(CodepointSpan{cp, pos, len});
        pos += len;
    }
    return cps;
}

std::string stripTrailing(std::string_view text,
                          std::span<const CodepointSpan> cps) {
    std::size_t probe = cps.size();
    while (probe > 0 && isWhitespace(cps[probe - 1].cp)) {
        --probe;
    }
    if (probe == 0 || !isTrailingPunctuation(cps[probe - 1].cp)) {
        return std::string(text);
    }
    while (probe > 0 && (isTrailingPunctuation(cps[probe - 1].cp) ||
                         isWhitespace(cps[probe - 1].cp))) {
        --probe;
    }
    if (probe == 0) {
        return {};
    }
    const auto &last = cps[probe - 1];
    return std::string(text.substr(0, last.start + last.len));
}

std::string stripAll(std::string_view text,
                     std::span<const CodepointSpan> cps) {
    std::string out;
    out.reserve(text.size());
    bool justSkippedPunct = false;
    for (std::size_t i = 0; i < cps.size(); ++i) {
        const char32_t prev = i > 0 ? cps[i - 1].cp : 0;
        const char32_t next = (i + 1 < cps.size()) ? cps[i + 1].cp : 0;
        const auto &cur = cps[i];
        if (isPunctuation(cur.cp, prev, next)) {
            justSkippedPunct = true;
            continue;
        }
        if (justSkippedPunct && isWhitespace(cur.cp) &&
            (out.empty() || out.back() == ' ')) {
            continue;
        }
        justSkippedPunct = false;
        out.append(text.data() + cur.start, cur.len);
    }
    return out;
}

std::string replaceWithSpace(std::string_view text,
                             std::span<const CodepointSpan> cps) {
    std::string out;
    out.reserve(text.size());
    bool hasContent = false;
    bool pendingSpace = false;
    for (std::size_t i = 0; i < cps.size(); ++i) {
        const char32_t prev = i > 0 ? cps[i - 1].cp : 0;
        const char32_t next = (i + 1 < cps.size()) ? cps[i + 1].cp : 0;
        const auto &cur = cps[i];
        if (isWhitespace(cur.cp) || isPunctuation(cur.cp, prev, next)) {
            if (hasContent) {
                pendingSpace = true;
            }
            continue;
        }
        if (pendingSpace) {
            out.push_back(' ');
            pendingSpace = false;
        }
        out.append(text.data() + cur.start, cur.len);
        hasContent = true;
    }
    return out;
}

} // namespace

std::string processPunctuation(std::string_view text, PunctuationMode mode) {
    if (text.empty() || mode == PunctuationMode::Smart) {
        return std::string(text);
    }
    const auto cps = decodeAll(text);
    switch (mode) {
    case PunctuationMode::Smart:
        return std::string(text);
    case PunctuationMode::StripTrailing:
        return stripTrailing(text, cps);
    case PunctuationMode::StripAll:
        return stripAll(text, cps);
    case PunctuationMode::ReplaceWithSpace:
        return replaceWithSpace(text, cps);
    }
    return std::string(text);
}

} // namespace fcitx::dictation
