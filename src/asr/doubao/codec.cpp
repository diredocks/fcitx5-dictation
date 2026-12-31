#include "asr/doubao/protocol.h"

#include <cctype>
#include <nlohmann/json.hpp>

#include "asr/protobuf_utils.h"

namespace fcitx::dictation::doubao {

namespace {

std::string trim(std::string_view v) {
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) {
        v.remove_prefix(1);
    }
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) {
        v.remove_suffix(1);
    }
    return std::string(v);
}

} // namespace

void appendVarint(std::vector<uint8_t> &out, uint64_t value) {
    pb::appendVarint(out, value);
}

bool decodeVarint(std::span<const uint8_t> data, std::size_t &index,
                  uint64_t &value) {
    return pb::decodeVarint(data, index, value);
}

std::vector<uint8_t> serializeWsRequest(const WsRequest &req) {
    pb::Writer w;
    if (!req.token.empty()) w.str(1, req.token);
    if (!req.appkey.empty()) w.str(2, req.appkey);
    if (!req.namespace_name.empty()) w.str(3, req.namespace_name);
    if (!req.version.empty()) w.str(4, req.version);
    if (!req.event.empty()) w.str(5, req.event);
    if (!req.payload.empty()) w.str(6, req.payload);
    if (!req.audio.empty()) w.bytes(7, req.audio);
    if (!req.task_id.empty()) w.str(8, req.task_id);
    if (req.seq_id != 0) w.varint(9, req.seq_id);
    if (!req.session_id.empty()) w.str(10, req.session_id);
    return std::move(w).take();
}

bool parseWsResponse(std::span<const uint8_t> data, WsResponse &out,
                     std::string &error) {
    out = WsResponse{};
    pb::Message msg;
    if (!pb::Message::parse(data, msg, error)) {
        return false;
    }
    for (const auto &f : msg.fields()) {
        if (f.wire == pb::Field::WireType::Varint) {
            if (f.number == 5) out.status_code = static_cast<int32_t>(f.varintVal);
            if (f.number == 9) out.seq_id = f.varintVal;
        } else if (f.wire == pb::Field::WireType::Bytes) {
            const std::string_view sv(
                reinterpret_cast<const char *>(f.bytesVal.data()),
                f.bytesVal.size());
            if (f.number == 1) out.task_id.assign(sv);
            if (f.number == 2) out.message_id.assign(sv);
            if (f.number == 3) out.namespace_name.assign(sv);
            if (f.number == 4) out.event.assign(sv);
            if (f.number == 6) out.status_text.assign(sv);
            if (f.number == 7) out.payload.assign(sv);
            if (f.number == 8) out.data = f.bytesVal;
            if (f.number == 10) out.session_id.assign(sv);
        }
    }
    return true;
}

std::optional<std::string>
TranscriptState::applyPayload(std::string_view jsonPayload) {
    nlohmann::json body;
    try {
        body = nlohmann::json::parse(jsonPayload);
    } catch (...) {
        return std::nullopt;
    }
    const auto resultsIt = body.find("results");
    if (!body.is_object() || resultsIt == body.end() || !resultsIt->is_array() ||
        resultsIt->empty() || !(*resultsIt)[0].is_object()) {
        return std::nullopt;
    }
    const auto &first = (*resultsIt)[0];
    isInterim_ = first.value("is_interim", true);
    vadFinished_ = first.value("is_vad_finished", false);

    if (!first.contains("text") || !first["text"].is_string()) {
        return std::nullopt;
    }
    const std::string text = trim(first["text"].get<std::string>());
    if (text.empty()) return std::nullopt;

    if (text != latestText_) {
        latestText_ = text;
        return latestText_;
    }
    return std::nullopt;
}

} // namespace fcitx::dictation::doubao
