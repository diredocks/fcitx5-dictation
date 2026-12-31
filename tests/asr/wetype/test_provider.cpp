#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "asr/crypto_utils.h"
#include "asr/opus_encoder.h"
#include "asr/protobuf_utils.h"
#include "asr/wetype/protocol.h"
#include "common/async_worker.h"
#include "common/ring_buffer.h"
#include "support/loopback_http_server.h"
#include "support/scoped_temp_dir.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::wetype;
using namespace fcitx::dictation::test;

namespace {

void checkOrThrow(bool cond, const char *msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

std::array<uint8_t, 32> key32(std::string_view s) {
    std::array<uint8_t, 32> k{};
    std::memcpy(k.data(), s.data(), std::min<std::size_t>(32, s.size()));
    return k;
}

std::vector<uint8_t> buildWsReply(uint64_t status,
                                  std::span<const uint8_t> body,
                                  bool compressed = false) {
    pb::Writer inner;
    inner.varint(2, status);
    if (compressed) {
        inner.kv(3, "Kb-CompressionType", "2");
    }
    inner.bytes(5, body);
    pb::Writer outer;
    outer.msg(4, inner);
    return std::move(outer).take();
}

std::string parseReqPath(std::span<const uint8_t> frame,
                         std::vector<uint8_t> &outBody) {
    outBody.clear();
    pb::Message outer;
    std::string err;
    if (!pb::Message::parse(frame, outer, err)) {
        return {};
    }
    auto httpBytes = outer.bytes(5);
    if (!httpBytes) {
        return {};
    }
    pb::Message http;
    if (!pb::Message::parse(*httpBytes, http, err)) {
        return {};
    }
    if (auto b = http.bytes(6)) {
        outBody.assign(b->begin(), b->end());
    }
    return http.str(3).value_or("");
}

} // namespace

TEST_CASE("WeType secp128r1 ECDH and Snappy round-trip",
          "[asr][wetype][codec]") {
    const auto a = secp128r1Keypair();
    const auto b = secp128r1Keypair();
    std::string sa, sb, err;
    REQUIRE(secp128r1SharedX(a.priv, b.pubHex, sa, err));
    REQUIRE(secp128r1SharedX(b.priv, a.pubHex, sb, err));
    CHECK(sa.size() == 32);
    CHECK(sa == sb);
    CHECK_FALSE(secp128r1SharedX(a.priv, "invalid", sa, err));

    const std::string text =
        "Hello WeType Snappy codec! Repeated repeated repeated repeated text.";
    const auto comp = snappyCompress(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t *>(text.data()), text.size()));
    std::vector<uint8_t> decomp;
    REQUIRE(snappyDecompress(comp, decomp, err));
    CHECK(std::string(decomp.begin(), decomp.end()) == text);

    // Backreference copy opcode (tag type 1): literal "abcd" then copy 4 from offset 4
    const std::vector<uint8_t> copySample = {8, (3 << 2), 'a', 'b', 'c', 'd',
                                             0x01, 4};
    REQUIRE(snappyDecompress(copySample, decomp, err));
    CHECK(std::string(decomp.begin(), decomp.end()) == "abcdabcd");

    // Out-of-bounds backreference must fail
    const std::vector<uint8_t> badCopy = {4, 0x01, 9};
    CHECK_FALSE(snappyDecompress(badCopy, decomp, err));

    CHECK(needsPoll(false, 0, false, ""));
    CHECK_FALSE(needsPoll(false, 0, true, ""));
    CHECK(needsPoll(true, 7, true, ""));
    CHECK_FALSE(needsPoll(true, 8, true, ""));
    CHECK_FALSE(needsPoll(true, 1, true, "polished"));
}

