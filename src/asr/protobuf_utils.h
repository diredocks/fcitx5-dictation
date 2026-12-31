#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace fcitx::dictation::pb {

void appendVarint(std::vector<uint8_t> &out, uint64_t value);
bool decodeVarint(std::span<const uint8_t> data, std::size_t &index,
                  uint64_t &value);

/// Minimal unconditional protobuf wire encoder matching voicekey's PBuf.
class Writer {
public:
    Writer &varint(uint32_t field, uint64_t value);
    Writer &bytes(uint32_t field, std::span<const uint8_t> value);
    Writer &str(uint32_t field, std::string_view value);
    Writer &msg(uint32_t field, const Writer &sub);
    /// Encodes a sub-message {1: k, 2: v}.
    Writer &kv(uint32_t field, std::string_view k, std::string_view v);

    const std::vector<uint8_t> &data() const noexcept { return buf_; }
    std::vector<uint8_t> take() && noexcept { return std::move(buf_); }

private:
    std::vector<uint8_t> buf_;
};

struct Field {
    enum class WireType { Varint, Bytes, Fixed };

    uint32_t number = 0;
    WireType wire = WireType::Varint;
    uint64_t varintVal = 0;
    std::vector<uint8_t> bytesVal;
};

class Message {
public:
    static bool parse(std::span<const uint8_t> data, Message &out,
                      std::string &error);

    std::optional<uint64_t> varint(uint32_t field) const;
    std::optional<std::span<const uint8_t>> bytes(uint32_t field) const;
    std::optional<std::string> str(uint32_t field) const;
    const std::vector<Field> &fields() const noexcept { return fields_; }

private:
    std::vector<Field> fields_;
};

} // namespace fcitx::dictation::pb
