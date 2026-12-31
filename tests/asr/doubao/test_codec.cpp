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

#include "asr/crypto_utils.h"
#include "asr/doubao/doubao_test_helpers.h"
#include "asr/doubao/protocol.h"
#include "asr/opus_encoder.h"
#include "asr/protobuf_utils.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::doubao;
using namespace fcitx::dictation::test;

TEST_CASE("gzipCompress and ttEncrypt round-trip payload cleanly",
          "[asr][doubao][codec]") {
    const std::string sample = R"({"hello":"doubao","num":42})";
    const auto gz = crypto::gzipCompress(crypto::asBytes(sample));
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
        pb::appendVarint(buf, val);
        std::size_t idx = 0;
        uint64_t decoded = 0;
        REQUIRE(pb::decodeVarint(buf, idx, decoded));
        CHECK(decoded == val);
        CHECK(idx == buf.size());
    }

    // Truncated varint must fail
    std::vector<uint8_t> badVarint = {0x80, 0x80};
    std::size_t idx = 0;
    uint64_t decoded = 0;
    CHECK_FALSE(pb::decodeVarint(badVarint, idx, decoded));

    WsRequest req;
    req.token = "tok-1";
    req.appkey = std::string(kAppKey);
    req.namespace_name = std::string(kNamespace);
    req.version = "v2";
    req.event = "TaskRequest";
    req.payload = R"({"extra":{}})";
    req.task_id = "ime_win_task-abc";
    req.audio = {0x01, 0x02, 0x03};
    req.seq_id = 7;
    req.session_id = "sess-1";

    const auto wire = serializeWsRequest(req);
    const auto fields = parseRawFields(wire);
    CHECK(fieldAsStr(fields, 1) == "tok-1");
    CHECK(fieldAsStr(fields, 2) == kAppKey);
    CHECK(fieldAsStr(fields, 3) == kNamespace);
    CHECK(fieldAsStr(fields, 4) == "v2");
    CHECK(fieldAsStr(fields, 5) == "TaskRequest");
    CHECK(fieldAsStr(fields, 6) == R"({"extra":{}})");
    CHECK(fields.at(7).bytesVal == std::vector<uint8_t>({0x01, 0x02, 0x03}));
    CHECK(fieldAsStr(fields, 8) == "ime_win_task-abc");
    CHECK(fields.at(9).intVal == 7);
    CHECK(fieldAsStr(fields, 10) == "sess-1");

    // Exact StartTask hex vector from protocol analysis report section 5.3
    WsRequest startReq;
    startReq.appkey = std::string(kAppKey);
    startReq.namespace_name = std::string(kNamespace);
    startReq.event = "StartTask";
    startReq.task_id = "0123456789abcdef0123456789abcdef";
    const auto startWire = serializeWsRequest(startReq);
    std::string hex;
    static constexpr char kHex[] = "0123456789abcdef";
    for (uint8_t b : startWire) {
        hex.push_back(kHex[(b >> 4) & 0x0F]);
        hex.push_back(kHex[b & 0x0F]);
    }
    CHECK(hex ==
          "120a4f726e714b76535372731a034153522a0953746172745461736b4220"
          "3031323334353637383961626364656630313233343536373839616263646566");

    // Response with all 10 fields, unknown wire types (fixed64, fixed32), and
    // repeated field (last-wins).
    const std::vector<uint8_t> respData = {0xDE, 0xAD, 0xBE, 0xEF};
    auto resWire = buildWsResponse("t-1", "OldEvent", kStatusOk, "OK", "{}", 3,
                                   "msg-1", "ASR", respData, "sess-9");
    pb::appendVarint(resWire, (11ULL << 3) | 1);
    resWire.insert(resWire.end(), 8, 0xAA); // unknown fixed64
    pb::appendVarint(resWire, (12ULL << 3) | 5);
    resWire.insert(resWire.end(), 4, 0xBB); // unknown fixed32
    auto repeatEvent = buildWsResponse("", "SessionFinished");
    resWire.insert(resWire.end(), repeatEvent.begin(), repeatEvent.end());

    WsResponse resp;
    std::string err;
    REQUIRE(parseWsResponse(resWire, resp, err));
    CHECK(resp.task_id == "t-1");
    CHECK(resp.message_id == "msg-1");
    CHECK(resp.namespace_name == "ASR");
    CHECK(resp.event == "SessionFinished");
    CHECK(resp.status_code == kStatusOk);
    CHECK(resp.status_text == "OK");
    CHECK(resp.data == respData);
    CHECK(resp.seq_id == 3);
    CHECK(resp.session_id == "sess-9");

    // Invalid wire type 3 must fail
    std::vector<uint8_t> badWire = {(1ULL << 3) | 3};
    CHECK_FALSE(parseWsResponse(badWire, resp, err));
}

TEST_CASE("OpusFrameEncoder validates frame size and encodes 20ms sine",
          "[asr][doubao][codec]") {
    OpusFrameEncoder enc;
    std::string err;
    REQUIRE(enc.init(err));

    std::vector<int16_t> badFrame(160, 0);
    std::vector<uint8_t> packet;
    CHECK_FALSE(enc.encodeFrame(badFrame, packet, err));

    std::array<int16_t, kOpusFrameSamples> sine{};
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = static_cast<int16_t>(
            12000.0 * std::sin(2.0 * 3.14159265358979 * i / 16.0));
    }
    REQUIRE(enc.encodeFrame(sine, packet, err));
    CHECK_FALSE(packet.empty());
}

TEST_CASE("TranscriptState tracks cumulative results without concatenation",
          "[asr][doubao][codec]") {
    TranscriptState st;
    CHECK(st.applyPayload("not json") == std::nullopt);
    CHECK(st.applyPayload(R"({"results":null})") == std::nullopt);
    CHECK(st.applyPayload(R"({"results":[{"text":"   ","is_interim":true}]})") ==
          std::nullopt);
    CHECK(st.applyPayload(
              R"({"results":[{"text":"早上","is_interim":true},{"text":"早上","is_interim":true,"stream_asr_finish":false}]})") ==
          "早上");
    CHECK(st.isInterim());
    CHECK_FALSE(st.vadFinished());
    CHECK(st.applyPayload(R"({"results":[{"text":"早上"}]})") == std::nullopt);
    // In-place revision replaces text rather than concatenating.
    CHECK(st.applyPayload(
              R"({"results":[{"text":"早上九点。","is_interim":false,"is_vad_finished":true},{"text":"早上九点。","is_interim":false,"extra":{"nonstream_result":true}}]})") ==
          "早上九点。");
    CHECK_FALSE(st.isInterim());
    CHECK(st.vadFinished());
    // Duplicate VAD final (with no seq_id) must not duplicate text.
    CHECK(st.applyPayload(
              R"({"results":[{"text":"早上九点。","is_interim":false,"is_vad_finished":true}]})") ==
          std::nullopt);
    CHECK(st.latestText() == "早上九点。");
    // Multi-utterance cumulative update replaces cleanly.
    CHECK(st.applyPayload(
              R"({"results":[{"text":"早上九点。去开会。","is_interim":false,"is_vad_finished":true}]})") ==
          "早上九点。去开会。");
}
