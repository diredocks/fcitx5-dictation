#include <atomic>
#include <chrono>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "asr/opus_encoder.h"
#include "asr/protobuf_utils.h"
#include "asr/qwen/protocol.h"
#include "common/async_worker.h"
#include "common/ring_buffer.h"
#include "support/loopback_http_server.h"
#include "support/scoped_temp_dir.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::qwen;
using namespace fcitx::dictation::test;

TEST_CASE("Qwen auth and transcript extraction work as expected",
          "[asr][qwen][codec]") {
    const auto auth = buildQwenAuth("VKTEST12345678901234", "chid-1_1", "1000");
    CHECK_FALSE(auth.ut.empty());
    CHECK(auth.sign.rfind("4ea4", 0) == 0);
    CHECK(auth.sign.size() == 4 + 40);

    const std::string url =
        buildQwenWsUrl("wss://example.com/ws/v1/voice", auth);
    CHECK(url.find("chid=chid-1_1") != std::string::npos);
    CHECK(url.find("biz_id=ai_qwen_input") != std::string::npos);

    const auto sample = nlohmann::json::parse(R"({
        "data": {
            "content": {"text": "你好千问"},
            "translatedText": "hello qwen"
        }
    })");
    std::string out;
    extractQwenTranscript(sample, out);
    CHECK(out == "你好千问");
}

TEST_CASE("QwenImeProvider sends empty clt-acs-kp header and streams loopback",
          "[asr][qwen][provider]") {
    ScopedTempDir tmp("fcitx5_qwen_ws");
    const auto idPath = tmp.path() / "identity.json";

    LoopbackListener server;
    bool hasKpHeader = false;
    std::string kpValue = "unset";
    std::vector<std::string> routes;
    std::string serverErr;

    std::jthread wsThread([&]() {
        try {
            HttpRequestData req;
            UniqueFd client = acceptAndUpgradeWs(server, req, 5000);
            if (!client) {
                serverErr = "accept failed";
                return;
            }
            if (auto it = req.headers.find("clt-acs-kp");
                it != req.headers.end()) {
                hasKpHeader = true;
                kpValue = it->second;
            }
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
                pb::Message m;
                std::string err;
                if (!pb::Message::parse(payload, m, err)) {
                    continue;
                }
                const std::string route = m.str(1).value_or("");
                routes.push_back(route);
                if (route == "/voice_assistant/channel/attach") {
                    sendWsTextFrame(
                        client.get(),
                        R"({"route":"/voice_assistant/channel/attach","data":{"sessionId":"sid-1","roundId":"r-1"}})");
                } else if (route == "/voice_assistant/channel/asr/send") {
                    sendWsTextFrame(
                        client.get(),
                        R"({"data":{"sessionId":"sid-1","content":{"text":"正在识别"}}})");
                } else if (route == "/voice_assistant/channel/asr/complete") {
                    sendWsTextFrame(
                        client.get(),
                        R"({"data":{"sessionId":"sid-1","newRoundId":"r-2","content":{"text":"千问识别完成"}}})");
                    break;
                }
            }
        } catch (const std::exception &e) {
            serverErr = e.what();
        }
    });

    ThreadReaper reaper;
    QwenImeConfig cfg;
    cfg.wsEndpoint =
        "ws://127.0.0.1:" + std::to_string(server.port()) + "/ws/v1/voice";
    cfg.identityPath = idPath;
    cfg.leadSilenceFrames = 0;
    cfg.noProxy = "127.0.0.1,localhost";

    auto provider = createQwenImeProvider(reaper, cfg);
    auto audioBuf = std::make_shared<PcmRingBuffer>();
    std::vector<int16_t> samples(kOpusFrameSamples * 6, 200);
    audioBuf->write(samples);
    audioBuf->markEof();

    std::atomic<bool> done{false};
    std::string finalText;
    std::mutex mu;
    AsrSessionParams params;
    params.session_id = 2;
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
    CHECK(hasKpHeader);
    CHECK(kpValue.empty());
    REQUIRE(done.load());
    std::scoped_lock lock(mu);
    CHECK(finalText == "千问识别完成");
}
