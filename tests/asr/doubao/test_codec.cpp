#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "asr/doubao/doubao_test_helpers.h"
#include "asr/doubao/protocol.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::doubao;
using namespace fcitx::dictation::test;

TEST_CASE("gzipCompress and ttEncrypt round-trip payload cleanly",
          "[asr][doubao][codec]") {
    const std::string sample = R"({"hello":"doubao","num":42})";
    const auto gz = gzipCompress(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t *>(sample.data()), sample.size()));
    REQUIRE(gz.size() > 10);
    CHECK(gz[0] == 0x1F);
    CHECK(gz[1] == 0x8B);
    // mtime bytes [4..7] must be 0
    CHECK(gz[4] == 0);
    CHECK(gz[5] == 0);
    CHECK(gz[6] == 0);
    CHECK(gz[7] == 0);

    const auto inflated = gzipDecompress(gz);
    CHECK(std::string(inflated.begin(), inflated.end()) == sample);

    std::array<uint8_t, 32> salt{};
    for (std::size_t i = 0; i < salt.size(); ++i) {
        salt[i] = static_cast<uint8_t>(i);
    }
    const auto enc = encodeTtEncrypt(gz, salt);
    REQUIRE(enc.size() > 38);
    CHECK(std::equal(salt.begin(), salt.end(), enc.begin() + 6));
    const auto recovered = decodeTtEncrypt(enc);
    CHECK(recovered == gz);
}

TEST_CASE("Doubao protobuf varint, request, and response codecs work",
          "[asr][doubao][codec]") {
    for (uint64_t val : {0ULL, 1ULL, 127ULL, 128ULL, 300ULL, 16384ULL,
                         1000000ULL, 9876543210ULL}) {
        CAPTURE(val);
        std::vector<uint8_t> buf;
        appendVarint(buf, val);
        std::size_t idx = 0;
        uint64_t decoded = 0;
        REQUIRE(decodeVarint(buf, idx, decoded));
        CHECK(decoded == val);
        CHECK(idx == buf.size());
    }

    // Truncated varint must fail
    std::vector<uint8_t> badVarint = {0x80, 0x80};
    std::size_t idx = 0;
    uint64_t decoded = 0;
    CHECK_FALSE(decodeVarint(badVarint, idx, decoded));

    WsRequest req;
    req.appkey = std::string(kAppKey);
    req.namespace_name = std::string(kNamespace);
    req.event = "TaskRequest";
    req.payload = R"({"extra":{}})";
    req.task_id = "task-abc";
    req.audio = {0x01, 0x02, 0x03};
    req.seq_id = 7;

    const auto wire = serializeWsRequest(req);
    const auto fields = parseRawFields(wire);
    CHECK(fieldAsStr(fields, 2) == kAppKey);
    CHECK(fieldAsStr(fields, 3) == kNamespace);
    CHECK(fieldAsStr(fields, 5) == "TaskRequest");
    CHECK(fieldAsStr(fields, 6) == R"({"extra":{}})");
    CHECK(fields.at(7).bytesVal == std::vector<uint8_t>({0x01, 0x02, 0x03}));
    CHECK(fieldAsStr(fields, 8) == "task-abc");
    CHECK(fields.at(9).intVal == 7);

    // Response with unknown wire types (fixed64, fixed32) and repeated field (last-wins).
    auto resWire = buildWsResponse("t-1", "OldEvent", 200, "OK", "{}", 3);
    appendVarint(resWire, (10ULL << 3) | 1);
    resWire.insert(resWire.end(), 8, 0xAA); // unknown fixed64
    appendVarint(resWire, (11ULL << 3) | 5);
    resWire.insert(resWire.end(), 4, 0xBB); // unknown fixed32
    auto repeatEvent = buildWsResponse("", "SessionFinished");
    resWire.insert(resWire.end(), repeatEvent.begin(), repeatEvent.end());

    WsResponse resp;
    std::string err;
    REQUIRE(parseWsResponse(resWire, resp, err));
    CHECK(resp.task_id == "t-1");
    CHECK(resp.event == "SessionFinished");
    CHECK(resp.status_code == 200);
    CHECK(resp.status_text == "OK");
    CHECK(resp.seq_id == 3);

    // Invalid wire type 3 must fail
    std::vector<uint8_t> badWire = {(1ULL << 3) | 3};
    CHECK_FALSE(parseWsResponse(badWire, resp, err));
}

TEST_CASE("OpusFrameEncoder validates frame size and encodes 10ms sine",
          "[asr][doubao][codec]") {
    OpusFrameEncoder enc;
    std::string err;
    REQUIRE(enc.init(err));

    std::vector<int16_t> badFrame(100, 0);
    std::vector<uint8_t> packet;
    CHECK_FALSE(enc.encode10ms(badFrame, packet, err));

    std::array<int16_t, kOpusFrameSamples> sine{};
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = static_cast<int16_t>(
            12000.0 * std::sin(2.0 * 3.14159265358979 * i / 16.0));
    }
    REQUIRE(enc.encode10ms(sine, packet, err));
    CHECK_FALSE(packet.empty());
}

TEST_CASE("TranscriptState deduplicates interims and commits VAD segments",
          "[asr][doubao][codec]") {
    TranscriptState st;
    CHECK(st.applyPayload("not json") == std::nullopt);
    CHECK(st.applyPayload(R"({"results":[{"text":"   "}]})") == std::nullopt);
    CHECK(st.applyPayload(R"({"results":[{"text":"早上"}]})") == "早上");
    CHECK(st.applyPayload(R"({"results":[{"text":"早上"}]})") == std::nullopt);
    CHECK(st.applyPayload(
              R"({"results":[{"text":"早上九点。","is_vad_finished":true}]})",
              10) == "早上九点。");
    CHECK(st.committedText() == "早上九点。");
    // Duplicate VAD final with same seq_id must be ignored
    CHECK(st.applyPayload(
              R"({"results":[{"text":"早上九点。","is_vad_finished":true}]})",
              10) == std::nullopt);
    CHECK(st.applyPayload(R"({"results":[{"text":"去开会"}]})", 11) ==
          "早上九点。去开会");
    CHECK(st.applyPayload(
              R"({"results":[{"text":"去开会。","is_vad_finished":true}]})",
              12) == "早上九点。去开会。");
}
