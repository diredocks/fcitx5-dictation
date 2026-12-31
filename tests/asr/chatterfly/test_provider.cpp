#include <atomic>
#include <chrono>
#include <mutex>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "asr/chatterfly/protocol.h"
#include "asr/opus_encoder.h"
#include "common/async_worker.h"
#include "common/fd.h"
#include "common/ring_buffer.h"
#include "support/loopback_http_server.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::chatterfly;
using namespace fcitx::dictation::test;

namespace {

std::vector<uint8_t> generateTestPubKeyDer() {
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
    REQUIRE(ctx != nullptr);
    auto guard = makeScopeExit([ctx]() { EVP_PKEY_CTX_free(ctx); });
    REQUIRE(EVP_PKEY_keygen_init(ctx) > 0);
    REQUIRE(EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048) > 0);
    EVP_PKEY *pkey = nullptr;
    REQUIRE(EVP_PKEY_keygen(ctx, &pkey) > 0);
    auto pkeyGuard = makeScopeExit([pkey]() { EVP_PKEY_free(pkey); });
    const int n = i2d_PUBKEY(pkey, nullptr);
    REQUIRE(n > 0);
    std::vector<uint8_t> der(static_cast<std::size_t>(n));
    unsigned char *p = der.data();
    REQUIRE(i2d_PUBKEY(pkey, &p) == n);
    return der;
}

} // namespace

TEST_CASE("Chatterfly config sealing and response parsing work",
          "[asr][chatterfly][codec]") {
    const std::string cfgJson =
        buildChatterflyConfigJson("zh-cmn-Hans-CN", "tok-abc");
    const auto parsed = nlohmann::json::parse(cfgJson);
    CHECK(parsed["config"].value("encoding", "") == "LINEAR16");
    CHECK(parsed["config"].value("auth_token", "") == "tok-abc");
    CHECK(parsed.value("interim_results", false));
    CHECK_FALSE(parsed.value("single_utterance", true));

    SealedConfig sealed;
    std::string err;
    REQUIRE(sealChatterflyConfig(cfgJson, kDefaultPubKeyDer, sealed, err));
    CHECK_FALSE(sealed.body.empty());
    CHECK_FALSE(sealed.sec.empty());
    CHECK_FALSE(sealed.vec.empty());

    std::string text;
    bool isFinal = false;
    REQUIRE(parseChatterflyResponse(
        R"({"results":[{"is_final":true,"alternatives":[{"transcript":"元宝识别"}]}]})",
        text, isFinal, err));
    CHECK(text == "元宝识别");
    CHECK(isFinal);

    CHECK_FALSE(parseChatterflyResponse(
        R"({"error":{"code":403,"message":"denied"}})", text, isFinal, err));
    CHECK(err.find("denied") != std::string::npos);
}

TEST_CASE("ChatterflyProvider sends headers, sealed config, PCM, and EOF",
          "[asr][chatterfly][provider]") {
    const auto testDer = generateTestPubKeyDer();
    LoopbackListener server;
    bool sawCipherType = false;
    bool sawCipherSec = false;
    bool sawCipherVec = false;
    bool sawAudioBinary = false;
    bool sawEofBrace = false;
    std::string serverErr;

    std::jthread wsThread([&]() {
        try {
            HttpRequestData req;
            UniqueFd client = acceptAndUpgradeWs(server, req, 5000);
            if (!client) {
                serverErr = "accept failed";
                return;
            }
            sawCipherType = (req.headers["x-srss-cipher-key-type"] == "1");
            sawCipherSec = !req.headers["x-srss-cipher-key-sec"].empty();
            sawCipherVec = !req.headers["x-srss-cipher-key-vec"].empty();

            while (true) {
                uint8_t opcode = 0;
                std::vector<uint8_t> payload;
                if (!recvWsFrame(client.get(), opcode, payload)) {
                    break;
                }
                if (opcode == 0x8) {
                    break;
                }
                if (opcode == 0x2) {
                    sawAudioBinary = true;
                    sendWsTextFrame(
                        client.get(),
                        R"({"results":[{"is_final":false,"alternatives":[{"transcript":"元宝"}]}]})");
                } else if (opcode == 0x1) {
                    const std::string s(payload.begin(), payload.end());
                    if (s == "{}") {
                        sawEofBrace = true;
                        sendWsTextFrame(
                            client.get(),
                            R"({"results":[{"is_final":true,"alternatives":[{"transcript":"元宝完成。"}]}]})");
                        break;
                    }
                }
            }
        } catch (const std::exception &e) {
            serverErr = e.what();
        }
    });

    ThreadReaper reaper;
    ChatterflyConfig cfg;
    cfg.wsEndpoint = "ws://127.0.0.1:" + std::to_string(server.port()) +
                     "/srss/v1/speech/streaming_recognize";
    cfg.pubKeyDer = testDer;
    cfg.noProxy = "127.0.0.1,localhost";

    auto provider = createChatterflyProvider(reaper, cfg);
    auto audioBuf = std::make_shared<PcmRingBuffer>();
    std::vector<int16_t> samples(kOpusFrameSamples * 2, 200);
    audioBuf->write(samples);
    audioBuf->markEof();

    std::atomic<bool> done{false};
    std::string finalText;
    std::mutex mu;
    AsrSessionParams params;
    params.session_id = 6;
    provider->start(params, audioBuf, [&](AsrEvent ev) {
        std::scoped_lock lock(mu);
        if (ev.kind == AsrEventKind::Final) {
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
    CHECK(sawCipherType);
    CHECK(sawCipherSec);
    CHECK(sawCipherVec);
    CHECK(sawAudioBinary);
    CHECK(sawEofBrace);
    REQUIRE(done.load());
    std::scoped_lock lock(mu);
    CHECK(finalText == "元宝完成。");
}