TEST_CASE("WeTypeProvider runs full loopback handshake, upload, and polish poll",
          "[asr][wetype][provider]") {
    ScopedTempDir tmp("fcitx5_wetype_ws");
    const auto idPath = tmp.path() / "identity.json";

    LoopbackListener server;
    std::string observedProto;
    std::vector<std::string> paths;
    std::string serverErr;

    std::jthread wsThread([&]() {
        try {
            HttpRequestData req;
            UniqueFd client = acceptAndUpgradeWs(server, req, 5000);
            if (!client) {
                serverErr = "accept failed";
                return;
            }
            observedProto = req.headers["sec-websocket-protocol"];

            const auto srvKp = secp128r1Keypair();
            std::string sessionKey;
            int voiceCalls = 0;

            while (true) {
                uint8_t opcode = 0;
                std::vector<uint8_t> payload;
                if (!recvWsFrame(client.get(), opcode, payload)) {
                    break;
                }
                if (opcode == 0x8) {
                    break;
                }
                if (opcode != 0x2) {
                    continue;
                }
                std::vector<uint8_t> reqBody;
                const std::string path = parseReqPath(payload, reqBody);
                paths.push_back(path);

                if (path == "/timestamp") {
                    sendWsBinaryFrame(client.get(), buildWsReply(200, {}));
                } else if (path == "/oauth_pubkey_v2") {
                    std::vector<uint8_t> plain;
                    std::string err;
                    checkOrThrow(crypto::aes256EcbDecrypt(key32(kBootKey),
                                                          reqBody, plain, err),
                                 "decrypt dh req failed");
                    pb::Message m;
                    checkOrThrow(pb::Message::parse(plain, m, err),
                                 "parse dh req failed");
                    const auto cliPub = m.str(1).value_or("");
                    checkOrThrow(
                        secp128r1SharedX(srvKp.priv, cliPub, sessionKey, err),
                        "server ecdh failed");
                    pb::Writer resp;
                    resp.str(2, srvKp.pubHex).str(4, "tok-123");
                    const auto enc =
                        crypto::aes256EcbEncrypt(key32(kBootKey), resp.data());
                    sendWsBinaryFrame(client.get(), buildWsReply(200, enc));
                } else if (path == "/gen_uin_v2") {
                    pb::Writer resp;
                    resp.varint(2, 987654321ULL);
                    const auto enc = crypto::aes256EcbEncrypt(key32(sessionKey),
                                                              resp.data());
                    sendWsBinaryFrame(client.get(), buildWsReply(200, enc));
                } else if (path == "/api_v2") {
                    if (paths.size() == 4) {
                        // Notify call
                        sendWsBinaryFrame(client.get(), buildWsReply(200, {}));
                    } else {
                        ++voiceCalls;
                        pb::Writer inner;
                        inner.str(4, voiceCalls == 1 ? "你好" : "你好世界");
                        inner.varint(5, voiceCalls >= 2 ? 1 : 0);
                        if (voiceCalls >= 3) {
                            inner.str(14, "你好，世界。");
                        }
                        pb::Writer top;
                        top.msg(1, inner);
                        const auto comp = snappyCompress(top.data());
                        const auto enc =
                            crypto::aes256EcbEncrypt(key32(sessionKey), comp);
                        sendWsBinaryFrame(client.get(),
                                          buildWsReply(200, enc, true));
                    }
                }
            }
        } catch (const std::exception &e) {
            serverErr = e.what();
        }
    });

    ThreadReaper reaper;
    WeTypeConfig cfg;
    cfg.wsEndpoint = "ws://127.0.0.1:" + std::to_string(server.port()) + "/";
    cfg.identityPath = idPath;
    cfg.leadSilenceFrames = 0;
    cfg.pollIntervalMs = 20;
    cfg.noProxy = "127.0.0.1,localhost";

    auto provider = createWeTypeProvider(reaper, cfg);
    auto audioBuf = std::make_shared<PcmRingBuffer>();
    std::vector<int16_t> samples(kOpusFrameSamples * 6, 300);
    audioBuf->write(samples);
    audioBuf->markEof();

    std::atomic<bool> done{false};
    std::string finalText;
    std::vector<std::string> partials;
    std::mutex mu;
    AsrSessionParams params;
    params.session_id = 1;
    provider->start(params, audioBuf, [&](AsrEvent ev) {
        std::scoped_lock lock(mu);
        if (ev.kind == AsrEventKind::Partial) {
            partials.push_back(ev.text);
        } else if (ev.kind == AsrEventKind::Final) {
            finalText = ev.text;
            done.store(true);
        } else if (ev.kind == AsrEventKind::Error) {
            done.store(true);
        }
    });

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    provider->cancel();
    wsThread.join();

    REQUIRE(serverErr.empty());
    CHECK(observedProto == "wxws_pb");
    REQUIRE(done.load());
    std::scoped_lock lock(mu);
    CHECK(finalText == "你好，世界。");
    CHECK_FALSE(partials.empty());
}
