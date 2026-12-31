#include "asr/crypto_utils.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <stdexcept>

#include "common/fd.h"

namespace fcitx::dictation::crypto {

namespace {

template <std::size_t N>
std::array<uint8_t, N> digestImpl(std::span<const uint8_t> data,
                                  const EVP_MD *md, const char *name) {
    std::array<uint8_t, N> out{};
    unsigned int len = 0;
    if (EVP_Digest(data.data(), data.size(), out.data(), &len, md, nullptr) !=
            1 ||
        len != N) {
        throw std::runtime_error(std::string("OpenSSL ") + name + " failed");
    }
    return out;
}

template <std::size_t N>
std::array<uint8_t, N> hmacImpl(std::span<const uint8_t> key,
                                std::span<const uint8_t> data,
                                const EVP_MD *md, const char *name) {
    std::array<uint8_t, N> out{};
    unsigned int len = 0;
    if (!HMAC(md, key.data(), static_cast<int>(key.size()), data.data(),
              data.size(), out.data(), &len) ||
        len != N) {
        throw std::runtime_error(std::string("OpenSSL HMAC-") + name +
                                 " failed");
    }
    return out;
}

std::vector<uint8_t> aesEncryptImpl(const EVP_CIPHER *cipher,
                                    const uint8_t *key, const uint8_t *iv,
                                    std::span<const uint8_t> plain) {
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) {
        throw std::runtime_error("EVP_CIPHER_CTX_new failed");
    }
    auto guard = makeScopeExit([ctx]() { EVP_CIPHER_CTX_free(ctx); });

    if (EVP_EncryptInit_ex(ctx, cipher, nullptr, key, iv) != 1) {
        throw std::runtime_error("EVP_EncryptInit_ex failed");
    }

    std::vector<uint8_t> out(plain.size() + 16);
    int n1 = 0;
    int n2 = 0;
    if (EVP_EncryptUpdate(ctx, out.data(), &n1, plain.data(),
                          static_cast<int>(plain.size())) != 1 ||
        EVP_EncryptFinal_ex(ctx, out.data() + n1, &n2) != 1) {
        throw std::runtime_error("AES encryption failed");
    }
    out.resize(static_cast<std::size_t>(n1 + n2));
    return out;
}

std::vector<uint8_t> deflateImpl(std::span<const uint8_t> input, int level,
                                 int windowBits, bool zeroGzipMtime) {
    z_stream zs{};
    if (deflateInit2(&zs, level, Z_DEFLATED, windowBits, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK) {
        throw std::runtime_error("zlib deflateInit2 failed");
    }
    auto guard = makeScopeExit([&zs]() { deflateEnd(&zs); });

    gz_header hdr{};
    if (zeroGzipMtime) {
        hdr.time = 0;
        if (deflateSetHeader(&zs, &hdr) != Z_OK) {
            throw std::runtime_error("zlib deflateSetHeader failed");
        }
    }

    zs.next_in =
        const_cast<Bytef *>(reinterpret_cast<const Bytef *>(input.data()));
    zs.avail_in = static_cast<uInt>(input.size());

    std::vector<uint8_t> out;
    std::array<uint8_t, 4096> chunk{};
    int rc = Z_OK;
    do {
        zs.next_out = chunk.data();
        zs.avail_out = static_cast<uInt>(chunk.size());
        rc = deflate(&zs, Z_FINISH);
        if (rc != Z_OK && rc != Z_STREAM_END) {
            throw std::runtime_error("zlib deflate failed");
        }
        out.insert(out.end(), chunk.data(),
                   chunk.data() + (chunk.size() - zs.avail_out));
    } while (rc != Z_STREAM_END);
    return out;
}

bool isUnreservedRfc3986(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
           c == '~';
}

} // namespace

int64_t currentEpochMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string formatHttpGmtDate(int64_t epochSec) {
    static constexpr const char *kDays[] = {"Sun", "Mon", "Tue", "Wed",
                                            "Thu", "Fri", "Sat"};
    static constexpr const char *kMonths[] = {"Jan", "Feb", "Mar", "Apr",
                                              "May", "Jun", "Jul", "Aug",
                                              "Sep", "Oct", "Nov", "Dec"};
    const std::time_t t = static_cast<std::time_t>(epochSec);
    std::tm utc{};
    gmtime_r(&t, &utc);

    char buf[40];
    std::snprintf(buf, sizeof(buf), "%s, %02d %s %04d %02d:%02d:%02d GMT",
                  kDays[utc.tm_wday], utc.tm_mday, kMonths[utc.tm_mon],
                  utc.tm_year + 1900, utc.tm_hour, utc.tm_min, utc.tm_sec);
    return std::string(buf);
}

std::string currentHttpGmtDate() {
    const auto sec = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    return formatHttpGmtDate(sec);
}

void randomBytes(std::span<uint8_t> out) {
    if (!out.empty() &&
        RAND_bytes(out.data(), static_cast<int>(out.size())) != 1) {
        throw std::runtime_error("OpenSSL RAND_bytes failed");
    }
}

std::string generateUuidV4() {
    std::array<uint8_t, 16> b{};
    randomBytes(b);
    b[6] = static_cast<uint8_t>((b[6] & 0x0F) | 0x40);
    b[8] = static_cast<uint8_t>((b[8] & 0x3F) | 0x80);
    char out[37];
    std::snprintf(
        out, sizeof(out),
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10],
        b[11], b[12], b[13], b[14], b[15]);
    return std::string(out);
}

