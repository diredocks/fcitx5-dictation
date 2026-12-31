#include <array>
#include <chrono>
#include <cstdint>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <span>
#include <string>
#include <vector>
#include <zlib.h>

#include <catch2/catch_test_macros.hpp>

#include "asr/audio_utils.h"
#include "asr/crypto_utils.h"
#include "asr/opus_encoder.h"
#include "asr/protobuf_utils.h"
#include "common/fd.h"
#include "common/ring_buffer.h"

using namespace fcitx::dictation;

namespace {

std::span<const uint8_t> asBytes(std::string_view s) {
    return std::span<const uint8_t>(
        reinterpret_cast<const uint8_t *>(s.data()), s.size());
}

std::vector<uint8_t> rawInflate(std::span<const uint8_t> input) {
    z_stream zs{};
    REQUIRE(inflateInit2(&zs, -15) == Z_OK);
    auto guard = makeScopeExit([&zs]() { inflateEnd(&zs); });
    zs.next_in =
        const_cast<Bytef *>(reinterpret_cast<const Bytef *>(input.data()));
    zs.avail_in = static_cast<uInt>(input.size());
    std::vector<uint8_t> out;
    std::array<uint8_t, 1024> chunk{};
    int rc = Z_OK;
    do {
        zs.next_out = chunk.data();
        zs.avail_out = static_cast<uInt>(chunk.size());
        rc = inflate(&zs, Z_NO_FLUSH);
        REQUIRE((rc == Z_OK || rc == Z_STREAM_END));
        out.insert(out.end(), chunk.data(),
                   chunk.data() + (chunk.size() - zs.avail_out));
    } while (rc != Z_STREAM_END);
    return out;
}

} // namespace

TEST_CASE("pb::Writer and pb::Message round-trip unconditional fields",
          "[asr][shared][pb]") {
    pb::Writer w;
    w.varint(1, 0).str(2, "").kv(3, "k", "v").bytes(4, asBytes("abc"));
    const auto wire = std::move(w).take();

    pb::Message msg;
    std::string err;
    REQUIRE(pb::Message::parse(wire, msg, err));
    REQUIRE(msg.varint(1).has_value());
    CHECK(*msg.varint(1) == 0);
    REQUIRE(msg.str(2).has_value());
    CHECK(*msg.str(2) == "");
    REQUIRE(msg.str(4).has_value());
    CHECK(*msg.str(4) == "abc");

    REQUIRE(msg.bytes(3).has_value());
    pb::Message kv;
    REQUIRE(pb::Message::parse(*msg.bytes(3), kv, err));
    CHECK(kv.str(1) == "k");
    CHECK(kv.str(2) == "v");

    // Truncated length-delimited field, invalid tag 0, and invalid wire type 3.
    const std::vector<uint8_t> truncated = {(1U << 3) | 2U, 0x05, 'a', 'b'};
    CHECK_FALSE(pb::Message::parse(truncated, msg, err));
    const std::vector<uint8_t> tagZero = {0x00, 0x01};
    CHECK_FALSE(pb::Message::parse(tagZero, msg, err));
    const std::vector<uint8_t> badWire = {(1U << 3) | 3U};
    CHECK_FALSE(pb::Message::parse(badWire, msg, err));
}

