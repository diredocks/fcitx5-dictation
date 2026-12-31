#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "asr/baidu/protocol.h"
#include "asr/opus_encoder.h"
#include "common/async_worker.h"
#include "common/ring_buffer.h"
#include "support/loopback_http_server.h"
#include "support/scoped_temp_dir.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::baidu;
using namespace fcitx::dictation::test;

TEST_CASE("Baidu packet codec and frame parser work", "[asr][baidu][codec]") {
    const auto start = buildStartPacket("sn-1", "CUID|ABC");
    REQUIRE(start.size() > 20);
    CHECK(start[4] == 0);
    CHECK(start[5] == 'u');
    CHECK(start[6] == '{');

    OpusFrameEncoder enc;
    OpusEncoderConfig cfg;
    cfg.bitrate = 32000;
    cfg.complexity = 10;
    cfg.vbr = false;
    std::string err;
    REQUIRE(enc.init(cfg, err));
    std::array<int16_t, kOpusFrameSamples> pcm{};
    pcm.fill(250);
    std::vector<uint8_t> frame;
    REQUIRE(encodeBaiduOpusFrame(enc, pcm, frame, err));
    CHECK(frame.size() > 8);

    const std::string j =
        R"({"err_no":0,"result":{"word":["百度测试"]},"result_type":"TS_RESULT_TYPE_ONEBSET"})";
    const auto pkt = wrapBaiduPacket(
        1, std::span<const uint8_t>(
               reinterpret_cast<const uint8_t *>(j.data()), j.size()));
    BaiduFrameParser parser;
    std::vector<ParsedFrameUpdate> updates;
    parser.feed(std::span<const uint8_t>(pkt.data(), 3), updates);
    CHECK(updates.empty());
    parser.feed(std::span<const uint8_t>(pkt.data() + 3, pkt.size() - 3),
                updates);
    REQUIRE(updates.size() == 1);
    CHECK(updates[0].hasText);
    CHECK(updates[0].text == "百度测试");
    CHECK(updates[0].done);
}

TEST_CASE("BaiduImeProvider streams chunked /up and /down on loopback",
          "[asr][baidu][provider]") {
    ScopedTempDir tmp("fcitx5_baidu_http");
    const auto idPath = tmp.path() / "identity.json";

    LoopbackListener server;
    std::atomic<bool> sawDown{false};
    std::atomic<bool> sawUp{false};
    std::vector<uint8_t> upBody;
    std::mutex bodyMu;
    std::string serverErr;

    auto handleConn = [&](UniqueFd client) {
        HttpRequestData req;
        std::string remainder;
        if (!readHttpRequestHeaders(client.get(), req, remainder)) {
            return;
        }
        if (req.target.find("/v2/down") == 0) {
            sawDown.store(true);
            const std::string j1 =
                R"({"err_no":0,"result":{"word":["百度"]},"result_type":"TS_RESULT_TYPE_PARTIAL"})";
            const std::string j2 =
                R"({"err_no":0,"result":{"word":["百度完成"]},"result_type":"TS_RESULT_TYPE_ONEBSET"})";
            const auto p1 = wrapBaiduPacket(
                1, std::span<const uint8_t>(
                       reinterpret_cast<const uint8_t *>(j1.data()), j1.size()));
            const auto p2 = wrapBaiduPacket(
                1, std::span<const uint8_t>(
                       reinterpret_cast<const uint8_t *>(j2.data()), j2.size()));
            std::string body;
            body.append(reinterpret_cast<const char *>(p1.data()), p1.size());
            body.append(reinterpret_cast<const char *>(p2.data()), p2.size());
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            sendHttpResponse(client.get(), 200, "OK",
                             "application/octet-stream", body);
        } else if (req.target.find("/v2/up") == 0) {
            sawUp.store(true);
            std::vector<uint8_t> body;
            if (req.headers["transfer-encoding"].find("chunked") !=
                std::string::npos) {
                readChunkedHttpBody(client.get(), remainder, body);
            }
            {
                std::scoped_lock lock(bodyMu);
                upBody = std::move(body);
            }
            sendHttpResponse(client.get(), 200, "OK", "text/plain", "ok");
        }
    };

    std::jthread httpThread([&]() {
        try {
            std::vector<std::jthread> workers;
            for (int i = 0; i < 2; ++i) {
                const int cfd = server.acceptOne(5000);
                if (cfd < 0) {
                    break;
                }
                workers.emplace_back([cfd, &handleConn]() {
                    handleConn(UniqueFd(cfd));
                });
            }
            for (auto &w : workers) {
                w.join();
            }
        } catch (const std::exception &e) {
            serverErr = e.what();
        }
    });

    ThreadReaper reaper;
    BaiduImeConfig cfg;
    cfg.baseUrl = "http://127.0.0.1:" + std::to_string(server.port()) + "/v2";
    cfg.identityPath = idPath;
    cfg.leadSilenceFrames = 0;
    cfg.noProxy = "127.0.0.1,localhost";

    auto provider = createBaiduImeProvider(reaper, cfg);
    auto audioBuf = std::make_shared<PcmRingBuffer>();
    std::vector<int16_t> samples(kOpusFrameSamples * 3, 200);
    audioBuf->write(samples);
    audioBuf->markEof();

    std::atomic<bool> done{false};
    std::string finalText;
    std::string errorText;
    std::mutex mu;
    AsrSessionParams params;
    params.session_id = 3;
    provider->start(params, audioBuf, [&](AsrEvent ev) {
        std::scoped_lock lock(mu);
        if (ev.kind == AsrEventKind::Final) {
            finalText = ev.text;
            done.store(true);
        } else if (ev.kind == AsrEventKind::Error) {
            errorText = ev.text;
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
    CHECK(sawDown.load());
    CHECK(sawUp.load());
    {
        std::scoped_lock lock(bodyMu);
        CHECK(upBody.size() > 20);
    }
    REQUIRE(done.load());
    std::scoped_lock lock(mu);
    INFO("errorText=" << errorText);
    CHECK(errorText.empty());
    CHECK(finalText == "百度完成");
}
