#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <zlib.h>

#include "asr/doubao/protocol.h"
#include "common/fd.h"

namespace fcitx::dictation::test {

// Helpers throw std::runtime_error instead of calling Catch2 macros so they
// remain safe to invoke from background server threads.

inline void checkOrThrow(bool cond, const char *msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

inline std::array<uint8_t, 64> sha512(std::span<const uint8_t> data) {
    std::array<uint8_t, 64> digest{};
    unsigned int len = 0;
    checkOrThrow(EVP_Digest(data.data(), data.size(), digest.data(), &len,
                            EVP_sha512(), nullptr) == 1 &&
                     len == 64,
                 "EVP_sha512 failed");
    return digest;
}

inline std::vector<uint8_t> gzipDecompress(std::span<const uint8_t> input) {
    z_stream zs{};
    checkOrThrow(inflateInit2(&zs, 15 + 16) == Z_OK, "inflateInit2 failed");
    auto guard = makeScopeExit([&zs]() { inflateEnd(&zs); });

    zs.next_in =
        const_cast<Bytef *>(reinterpret_cast<const Bytef *>(input.data()));
    zs.avail_in = static_cast<uInt>(input.size());

    std::vector<uint8_t> out;
    std::array<uint8_t, 4096> chunk{};
    int rc = Z_OK;
    do {
        zs.next_out = chunk.data();
        zs.avail_out = static_cast<uInt>(chunk.size());
        rc = inflate(&zs, Z_NO_FLUSH);
        checkOrThrow(rc == Z_OK || rc == Z_STREAM_END, "zlib inflate failed");
        const std::size_t n = chunk.size() - zs.avail_out;
        out.insert(out.end(), chunk.data(), chunk.data() + n);
    } while (rc != Z_STREAM_END);
    return out;
}

inline std::vector<uint8_t> decodeTtEncrypt(std::span<const uint8_t> encrypted) {
    static constexpr std::array<uint8_t, 6> kMagic = {0x74, 0x63, 0x05,
                                                      0x10, 0x00, 0x00};
    static constexpr std::array<uint8_t, 64> kConst = {
        0x4d, 0xd4, 0xc2, 0xe6, 0xb8, 0x31, 0x62, 0x09, 0x0e, 0x52, 0xb3,
        0xc7, 0xa6, 0x73, 0x3b, 0xa4, 0x1c, 0xb2, 0x46, 0x2b, 0x82, 0x9a,
        0xb5, 0x8a, 0x19, 0x6b, 0x39, 0xdb, 0x57, 0x17, 0x75, 0x24, 0xf4,
        0x9b, 0xaf, 0x7f, 0x08, 0xe8, 0xd6, 0x8d, 0x26, 0xa7, 0x2e, 0x37,
        0xc1, 0xa9, 0x5a, 0x2f, 0x1f, 0x05, 0xa5, 0x18, 0x92, 0xae, 0xf2,
        0x94, 0x97, 0x32, 0xb6, 0x2a, 0x38, 0xaa, 0xdd, 0x58};
    checkOrThrow(encrypted.size() > 38, "ttEncrypt payload too short");
    checkOrThrow(std::equal(kMagic.begin(), kMagic.end(), encrypted.begin()),
                 "ttEncrypt magic mismatch");
    checkOrThrow((encrypted.size() - 38) % 16 == 0,
                 "ttEncrypt ciphertext must be 16-byte aligned");

    const auto salt = encrypted.subspan(6, 32);
    const auto cipher = encrypted.subspan(38);
    const auto saltHash = sha512(salt);
    std::array<uint8_t, 128> mat{};
    std::copy(saltHash.begin(), saltHash.end(), mat.begin());
    std::copy(kConst.begin(), kConst.end(), mat.begin() + 64);
    const auto derived = sha512(mat);

    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    checkOrThrow(ctx != nullptr, "EVP_CIPHER_CTX_new failed");
    auto guard = makeScopeExit([ctx]() { EVP_CIPHER_CTX_free(ctx); });

    checkOrThrow(EVP_DecryptInit_ex(ctx, EVP_aes_128_cbc(), nullptr,
                                    derived.data(), derived.data() + 16) == 1,
                 "EVP_DecryptInit_ex failed");

    std::vector<uint8_t> plain(cipher.size() + 16);
    int len1 = 0;
    int len2 = 0;
    checkOrThrow(EVP_DecryptUpdate(ctx, plain.data(), &len1, cipher.data(),
                                   static_cast<int>(cipher.size())) == 1,
                 "EVP_DecryptUpdate failed");
    checkOrThrow(EVP_DecryptFinal_ex(ctx, plain.data() + len1, &len2) == 1,
                 "EVP_DecryptFinal_ex failed");
    plain.resize(static_cast<std::size_t>(len1 + len2));
    checkOrThrow(plain.size() >= 64, "decrypted plaintext too short");

    std::vector<uint8_t> payload(plain.begin() + 64, plain.end());
    const auto checkHash = sha512(payload);
    checkOrThrow(std::equal(checkHash.begin(), checkHash.end(), plain.begin()),
                 "ttEncrypt SHA-512 integrity check failed");
    return payload;
}

inline std::vector<uint8_t> buildWsResponse(
    std::string_view taskId, std::string_view event,
    int32_t statusCode = doubao::kStatusOk, std::string_view statusText = {},
    std::string_view payload = {}, uint64_t seqId = 0,
    std::string_view messageId = {}, std::string_view namespaceName = {},
    std::span<const uint8_t> data = {}, std::string_view sessionId = {}) {
    using doubao::appendVarint;
    std::vector<uint8_t> out;
    auto pushBytes = [&out](uint32_t field, std::span<const uint8_t> b) {
        if (b.empty()) {
            return;
        }
        appendVarint(out, (static_cast<uint64_t>(field) << 3) | 2);
        appendVarint(out, b.size());
        out.insert(out.end(), b.begin(), b.end());
    };
    auto pushStr = [&pushBytes](uint32_t field, std::string_view sv) {
        if (sv.empty()) {
            return;
        }
        pushBytes(field,
                  std::span<const uint8_t>(
                      reinterpret_cast<const uint8_t *>(sv.data()), sv.size()));
    };
    auto pushInt = [&out](uint32_t field, uint64_t v) {
        if (v == 0) {
            return;
        }
        appendVarint(out, (static_cast<uint64_t>(field) << 3) | 0);
        appendVarint(out, v);
    };
    pushStr(1, taskId);
    pushStr(2, messageId);
    pushStr(3, namespaceName);
    pushStr(4, event);
    pushInt(5, static_cast<uint64_t>(static_cast<uint32_t>(statusCode)));
    pushStr(6, statusText);
    pushStr(7, payload);
    pushBytes(8, data);
    pushInt(9, seqId);
    pushStr(10, sessionId);
    return out;
}

struct ParsedProtoField {
    uint64_t intVal = 0;
    std::vector<uint8_t> bytesVal;
    bool isBytes = false;
};

inline std::map<uint32_t, ParsedProtoField>
parseRawFields(std::span<const uint8_t> d) {
    using doubao::decodeVarint;
    std::map<uint32_t, ParsedProtoField> fields;
    std::size_t idx = 0;
    while (idx < d.size()) {
        uint64_t key = 0;
        checkOrThrow(decodeVarint(d, idx, key), "bad proto key");
        const uint32_t fn = static_cast<uint32_t>(key >> 3);
        const uint64_t wt = key & 0x07;
        ParsedProtoField f;
        if (wt == 0) {
            checkOrThrow(decodeVarint(d, idx, f.intVal), "bad proto varint");
        } else if (wt == 2) {
            uint64_t len = 0;
            checkOrThrow(decodeVarint(d, idx, len) && len <= d.size() - idx,
                         "bad proto bytes");
            f.isBytes = true;
            f.bytesVal.assign(d.begin() + static_cast<std::ptrdiff_t>(idx),
                              d.begin() +
                                  static_cast<std::ptrdiff_t>(idx + len));
            idx += static_cast<std::size_t>(len);
        } else {
            throw std::runtime_error("unexpected wire type in test");
        }
        fields[fn] = std::move(f);
    }
    return fields;
}

inline std::string fieldAsStr(const std::map<uint32_t, ParsedProtoField> &fields,
                              uint32_t fn) {
    const auto it = fields.find(fn);
    if (it == fields.end() || !it->second.isBytes) {
        return {};
    }
    return std::string(it->second.bytesVal.begin(), it->second.bytesVal.end());
}

inline void writeCachedIdentity(const std::filesystem::path &path) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path);
    nlohmann::json j = {
        {"device_id", "7391846205183947"},
        {"install_id", "7391846205183948"},
        {"cdid", "cdid-1"},
        {"openudid", "0123456789abcdef0123"},
        {"clientudid", "client-1"},
        {"first_install_time", 1700000000000},
    };
    out << j.dump();
}

} // namespace fcitx::dictation::test
