#include "processor/text_processor.h"

#include "common/utf8_utils.h"

namespace fcitx::dictation {

std::string processText(std::string_view text, const ProcessOptions &options) {
    std::string out = sanitizeUtf8(text);
    return processPunctuation(out, options.punctuation);
}

} // namespace fcitx::dictation
