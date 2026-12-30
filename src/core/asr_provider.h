#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/pulse_capture.h"

namespace fcitx::voice {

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

class AsrProvider {
public:
    virtual ~AsrProvider() = default;

    virtual void start(const AsrSessionParams &params,
                       std::shared_ptr<PcmRingBuffer> audioBuffer,
                       AsrEventCallback callback) = 0;
    virtual void stop() = 0;
    virtual void cancel() = 0;
};

using AsrProviderFactory =
    std::function<std::unique_ptr<AsrProvider>(AsrEngine, ThreadReaper &)>;

std::unique_ptr<AsrProvider> createDoubaoImeProvider(ThreadReaper &reaper);
std::unique_ptr<AsrProvider> createAgyCliProvider(ThreadReaper &reaper);

} // namespace fcitx::voice
