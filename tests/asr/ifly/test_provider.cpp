#include <atomic>
#include <chrono>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "asr/ifly/protocol.h"
#include "asr/opus_encoder.h"
#include "common/async_worker.h"
#include "common/ring_buffer.h"
#include "support/loopback_http_server.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::ifly;
using namespace fcitx::dictation::test;

TEST_CASE("iFlytek auth URL and WPGS range replacement work",
          "[asr][ifly][codec]") {
    const std::string url = buildIflyAuthUrl(
        "wss", "100ime-iat-api.xfyun.cn", "/v2/iat",
        "Thu, 01 Jan 1970 00:00:00 GMT");
    CHECK(url.find("authorization=") != std::string::npos);
    CHECK(url.find("date=Thu%2C%2001%20Jan%201970%2000%3A00%3A00%20GMT") !=
          std::string::npos);

    IflyTranscriptState st;
    std::string text, err;
    bool changed = false, isFinal = false;
    REQUIRE(st.applyJson(
        R"({"code":0,"data":{"status":1,"result":{"sn":1,"ws":[{"cw":[{"w":"你好"}]}]}}})",
        text, changed, isFinal, err));
    CHECK(changed);
    CHECK(text == "你好");
    CHECK_FALSE(isFinal);

    REQUIRE(st.applyJson(
        R"({"code":0,"data":{"status":1,"result":{"sn":2,"ws":[{"cw":[{"w":"世间"}]}]}}})",
        text, changed, isFinal, err));
    CHECK(text == "你好世间");

    // Replace sn [2,2] with "世界"
    REQUIRE(st.applyJson(
        R"({"code":0,"data":{"status":2,"result":{"sn":3,"pgs":"rpl","rg":[2,2],"ws":[{"cw":[{"w":"世界"}]}]}}})",
        text, changed, isFinal, err));
    CHECK(changed);
    CHECK(text == "你好世界");
    CHECK(isFinal);

    CHECK_FALSE(st.applyJson(R"({"code":10105,"message":"illegal access"})",
                             text, changed, isFinal, err));
    CHECK(err == "illegal access");
}

TEST_CASE("IflytekImeProvider streams text frames and emits Final",
          "[asr][ifly][provider]") {
    LoopbackListener server;
    bool sawCommon = false;
    bool sawStatus2 = false;
    std::string serverErr;

    std::jthread wsThread([&]() {
        try {
            HttpRequestData req;
            UniqueFd client = acceptAndUpgradeWs(server, req, 5000);
            if (!client) {
                serverErr = "accept failed";
                return;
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
                if (opcode != 0x1) {
                    continue;
                }
                const auto j = nlohmann::json::parse(
                    std::string(payload.begin(), payload.end()));
                if (j.contains("common")) {
                    sawCommon = true;
                }
                const int st = j["data"].value("status", -1);
                if (st == 0) {
                    sendWsTextFrame(
                        client.get(),
                        R"({"code":0,"data":{"status":1,"result":{"sn":1,"ws":[{"cw":[{"w":"讯飞"}]}]}}})");
                } else if (st == 2) {
                    sawStatus2 = true;
                    sendWsTextFrame(
                        client.get(),
                        R"({"code":0,"data":{"status":2,"result":{"sn":2,"ws":[{"cw":[{"w":"完成"}]}]}}})");
                    break;
                }
            }
        } catch (const std::exception &e) {
            serverErr = e.what();
        }
    });

    ThreadReaper reaper;
    IflytekImeConfig cfg;
    cfg.wsScheme = "ws";
    cfg.host = "127.0.0.1:" + std::to_string(server.port());
    cfg.path = "/v2/iat";
    cfg.leadSilenceFrames = 0;
    cfg.noProxy = "127.0.0.1,localhost";

    auto provider = createIflytekImeProvider(reaper, cfg);
    auto audioBuf = std::make_shared<PcmRingBuffer>();
    std::vector<int16_t> samples(kOpusFrameSamples * 3, 200);
    audioBuf->write(samples);
    audioBuf->markEof();

    std::atomic<bool> done{false};
    std::string finalText;
    std::mutex mu;
    AsrSessionParams params;
    params.session_id = 5;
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
    CHECK(sawCommon);
    CHECK(sawStatus2);
    REQUIRE(done.load());
    std::scoped_lock lock(mu);
    CHECK(finalText == "讯飞完成");
}
