#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <zlib.h>

namespace fcitx::dictation::crypto {

inline std::span<const uint8_t> asBytes(std::string_view text) noexcept {
    return {reinterpret_cast<const uint8_t *>(text.data()), text.size()};
}

// Time
int64_t currentEpochMs();
std::string formatHttpGmtDate(int64_t epochSec);
std::string currentHttpGmtDate();

// Random & IDs
void randomBytes(std::span<uint8_t> out);
std::string generateUuidV4();
std::string generateUuidV4Compact(bool uppercase = false);
std::string generateRandomHex(std::size_t numBytes, bool uppercase = false);
std::string generateRandomLowerAscii(std::size_t length);

// Encodings
std::string toUpperAscii(std::string_view input);
std::string hexEncode(std::span<const uint8_t> data, bool uppercase = false);
std::string base64Encode(std::span<const uint8_t> data);
std::string urlEncodeRfc3986(std::string_view input);

// Hash & HMAC
std::array<uint8_t, 16> md5(std::span<const uint8_t> data);
std::array<uint8_t, 32> sha256(std::span<const uint8_t> data);
std::array<uint8_t, 64> sha512(std::span<const uint8_t> data);
std::array<uint8_t, 20> hmacSha1(std::span<const uint8_t> key,
                                 std::span<const uint8_t> data);
std::array<uint8_t, 32> hmacSha256(std::span<const uint8_t> key,
                                   std::span<const uint8_t> data);

// AES (PKCS7 padding)
std::vector<uint8_t> aes128CbcEncrypt(std::span<const uint8_t, 16> key,
                                      std::span<const uint8_t, 16> iv,
                                      std::span<const uint8_t> plain);
std::vector<uint8_t> aes256CbcEncrypt(std::span<const uint8_t, 32> key,
                                      std::span<const uint8_t, 16> iv,
                                      std::span<const uint8_t> plain);
std::vector<uint8_t> aes256EcbEncrypt(std::span<const uint8_t, 32> key,
                                      std::span<const uint8_t> plain);
bool aes256EcbDecrypt(std::span<const uint8_t, 32> key,
                      std::span<const uint8_t> cipher,
                      std::vector<uint8_t> &out, std::string &error);

// RSA-OAEP with SHA-256 for both OAEP digest and MGF1
bool rsaOaepSha256Encrypt(std::span<const uint8_t> derSpki,
                          std::span<const uint8_t> plain,
                          std::vector<uint8_t> &out, std::string &error);

// Compression & checksum
std::vector<uint8_t> gzipCompress(std::span<const uint8_t> input);
std::vector<uint8_t> rawDeflateCompress(std::span<const uint8_t> input,
                                        int level = Z_BEST_COMPRESSION);
uint32_t crc32Checksum(std::span<const uint8_t> input);

} // namespace fcitx::dictation::crypto
