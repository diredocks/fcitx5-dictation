#include "processor/text_processor.h"

#include <fcitx5-dictation/utf8_utils.h>
#include "processor/spacing.h"

namespace fcitx::dictation {

std::string processText(std::string_view text, const ProcessOptions &options) {
    std::string out = sanitizeUtf8(text);
    out = processPunctuation(out, options.punctuation);
    if (options.autoSpace) {
        out = addCjkLatinSpacing(out);
    }
    return out;
}

} // namespace fcitx::dictation