std::string generateUuidV4Compact(bool uppercase) {
    std::array<uint8_t, 16> b{};
    randomBytes(b);
    b[6] = static_cast<uint8_t>((b[6] & 0x0F) | 0x40);
    b[8] = static_cast<uint8_t>((b[8] & 0x3F) | 0x80);
    return hexEncode(b, uppercase);
}

std::string generateRandomHex(std::size_t numBytes, bool uppercase) {
    std::vector<uint8_t> buf(numBytes);
    randomBytes(buf);
    return hexEncode(buf, uppercase);
}

std::string generateRandomLowerAscii(std::size_t length) {
    std::string out;
    out.reserve(length);
    constexpr unsigned char kLimit = 234; // largest multiple of 26 <= 255
    while (out.size() < length) {
        std::array<uint8_t, 32> buf{};
        randomBytes(buf);
        for (uint8_t b : buf) {
            if (b < kLimit) {
                out.push_back(static_cast<char>('a' + (b % 26)));
                if (out.size() == length) {
                    break;
                }
            }
        }
    }
    return out;
}

std::string hexEncode(std::span<const uint8_t> data, bool uppercase) {
    const char *digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (uint8_t b : data) {
        out.push_back(digits[(b >> 4) & 0x0F]);
        out.push_back(digits[b & 0x0F]);
    }
    return out;
}

std::string base64Encode(std::span<const uint8_t> data) {
    if (data.empty()) {
        return {};
    }
    std::string out(((data.size() + 2) / 3) * 4, '\0');
    const int n = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out.data()),
                                  data.data(), static_cast<int>(data.size()));
    if (n < 0) {
        throw std::runtime_error("EVP_EncodeBlock failed");
    }
    out.resize(static_cast<std::size_t>(n));
    return out;
}

std::string urlEncodeRfc3986(std::string_view input) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(input.size() + 8);
    for (char ch : input) {
        const auto b = static_cast<unsigned char>(ch);
        if (isUnreservedRfc3986(b)) {
            out.push_back(ch);
        } else {
            out.push_back('%');
            out.push_back(kHex[(b >> 4) & 0x0F]);
            out.push_back(kHex[b & 0x0F]);
        }
    }
    return out;
}

std::array<uint8_t, 16> md5(std::span<const uint8_t> data) {
    return digestImpl<16>(data, EVP_md5(), "MD5");
}

std::array<uint8_t, 32> sha256(std::span<const uint8_t> data) {
    return digestImpl<32>(data, EVP_sha256(), "SHA-256");
}

std::array<uint8_t, 64> sha512(std::span<const uint8_t> data) {
    return digestImpl<64>(data, EVP_sha512(), "SHA-512");
}

std::array<uint8_t, 20> hmacSha1(std::span<const uint8_t> key,
                                 std::span<const uint8_t> data) {
    return hmacImpl<20>(key, data, EVP_sha1(), "SHA-1");
}

std::array<uint8_t, 32> hmacSha256(std::span<const uint8_t> key,
                                   std::span<const uint8_t> data) {
    return hmacImpl<32>(key, data, EVP_sha256(), "SHA-256");
}

std::vector<uint8_t> aes128CbcEncrypt(std::span<const uint8_t, 16> key,
                                      std::span<const uint8_t, 16> iv,
                                      std::span<const uint8_t> plain) {
    return aesEncryptImpl(EVP_aes_128_cbc(), key.data(), iv.data(), plain);
}

