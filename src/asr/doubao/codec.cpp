#include "asr/doubao/protocol.h"

#include <cctype>
#include <nlohmann/json.hpp>
#include <opus.h>
#include <utility>

namespace fcitx::dictation::doubao {

namespace {

constexpr std::size_t kMaxOpusPacketBytes = 1275;

void appendBytes(std::vector<uint8_t> &out, uint32_t field,
                 std::span<const uint8_t> value) {
    appendVarint(out, (static_cast<uint64_t>(field) << 3) | 2);
    appendVarint(out, value.size());
    out.insert(out.end(), value.begin(), value.end());
}

void appendStr(std::vector<uint8_t> &out, uint32_t field,
               std::string_view value) {
    appendBytes(out, field,
                std::span<const uint8_t>(
                    reinterpret_cast<const uint8_t *>(value.data()),
                    value.size()));
}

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
    do {
        uint8_t b = static_cast<uint8_t>(value & 0x7F);
        value >>= 7;
        out.push_back(value ? static_cast<uint8_t>(b | 0x80) : b);
    } while (value != 0);
}

bool decodeVarint(std::span<const uint8_t> data, std::size_t &index,
                  uint64_t &value) {
    uint64_t result = 0;
    for (unsigned shift = 0; shift < 64; shift += 7) {
        if (index >= data.size()) return false;
        const uint8_t b = data[index++];
        result |= static_cast<uint64_t>(b & 0x7F) << shift;
        if ((b & 0x80) == 0) {
            value = result;
            return true;
        }
    }
    return false;
}

std::vector<uint8_t> serializeWsRequest(const WsRequest &req) {
    std::vector<uint8_t> out;
    if (!req.token.empty()) appendStr(out, 1, req.token);
    if (!req.appkey.empty()) appendStr(out, 2, req.appkey);
    if (!req.namespace_name.empty()) appendStr(out, 3, req.namespace_name);
    if (!req.version.empty()) appendStr(out, 4, req.version);
    if (!req.event.empty()) appendStr(out, 5, req.event);
    if (!req.payload.empty()) appendStr(out, 6, req.payload);
    if (!req.audio.empty()) appendBytes(out, 7, req.audio);
    if (!req.task_id.empty()) appendStr(out, 8, req.task_id);
    if (req.seq_id != 0) {
        appendVarint(out, (9ULL << 3) | 0);
        appendVarint(out, req.seq_id);
    }
    if (!req.session_id.empty()) appendStr(out, 10, req.session_id);
    return out;
}

bool parseWsResponse(std::span<const uint8_t> data, WsResponse &out,
                     std::string &error) {
    out = WsResponse{};
    std::size_t idx = 0;
    while (idx < data.size()) {
        uint64_t key = 0;
        if (!decodeVarint(data, idx, key)) {
            error = "Unexpected end of protobuf key varint";
            return false;
        }
        const uint64_t field = key >> 3;
        const uint64_t wire = key & 0x07;
        if (wire == 0) {
            uint64_t val = 0;
            if (!decodeVarint(data, idx, val)) {
                error = "Unexpected end of protobuf varint value";
                return false;
            }
            if (field == 5) out.status_code = static_cast<int32_t>(val);
            if (field == 9) out.seq_id = val;
        } else if (wire == 1 || wire == 5) {
            const std::size_t skip = (wire == 1) ? 8 : 4;
            if (data.size() - idx < skip) {
                error = "Unexpected end of fixed-width field";
                return false;
            }
            idx += skip;
        } else if (wire == 2) {
            uint64_t len = 0;
            if (!decodeVarint(data, idx, len) || len > data.size() - idx) {
                error = "Unexpected end of length-delimited field";
                return false;
            }
            const auto *ptr = data.data() + idx;
            const std::size_t n = static_cast<std::size_t>(len);
            const std::string_view sv(reinterpret_cast<const char *>(ptr), n);
            idx += n;
            if (field == 1) out.task_id.assign(sv);
            if (field == 2) out.message_id.assign(sv);
            if (field == 3) out.namespace_name.assign(sv);
            if (field == 4) out.event.assign(sv);
            if (field == 6) out.status_text.assign(sv);
            if (field == 7) out.payload.assign(sv);
            if (field == 8) out.data.assign(ptr, ptr + n);
            if (field == 10) out.session_id.assign(sv);
        } else {
            error = "Unsupported protobuf wire type: " + std::to_string(wire);
            return false;
        }
    }
    return true;
}

OpusFrameEncoder::~OpusFrameEncoder() noexcept {
    if (encoder_) opus_encoder_destroy(encoder_);
}

OpusFrameEncoder::OpusFrameEncoder(OpusFrameEncoder &&other) noexcept
    : encoder_(std::exchange(other.encoder_, nullptr)) {}

OpusFrameEncoder &
OpusFrameEncoder::operator=(OpusFrameEncoder &&other) noexcept {
    if (this != &other) {
        if (encoder_) opus_encoder_destroy(encoder_);
        encoder_ = std::exchange(other.encoder_, nullptr);
    }
    return *this;
}

bool OpusFrameEncoder::init(std::string &error) {
    if (encoder_) {
        opus_encoder_destroy(encoder_);
        encoder_ = nullptr;
    }
    int err = OPUS_OK;
    encoder_ = opus_encoder_create(kOpusSampleRate, kOpusChannels,
                                   OPUS_APPLICATION_AUDIO, &err);
    if (!encoder_ || err != OPUS_OK) {
        error = "Opus encoder creation failed: " + std::to_string(err);
        if (encoder_) opus_encoder_destroy(encoder_);
        encoder_ = nullptr;
        return false;
    }
    if (opus_encoder_ctl(encoder_, OPUS_SET_VBR(0)) != OPUS_OK ||
        opus_encoder_ctl(encoder_, OPUS_SET_BITRATE(kOpusBitrate)) != OPUS_OK ||
        opus_encoder_ctl(
            encoder_, OPUS_SET_EXPERT_FRAME_DURATION(OPUS_FRAMESIZE_20_MS)) !=
            OPUS_OK) {
        error = "Opus encoder configuration failed";
        opus_encoder_destroy(encoder_);
        encoder_ = nullptr;
        return false;
    }
    return true;
}

bool OpusFrameEncoder::encodeFrame(std::span<const int16_t> pcm,
                                   std::vector<uint8_t> &out,
                                   std::string &error) {
    if (!encoder_) {
        error = "Opus encoder is not initialized";
        return false;
    }
    if (pcm.size() != kOpusFrameSamples) {
        error = "Opus frame must contain exactly 320 samples (20 ms)";
        return false;
    }
    out.resize(kMaxOpusPacketBytes);
    const opus_int32 n =
        opus_encode(encoder_, pcm.data(), static_cast<int>(kOpusFrameSamples),
                    out.data(), static_cast<opus_int32>(out.size()));
    if (n < 0) {
        out.clear();
        error = "Opus encoding failed: " + std::to_string(n);
        return false;
    }
    out.resize(static_cast<std::size_t>(n));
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
