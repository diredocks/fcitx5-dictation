#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace fcitx::dictation {

enum class AsrEventKind {
    Ready,
    Partial,
    Final,
    Error,
};

struct AsrEvent {
    uint64_t session_id = 0;
    AsrEventKind kind = AsrEventKind::Ready;
    std::string text;
};

struct AsrProviderPrivacy {
    bool allow_surrounding_text = false;
    bool allow_client_program = false;
};

struct AsrSessionParams {
    uint64_t session_id = 0;
    bool has_surrounding_text = false;
    std::string surrounding_text;
    unsigned int surrounding_cursor = 0;
    unsigned int surrounding_anchor = 0;
    std::string preceding_text;
    std::string following_text;
    std::string client_program;
};

using AsrEventCallback = std::function<void(AsrEvent)>;

} // namespace fcitx::dictation