TEST_CASE("crypto helpers compute expected hashes, encodings, and dates",
          "[asr][shared][crypto]") {
    CHECK(crypto::hexEncode(crypto::md5(asBytes("abc")), false) ==
          "900150983cd24fb0d6963f7d28e17f72");
    CHECK(crypto::hexEncode(crypto::sha256(asBytes("abc")), false) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(crypto::urlEncodeRfc3986("a-b_c.d~e+/= ") == "a-b_c.d~e%2B%2F%3D%20");
    CHECK(crypto::formatHttpGmtDate(0) == "Thu, 01 Jan 1970 00:00:00 GMT");

    // Raw deflate + CRC32 round-trip
    const std::string payload = "hello baidu deflate hello baidu deflate";
    const auto defl = crypto::rawDeflateCompress(asBytes(payload));
    const auto infl = rawInflate(defl);
    CHECK(std::string(infl.begin(), infl.end()) == payload);
    CHECK(crypto::crc32Checksum(asBytes("123456789")) == 0xCBF43926U);

    // AES-256-ECB round-trip
    std::array<uint8_t, 32> key{};
    key.fill(0x42);
    const auto enc = crypto::aes256EcbEncrypt(key, asBytes("secret message"));
    std::vector<uint8_t> dec;
    std::string err;
    REQUIRE(crypto::aes256EcbDecrypt(key, enc, dec, err));
    CHECK(std::string(dec.begin(), dec.end()) == "secret message");

    // Random generators
    CHECK(crypto::generateRandomLowerAscii(24).size() == 24);
    CHECK(crypto::generateUuidV4Compact(true).size() == 32);
}

TEST_CASE("crypto::rsaOaepSha256Encrypt uses SHA-256 for both OAEP and MGF1",
          "[asr][shared][crypto]") {
    EVP_PKEY_CTX *genCtx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
    REQUIRE(genCtx != nullptr);
    auto genGuard = makeScopeExit([genCtx]() { EVP_PKEY_CTX_free(genCtx); });
    REQUIRE(EVP_PKEY_keygen_init(genCtx) > 0);
    REQUIRE(EVP_PKEY_CTX_set_rsa_keygen_bits(genCtx, 2048) > 0);
    EVP_PKEY *pkey = nullptr;
    REQUIRE(EVP_PKEY_keygen(genCtx, &pkey) > 0);
    auto pkeyGuard = makeScopeExit([pkey]() { EVP_PKEY_free(pkey); });

    const int derLen = i2d_PUBKEY(pkey, nullptr);
    REQUIRE(derLen > 0);
    std::vector<uint8_t> der(static_cast<std::size_t>(derLen));
    unsigned char *derPtr = der.data();
    REQUIRE(i2d_PUBKEY(pkey, &derPtr) == derLen);

    const std::string secret = "0123456789abcdef0123456789abcdef";
    std::vector<uint8_t> cipher;
    std::string err;
    REQUIRE(crypto::rsaOaepSha256Encrypt(der, asBytes(secret), cipher, err));

    // Decrypt explicitly requiring SHA-256 for BOTH oaep_md and mgf1_md.
    EVP_PKEY_CTX *decCtx = EVP_PKEY_CTX_new(pkey, nullptr);
    REQUIRE(decCtx != nullptr);
    auto decGuard = makeScopeExit([decCtx]() { EVP_PKEY_CTX_free(decCtx); });
    REQUIRE(EVP_PKEY_decrypt_init(decCtx) > 0);
    REQUIRE(EVP_PKEY_CTX_set_rsa_padding(decCtx, RSA_PKCS1_OAEP_PADDING) > 0);
    REQUIRE(EVP_PKEY_CTX_set_rsa_oaep_md(decCtx, EVP_sha256()) > 0);
    REQUIRE(EVP_PKEY_CTX_set_rsa_mgf1_md(decCtx, EVP_sha256()) > 0);

    std::size_t plainLen = 0;
    REQUIRE(EVP_PKEY_decrypt(decCtx, nullptr, &plainLen, cipher.data(),
                             cipher.size()) > 0);
    std::vector<uint8_t> plain(plainLen);
    REQUIRE(EVP_PKEY_decrypt(decCtx, plain.data(), &plainLen, cipher.data(),
                             cipher.size()) > 0);
    plain.resize(plainLen);
    CHECK(std::string(plain.begin(), plain.end()) == secret);
}

TEST_CASE("OpusFrameEncoder supports custom preset and final range",
          "[asr][shared][opus]") {
    OpusFrameEncoder enc;
    OpusEncoderConfig cfg;
    cfg.bitrate = 32000;
    cfg.complexity = 10;
    cfg.vbr = false;
    std::string err;
    REQUIRE(enc.init(cfg, err));

    std::array<int16_t, kOpusFrameSamples> pcm{};
    pcm.fill(100);
    std::vector<uint8_t> packet;
    uint32_t range = 0;
    REQUIRE(enc.encodeFrameWithFinalRange(pcm, packet, range, err));
    CHECK_FALSE(packet.empty());
}

TEST_CASE("PcmFrameReader emits leading silence and zero-pads trailing frame",
          "[asr][shared][audio]") {
    PcmRingBuffer buf;
    std::array<int16_t, 50> tail{};
    tail.fill(7);
    buf.write(tail);
    buf.markEof();

    PcmFrameReader reader(buf, 2);
    std::stop_source ss;
    std::array<int16_t, kOpusFrameSamples> frame{};

    REQUIRE(reader.readNext20ms(frame, ss.get_token(),
                                std::chrono::milliseconds(50)) ==
            PcmRingBuffer::ReadStatus::Ok);
    CHECK(frame[0] == 0);
    REQUIRE(reader.readNext20ms(frame, ss.get_token(),
                                std::chrono::milliseconds(50)) ==
            PcmRingBuffer::ReadStatus::Ok);
    CHECK(frame[0] == 0);
    REQUIRE(reader.readNext20ms(frame, ss.get_token(),
                                std::chrono::milliseconds(50)) ==
            PcmRingBuffer::ReadStatus::Ok);
    CHECK(frame[0] == 7);
    CHECK(frame[49] == 7);
    CHECK(frame[50] == 0);
    CHECK(frame[319] == 0);
    CHECK(reader.readNext20ms(frame, ss.get_token(),
                              std::chrono::milliseconds(50)) ==
          PcmRingBuffer::ReadStatus::Eof);
}
