#include "asr/protobuf_utils.h"

#include <iterator>
#include <protozero/basic_pbf_writer.hpp>
#include <protozero/config.hpp>
#include <protozero/exception.hpp>
#include <protozero/pbf_reader.hpp>
#include <protozero/varint.hpp>

namespace protozero {

template <>
struct buffer_customization<std::vector<uint8_t>> {
    static std::size_t size(const std::vector<uint8_t> *buffer) noexcept {
        return buffer->size();
    }

    static void append(std::vector<uint8_t> *buffer, const char *data,
                       std::size_t count) {
        if (count == 0) {
            return;
        }
        const auto *bytes = reinterpret_cast<const uint8_t *>(data);
        buffer->insert(buffer->end(), bytes, bytes + count);
    }

    static void append_zeros(std::vector<uint8_t> *buffer, std::size_t count) {
        buffer->insert(buffer->end(), count, 0);
    }

    static void resize(std::vector<uint8_t> *buffer, std::size_t size) {
        protozero_assert(size < buffer->size());
        buffer->resize(size);
    }

    static void reserve_additional(std::vector<uint8_t> *buffer,
                                   std::size_t size) {
        buffer->reserve(buffer->size() + size);
    }

    static void erase_range(std::vector<uint8_t> *buffer, std::size_t from,
                            std::size_t to) {
        protozero_assert(from <= buffer->size());
        protozero_assert(to <= buffer->size());
        protozero_assert(from <= to);
        buffer->erase(
            std::next(buffer->begin(), static_cast<std::ptrdiff_t>(from)),
            std::next(buffer->begin(), static_cast<std::ptrdiff_t>(to)));
    }

    static char *at_pos(std::vector<uint8_t> *buffer, std::size_t pos) {
        protozero_assert(pos <= buffer->size());
        return reinterpret_cast<char *>(buffer->data() + pos);
    }

    static void push_back(std::vector<uint8_t> *buffer, char ch) {
        buffer->push_back(static_cast<uint8_t>(ch));
    }
};

} // namespace protozero

namespace fcitx::dictation::pb {

namespace {

using ByteWriter = protozero::basic_pbf_writer<std::vector<uint8_t>>;

} // namespace

void appendVarint(std::vector<uint8_t> &out, uint64_t value) {
    protozero::add_varint_to_buffer(&out, value);
}

bool decodeVarint(std::span<const uint8_t> data, std::size_t &index,
                  uint64_t &value) {
    if (index >= data.size()) {
        return false;
    }
    const char *p = reinterpret_cast<const char *>(data.data() + index);
    const char *end = reinterpret_cast<const char *>(data.data() + data.size());
    try {
        const uint64_t decoded = protozero::decode_varint(&p, end);
        index = static_cast<std::size_t>(
            p - reinterpret_cast<const char *>(data.data()));
        value = decoded;
        return true;
    } catch (const protozero::exception &) {
        return false;
    }
}

Writer &Writer::varint(uint32_t field, uint64_t value) {
    ByteWriter w(buf_);
    w.add_uint64(field, value);
    return *this;
}

Writer &Writer::bytes(uint32_t field, std::span<const uint8_t> value) {
    ByteWriter w(buf_);
    w.add_bytes(field, reinterpret_cast<const char *>(value.data()),
                value.size());
    return *this;
}

Writer &Writer::str(uint32_t field, std::string_view value) {
    ByteWriter w(buf_);
    w.add_string(field, value.data(), value.size());
    return *this;
}

Writer &Writer::msg(uint32_t field, const Writer &sub) {
    ByteWriter w(buf_);
    w.add_message(field, reinterpret_cast<const char *>(sub.buf_.data()),
                  sub.buf_.size());
    return *this;
}

Writer &Writer::kv(uint32_t field, std::string_view k, std::string_view v) {
    ByteWriter w(buf_);
    ByteWriter sub(w, field);
    sub.add_string(1, k.data(), k.size());
    sub.add_string(2, v.data(), v.size());
    return *this;
}

bool Message::parse(std::span<const uint8_t> data, Message &out,
                    std::string &error) {
    out.fields_.clear();
    protozero::pbf_reader reader(
        reinterpret_cast<const char *>(data.data()), data.size());
    try {
        while (reader.next()) {
            Field f;
            f.number = reader.tag();
            switch (reader.wire_type()) {
            case protozero::pbf_wire_type::varint:
                f.wire = Field::WireType::Varint;
                f.varintVal = reader.get_uint64();
                break;
            case protozero::pbf_wire_type::fixed64:
            case protozero::pbf_wire_type::fixed32:
                f.wire = Field::WireType::Fixed;
                reader.skip();
                break;
            case protozero::pbf_wire_type::length_delimited: {
                f.wire = Field::WireType::Bytes;
                const auto view = reader.get_view();
                const auto *ptr =
                    reinterpret_cast<const uint8_t *>(view.data());
                f.bytesVal.assign(ptr, ptr + view.size());
                break;
            }
            default:
                error = "Unsupported protobuf wire type";
                out.fields_.clear();
                return false;
            }
            out.fields_.push_back(std::move(f));
        }
    } catch (const protozero::exception &e) {
        error = e.what();
        out.fields_.clear();
        return false;
    }
    return true;
}

std::optional<uint64_t> Message::varint(uint32_t field) const {
    for (const auto &f : fields_) {
        if (f.number == field && f.wire == Field::WireType::Varint) {
            return f.varintVal;
        }
    }
    return std::nullopt;
}

std::optional<std::span<const uint8_t>> Message::bytes(uint32_t field) const {
    for (const auto &f : fields_) {
        if (f.number == field && f.wire == Field::WireType::Bytes) {
            return std::span<const uint8_t>(f.bytesVal);
        }
    }
    return std::nullopt;
}

std::optional<std::string> Message::str(uint32_t field) const {
    const auto b = bytes(field);
    if (!b) {
        return std::nullopt;
    }
    return std::string(reinterpret_cast<const char *>(b->data()), b->size());
}

} // namespace fcitx::dictation::pb
