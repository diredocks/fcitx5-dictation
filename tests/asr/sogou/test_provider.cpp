#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "asr/opus_encoder.h"
#include "asr/sogou/protocol.h"
#include "common/async_worker.h"
#include "common/ring_buffer.h"
#include "support/loopback_http_server.h"
#include "support/scoped_temp_dir.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::sogou;
using namespace fcitx::dictation::test;

TEST_CASE("Sogou framing, URL builder, and response parser work",
          "[asr][sogou][codec]") {
    const std::vector<uint8_t> opus = {1, 2, 3, 4, 5};
    const auto wrapped = wrapSogouOpusFrame(opus);
    REQUIRE(wrapped.size() == 13);
    CHECK(std::string(wrapped.begin(), wrapped.begin() + 4) == "opus");
    CHECK(wrapped[4] == 5);
    CHECK(wrapped[5] == 0);

    const std::string url = buildSogouUrl("https://ltalk.speech.sogou.com/index.lt",
                                          "IMEI-1", 100, 2, 42, 200);
    CHECK(url.find("imei_no=IMEI-1") != std::string::npos);
    CHECK(url.find("sequence_no=2") != std::string::npos);
    CHECK(url.find("voice_length=42") != std::string::npos);
    CHECK(url.find("contactkey=%7C%7CIMEI-1%7C%7C") != std::string::npos);

    std::string text, err;
    REQUIRE(parseSogouResponse(
        R"({"status":0,"result":[{"vs":[{"s":"搜狗你好"}]}]})", text, err));
    CHECK(text == "搜狗你好");
    CHECK_FALSE(parseSogouResponse(R"({"status":-1,"message":"bad"})", text, err));
    CHECK(err == "bad");
}

TEST_CASE("SogouImeProvider posts sequential batches and emits Final",
          "[asr][sogou][provider]") {
    ScopedTempDir tmp("fcitx5_sogou_http");
    const auto idPath = tmp.path() / "identity.json";

    LoopbackListener server;
    std::atomic<int> reqCount{0};
    std::string serverErr;
    std::jthread httpThread([&]() {
        try {
            while (reqCount.load() < 2) {
                const int cfd = server.acceptOne(3000);
                if (cfd < 0) {
                    break;
                }
                UniqueFd client(cfd);
                HttpRequestData req;
                if (!readHttpRequest(client.get(), req)) {
                    continue;
                }
                const int idx = reqCount.fetch_add(1) + 1;
                const std::string resp =
                    idx == 1
                        ? R"({"status":0,"result":[{"vs":[{"s":"搜狗"}]}]})"
                        : R"({"status":0,"result":[{"vs":[{"s":"搜狗完成"}]}]})";
                sendHttpResponse(client.get(), 200, "OK", "application/json",
                                 resp);
            }
        } catch (const std::exception &e) {
            serverErr = e.what();
        }
    });

    ThreadReaper reaper;
    SogouImeConfig cfg;
    cfg.endpointUrl =
        "http://127.0.0.1:" + std::to_string(server.port()) + "/index.lt";
    cfg.identityPath = idPath;
    cfg.leadSilenceFrames = 0;
    cfg.noProxy = "127.0.0.1,localhost";

    auto provider = createSogouImeProvider(reaper, cfg);
    auto audioBuf = std::make_shared<PcmRingBuffer>();
    std::vector<int16_t> samples(kOpusFrameSamples * 12, 200);
    audioBuf->write(samples);
    audioBuf->markEof();

    std::atomic<bool> done{false};
    std::string finalText;
    std::mutex mu;
    AsrSessionParams params;
    params.session_id = 4;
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
    httpThread.join();

    REQUIRE(serverErr.empty());
    CHECK(reqCount.load() == 2);
    REQUIRE(done.load());
    std::scoped_lock lock(mu);
    CHECK(finalText == "搜狗完成");
}
