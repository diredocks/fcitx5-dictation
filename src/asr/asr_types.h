#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fcitx::voice {

enum class AsrEngine {
    DoubaoIme,
    AgyCli,
};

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

struct AsrSessionParams {
    uint64_t session_id = 0;
    std::string proxy_url;
    bool proxy_for_doubao = false;
    std::vector<std::string> vocabulary;
    bool has_surrounding_text = false;
    std::string surrounding_text;
    unsigned int surrounding_cursor = 0;
    unsigned int surrounding_anchor = 0;
    std::string preceding_text;
    std::string following_text;
    std::string client_program;
};

using AsrEventCallback = std::function<void(AsrEvent)>;

} // namespace fcitx::voice