std::vector<uint8_t> aes256CbcEncrypt(std::span<const uint8_t, 32> key,
                                      std::span<const uint8_t, 16> iv,
                                      std::span<const uint8_t> plain) {
    return aesEncryptImpl(EVP_aes_256_cbc(), key.data(), iv.data(), plain);
}

std::vector<uint8_t> aes256EcbEncrypt(std::span<const uint8_t, 32> key,
                                      std::span<const uint8_t> plain) {
    return aesEncryptImpl(EVP_aes_256_ecb(), key.data(), nullptr, plain);
}

bool aes256EcbDecrypt(std::span<const uint8_t, 32> key,
                      std::span<const uint8_t> cipher,
                      std::vector<uint8_t> &out, std::string &error) {
    out.clear();
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) {
        error = "EVP_CIPHER_CTX_new failed";
        return false;
    }
    auto guard = makeScopeExit([ctx]() { EVP_CIPHER_CTX_free(ctx); });

    if (EVP_DecryptInit_ex(ctx, EVP_aes_256_ecb(), nullptr, key.data(),
                           nullptr) != 1) {
        error = "EVP_DecryptInit_ex failed";
        return false;
    }

    out.resize(cipher.size() + 16);
    int n1 = 0;
    int n2 = 0;
    if (EVP_DecryptUpdate(ctx, out.data(), &n1, cipher.data(),
                          static_cast<int>(cipher.size())) != 1 ||
        EVP_DecryptFinal_ex(ctx, out.data() + n1, &n2) != 1) {
        out.clear();
        error = "AES-256-ECB decryption failed";
        return false;
    }
    out.resize(static_cast<std::size_t>(n1 + n2));
    return true;
}

bool rsaOaepSha256Encrypt(std::span<const uint8_t> derSpki,
                          std::span<const uint8_t> plain,
                          std::vector<uint8_t> &out, std::string &error) {
    out.clear();
    const unsigned char *p = derSpki.data();
    EVP_PKEY *pkey = d2i_PUBKEY(nullptr, &p, static_cast<long>(derSpki.size()));
    if (!pkey) {
        error = "Failed to parse DER SubjectPublicKeyInfo";
        return false;
    }
    auto pkeyGuard = makeScopeExit([pkey]() { EVP_PKEY_free(pkey); });

    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new(pkey, nullptr);
    if (!ctx) {
        error = "EVP_PKEY_CTX_new failed";
        return false;
    }
    auto ctxGuard = makeScopeExit([ctx]() { EVP_PKEY_CTX_free(ctx); });

    if (EVP_PKEY_encrypt_init(ctx) <= 0 ||
        EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_OAEP_PADDING) <= 0 ||
        EVP_PKEY_CTX_set_rsa_oaep_md(ctx, EVP_sha256()) <= 0 ||
        EVP_PKEY_CTX_set_rsa_mgf1_md(ctx, EVP_sha256()) <= 0) {
        error = "Failed to configure RSA-OAEP-SHA256";
        return false;
    }

    std::size_t outLen = 0;
    if (EVP_PKEY_encrypt(ctx, nullptr, &outLen, plain.data(), plain.size()) <=
        0) {
        error = "RSA-OAEP-SHA256 size query failed";
        return false;
    }
    out.resize(outLen);
    if (EVP_PKEY_encrypt(ctx, out.data(), &outLen, plain.data(),
                         plain.size()) <= 0) {
        out.clear();
        error = "RSA-OAEP-SHA256 encryption failed";
        return false;
    }
    out.resize(outLen);
    return true;
}

std::vector<uint8_t> gzipCompress(std::span<const uint8_t> input) {
    return deflateImpl(input, Z_DEFAULT_COMPRESSION, 15 + 16, true);
}

std::vector<uint8_t> rawDeflateCompress(std::span<const uint8_t> input,
                                        int level) {
    return deflateImpl(input, level, -15, false);
}

uint32_t crc32Checksum(std::span<const uint8_t> input) {
    uLong crc = ::crc32(0L, Z_NULL, 0);
    if (!input.empty()) {
        crc = ::crc32(crc, input.data(), static_cast<uInt>(input.size()));
    }
    return static_cast<uint32_t>(crc);
}

} // namespace fcitx::dictation::crypto
