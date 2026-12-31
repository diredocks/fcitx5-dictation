#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "asr/doubao/doubao_test_helpers.h"
#include "asr/doubao/protocol.h"
#include "asr/opus_encoder.h"
#include "common/async_worker.h"
#include "common/fd.h"
#include "common/ring_buffer.h"
#include "support/loopback_http_server.h"
#include "support/scoped_temp_dir.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::doubao;
using namespace fcitx::dictation::test;

TEST_CASE("DoubaoImeProvider streams WebSocket audio and merges transcript",
          "[asr][doubao][provider]") {
    ScopedTempDir tmp("fcitx5_doubao_ws");
    const auto credPath = tmp.path() / "credentials.json";
    writeCachedIdentity(credPath);

    LoopbackListener server;
    std::vector<std::string> events;
    std::vector<std::string> textFrames;
    int taskRequestCount = 0;
    int taskRequestsBeforeSessionStarted = 0;
    bool sentSessionStarted = false;
    std::string observedTarget;
    std::string observedTaskId;
    nlohmann::json observedStartSession;
    std::map<std::string, std::string> observedHeaders;
    bool startTaskHadAppkey = false;
    bool allTaskRequestsHadAppkey = true;
    std::string serverErr;

    std::jthread wsThread([&]() {
        try {
            HttpRequestData req;
            UniqueFd client = acceptAndUpgradeWs(server, req, 5000);
            if (!client) {
                serverErr = "failed to accept/upgrade WS";
                return;
            }
            observedTarget = req.target;
            observedHeaders = req.headers;

            std::string taskId;
            bool sentTextPing = false;
            while (true) {
                uint8_t opcode = 0;
                std::vector<uint8_t> payload;
                if (!recvWsFrame(client.get(), opcode, payload)) {
                    break;
                }
                if (opcode == 0x8) {
                    break;
                }
                if (opcode == 0x1) {
                    textFrames.emplace_back(payload.begin(), payload.end());
                    if (textFrames.back() == "pong" && !sentSessionStarted) {
                        sentSessionStarted = true;
                        sendWsBinaryFrame(
                            client.get(),
                            buildWsResponse(taskId, "SessionStarted",
                                            kStatusOk, "OK"));
                    }
                    continue;
                }
                if (opcode != 0x2) {
                    continue;
                }
                const auto fields = parseRawFields(payload);
                const std::string ev = fieldAsStr(fields, 5);
                events.push_back(ev);
                if (taskId.empty()) {
                    taskId = fieldAsStr(fields, 8);
                    observedTaskId = taskId;
                }
                if (ev == "StartTask") {
                    startTaskHadAppkey = (fieldAsStr(fields, 2) == kAppKey);
                    sendWsBinaryFrame(
                        client.get(),
                        buildWsResponse(taskId, "TaskStarted", kStatusOk, "OK"));
                } else if (ev == "StartSession" && !sentTextPing) {
                    observedStartSession =
                        nlohmann::json::parse(fieldAsStr(fields, 6));
                    sentTextPing = true;
                    sendWsTextFrame(client.get(), "ping");
                } else if (ev == "TaskRequest") {
                    if (!sentSessionStarted) {
                        ++taskRequestsBeforeSessionStarted;
                    }
                    ++taskRequestCount;
                    if (fieldAsStr(fields, 2) != kAppKey) {
                        allTaskRequestsHadAppkey = false;
                    }
                    if (taskRequestCount == 1) {
                        sendWsBinaryFrame(
                            client.get(),
                            buildWsResponse(
                                taskId, "", kStatusOk, "OK",
                                R"({"results":[{"text":"你好","is_interim":true,"is_vad_finished":false}]})"));
                    } else if (taskRequestCount == 2) {
                        sendWsBinaryFrame(
                            client.get(),
                            buildWsResponse(
                                taskId, "", kStatusOk, "OK",
                                R"({"results":[{"text":"你好，","is_interim":true,"is_vad_finished":false}]})"));
                    }
                } else if (ev == "FinishSession") {
                    sendWsBinaryFrame(
                        client.get(),
                        buildWsResponse(
                            taskId, "", kStatusOk, "OK",
                            R"({"results":[{"text":"你好，世界。","is_interim":false,"is_vad_finished":true}]})"));
                    sendWsBinaryFrame(
                        client.get(),
                        buildWsResponse(taskId, "SessionFinished", kStatusOk,
                                        "OK"));
                } else if (ev == "FinishTask") {
                    sendWsBinaryFrame(
                        client.get(),
                        buildWsResponse(taskId, "TaskFinished", kStatusOk,
                                        "OK"));
                    break;
                }
            }
        } catch (const std::exception &e) {
            serverErr = e.what();
        }
    });

    ThreadReaper reaper;
    DoubaoImeConfig cfg;
    cfg.wsEndpoint = "ws://127.0.0.1:" + std::to_string(server.port()) +
                     "/ocean/api/v1/ws";
    cfg.identityPath = credPath;
    cfg.noProxy = "127.0.0.1,localhost";
    cfg.finishGraceMs = 3000;
    cfg.finishTaskTimeoutMs = 1000;

    auto provider = createDoubaoImeProvider(reaper, cfg);
    auto audioBuf = std::make_shared<PcmRingBuffer>();

    // Pre-buffer 2 full 20ms frames + 30 trailing samples before connecting.
    std::vector<int16_t> preAudio(2 * kOpusFrameSamples + 30, 500);
    audioBuf->write(preAudio);
    audioBuf->markEof();

    std::mutex evMu;
    std::vector<AsrEvent> received;
    std::atomic<bool> done{false};
    AsrSessionParams params;
    params.session_id = 99;
    params.has_surrounding_text = true;
    params.surrounding_text = "测试上下文";
    params.surrounding_cursor = 6;
    provider->start(params, audioBuf, [&](AsrEvent ev) {
        std::scoped_lock lock(evMu);
        if (ev.kind == AsrEventKind::Final || ev.kind == AsrEventKind::Error) {
            done.store(true);
        }
        received.push_back(std::move(ev));
    });

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    provider->cancel();
    wsThread.join();

    REQUIRE(serverErr.empty());
    CHECK(observedTarget.find("aid=685343") != std::string::npos);
    CHECK(observedTarget.find("device_id=7391846205183947") !=
          std::string::npos);
    CHECK(observedTarget.find("iid=7391846205183948") != std::string::npos);
    CHECK(observedHeaders["proto-version"] == "v2");
    CHECK(observedHeaders["sdk-version"] == "2");
    CHECK(observedHeaders["x-tt-e-k"] == "7391846205183947+W");
    CHECK(observedHeaders["x-tt-e-b"] == "1");
    CHECK(observedHeaders["x-custom-keepalive"] == "true");
    CHECK(observedTaskId.rfind("ime_win_", 0) == 0);
    CHECK(observedStartSession.value("enable_punctuation", false));
    CHECK_FALSE(observedStartSession.value("enable_speech_rejection", true));
    CHECK(observedStartSession["audio_info"].value("format", "") ==
          "speech_opus");
    CHECK(observedStartSession["extra"].value("app_name", "") == "oime_windows");
    CHECK(observedStartSession["extra"].value("did", "") == "7391846205183947");
    CHECK(observedStartSession["extra"].contains("context"));
    CHECK(startTaskHadAppkey);
    CHECK(allTaskRequestsHadAppkey);
    CHECK(taskRequestsBeforeSessionStarted == 0);
    CHECK(taskRequestCount == 3);
    CHECK(std::find(textFrames.begin(), textFrames.end(), "pong") !=
          textFrames.end());

    auto hasEvent = [&events](const std::string &name) {
        return std::find(events.begin(), events.end(), name) != events.end();
    };
    CHECK(hasEvent("StartTask"));
    CHECK(hasEvent("StartSession"));
    CHECK(hasEvent("FinishSession"));
    CHECK(hasEvent("FinishTask"));

    REQUIRE(done.load());
    std::scoped_lock lock(evMu);
    bool sawReady = false;
    bool sawFinal = false;
    std::string finalText;
    for (const auto &ev : received) {
        CHECK(ev.session_id == 99);
        CHECK(ev.kind != AsrEventKind::Error);
        if (ev.kind == AsrEventKind::Ready) {
            sawReady = true;
        } else if (ev.kind == AsrEventKind::Final) {
            sawFinal = true;
            finalText = ev.text;
        }
    }
    CHECK(sawReady);
    CHECK(sawFinal);
    CHECK(finalText == "你好，世界。");
}

TEST_CASE("DoubaoImeProvider emits Error and never Final on TaskFailed",
          "[asr][doubao][provider]") {
    ScopedTempDir tmp("fcitx5_doubao_fail");
    const auto credPath = tmp.path() / "credentials.json";
    writeCachedIdentity(credPath);

    LoopbackListener server;
    std::string serverErr;
    std::jthread wsThread([&]() {
        try {
            HttpRequestData req;
            UniqueFd client = acceptAndUpgradeWs(server, req, 5000);
            if (!client) return;

            uint8_t opcode = 0;
            std::vector<uint8_t> payload;
            if (!recvWsFrame(client.get(), opcode, payload)) {
                return;
            }
            const std::string taskId = fieldAsStr(parseRawFields(payload), 8);
            const auto fail =
                buildWsResponse(taskId, "TaskFailed", 400, "Invalid token");
            sendWsBinaryFrame(client.get(), fail);
            // Keep socket open briefly so client reads TaskFailed cleanly
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        } catch (const std::exception &e) {
            serverErr = e.what();
        }
    });

    ThreadReaper reaper;
    DoubaoImeConfig cfg;
    cfg.wsEndpoint = "ws://127.0.0.1:" + std::to_string(server.port()) +
                     "/ocean/api/v1/ws";
    cfg.identityPath = credPath;
    cfg.noProxy = "127.0.0.1,localhost";
    cfg.finishGraceMs = 1500;

    auto provider = createDoubaoImeProvider(reaper, cfg);
    auto audioBuf = std::make_shared<PcmRingBuffer>();
    std::atomic<bool> sawError{false};
    std::atomic<bool> sawFinal{false};
    std::string errMsg;
    std::mutex mu;

    AsrSessionParams params;
    params.session_id = 12;
    provider->start(params, audioBuf, [&](AsrEvent ev) {
        if (ev.kind == AsrEventKind::Error) {
            std::scoped_lock lock(mu);
            errMsg = ev.text;
            sawError.store(true);
        } else if (ev.kind == AsrEventKind::Final) {
            sawFinal.store(true);
        }
    });

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!sawError.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    provider->cancel();
    wsThread.join();

    REQUIRE(serverErr.empty());
    REQUIRE(sawError.load());
    CHECK_FALSE(sawFinal.load());
    std::scoped_lock lock(mu);
    CHECK(errMsg.find("TaskFailed") != std::string::npos);
    CHECK(errMsg.find("400") != std::string::npos);
}

TEST_CASE("DoubaoImeProvider cancel mid-session emits neither Error nor Final",
          "[asr][doubao][provider]") {
    ScopedTempDir tmp("fcitx5_doubao_cancel");
    const auto credPath = tmp.path() / "credentials.json";
    writeCachedIdentity(credPath);

    LoopbackListener server;
    std::string serverErr;
    std::jthread wsThread([&](std::stop_token st) {
        try {
            HttpRequestData req;
            UniqueFd client = acceptAndUpgradeWs(server, req, 2000);
            if (!client) return;
            uint8_t opcode = 0;
            std::vector<uint8_t> payload;
            if (recvWsFrame(client.get(), opcode, payload)) {
                const std::string taskId =
                    fieldAsStr(parseRawFields(payload), 8);
                sendWsBinaryFrame(client.get(),
                                  buildWsResponse(taskId, "SessionStarted"));
            }
            while (!st.stop_requested()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        } catch (const std::exception &e) {
            serverErr = e.what();
        }
    });

    ThreadReaper reaper;
    DoubaoImeConfig cfg;
    cfg.wsEndpoint = "ws://127.0.0.1:" + std::to_string(server.port()) +
                     "/ocean/api/v1/ws";
    cfg.identityPath = credPath;
    cfg.noProxy = "127.0.0.1,localhost";

    auto provider = createDoubaoImeProvider(reaper, cfg);
    auto audioBuf = std::make_shared<PcmRingBuffer>();
    std::atomic<bool> sawReady{false};
    std::atomic<bool> sawFinalOrError{false};

    AsrSessionParams params;
    params.session_id = 13;
    provider->start(params, audioBuf, [&](AsrEvent ev) {
        if (ev.kind == AsrEventKind::Ready) {
            sawReady.store(true);
        } else if (ev.kind == AsrEventKind::Final ||
                   ev.kind == AsrEventKind::Error) {
            sawFinalOrError.store(true);
        }
    });

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!sawReady.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(sawReady.load());
    provider->cancel();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    wsThread.request_stop();
    wsThread.join();

    REQUIRE(serverErr.empty());
    CHECK_FALSE(sawFinalOrError.load());
}

TEST_CASE("DoubaoImeProvider cancel during stalled partial WS frame returns promptly",
          "[asr][doubao][provider]") {
    ScopedTempDir tmp("fcitx5_doubao_partial");
    const auto credPath = tmp.path() / "credentials.json";
    writeCachedIdentity(credPath);

    LoopbackListener server;
    std::atomic<bool> sawReady{false};
    std::atomic<bool> sawFinalOrError{false};
    std::string serverErr;
    std::jthread wsThread([&](std::stop_token st) {
        try {
            HttpRequestData req;
            UniqueFd client = acceptAndUpgradeWs(server, req, 2000);
            if (!client) return;

            uint8_t opcode = 0;
            std::vector<uint8_t> payload;
            if (!recvWsFrame(client.get(), opcode, payload)) return;
            const std::string taskId = fieldAsStr(parseRawFields(payload), 8);
            sendWsBinaryFrame(client.get(),
                              buildWsResponse(taskId, "SessionStarted"));

            // Wait until client emits Ready before stalling mid-frame, avoiding
            // blocking drainIncoming() before SessionStarted is processed.
            while (!sawReady.load() && !st.stop_requested()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            if (st.stop_requested()) return;

            // Send fragmented binary frame (FIN = 0, opcode = 0x2, len = 3) and stall.
            const uint8_t partialFrame[5] = {0x02, 0x03, 'a', 'b', 'c'};
            sendAll(client.get(), partialFrame, sizeof(partialFrame));

            while (!st.stop_requested()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        } catch (const std::exception &e) {
            serverErr = e.what();
        }
    });

    ThreadReaper reaper;
    DoubaoImeConfig cfg;
    cfg.wsEndpoint = "ws://127.0.0.1:" + std::to_string(server.port()) +
                     "/ocean/api/v1/ws";
    cfg.identityPath = credPath;
    cfg.noProxy = "127.0.0.1,localhost";

    auto provider = createDoubaoImeProvider(reaper, cfg);
    auto audioBuf = std::make_shared<PcmRingBuffer>();

    AsrSessionParams params;
    params.session_id = 14;
    provider->start(params, audioBuf, [&](AsrEvent ev) {
        if (ev.kind == AsrEventKind::Ready) {
            sawReady.store(true);
        } else if (ev.kind == AsrEventKind::Final ||
                   ev.kind == AsrEventKind::Error) {
            sawFinalOrError.store(true);
        }
    });

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!sawReady.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(sawReady.load());
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    const auto t0 = std::chrono::steady_clock::now();
    provider->cancel();
    provider.reset();
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0)
            .count();
    wsThread.request_stop();
    wsThread.join();

    REQUIRE(serverErr.empty());
    CHECK(elapsedMs < 500);
    CHECK_FALSE(sawFinalOrError.load());
}

TEST_CASE("DoubaoImeProvider flushes audio on session-ready timeout fallback",
          "[asr][doubao][provider]") {
    ScopedTempDir tmp("fcitx5_doubao_ready_timeout");
    const auto credPath = tmp.path() / "credentials.json";
    writeCachedIdentity(credPath);

    LoopbackListener server;
    int taskRequestCount = 0;
    std::string serverErr;
    std::jthread wsThread([&]() {
        try {
            HttpRequestData req;
            UniqueFd client = acceptAndUpgradeWs(server, req, 3000);
            if (!client) return;

            std::string taskId;
            while (true) {
                uint8_t opcode = 0;
                std::vector<uint8_t> payload;
                if (!recvWsFrame(client.get(), opcode, payload)) break;
                if (opcode == 0x8) break;
                if (opcode != 0x2) continue;
                const auto fields = parseRawFields(payload);
                const std::string ev = fieldAsStr(fields, 5);
                if (taskId.empty()) taskId = fieldAsStr(fields, 8);
                // Intentionally omit SessionStarted to exercise timeout fallback.
                if (ev == "TaskRequest") {
                    ++taskRequestCount;
                } else if (ev == "FinishSession") {
                    sendWsBinaryFrame(
                        client.get(),
                        buildWsResponse(
                            taskId, "SessionFinished", kStatusOk, "OK",
                            R"({"results":[{"text":"兜底成功。","is_interim":false,"is_vad_finished":true}]})",
                            1));
                } else if (ev == "FinishTask") {
                    sendWsBinaryFrame(
                        client.get(),
                        buildWsResponse(taskId, "TaskFinished", kStatusOk,
                                        "OK"));
                    break;
                }
            }
        } catch (const std::exception &e) {
            serverErr = e.what();
        }
    });

    ThreadReaper reaper;
    DoubaoImeConfig cfg;
    cfg.wsEndpoint = "ws://127.0.0.1:" + std::to_string(server.port()) +
                     "/ocean/api/v1/ws";
    cfg.identityPath = credPath;
    cfg.noProxy = "127.0.0.1,localhost";
    cfg.sessionReadyTimeoutMs = 80;
    cfg.finishGraceMs = 2000;

    auto provider = createDoubaoImeProvider(reaper, cfg);
    auto audioBuf = std::make_shared<PcmRingBuffer>();
    std::vector<int16_t> preAudio(kOpusFrameSamples, 400);
    audioBuf->write(preAudio);
    audioBuf->markEof();

    std::atomic<bool> done{false};
    std::string finalText;
    std::mutex mu;
    AsrSessionParams params;
    params.session_id = 15;
    provider->start(params, audioBuf, [&](AsrEvent ev) {
        if (ev.kind == AsrEventKind::Final) {
            std::scoped_lock lock(mu);
            finalText = ev.text;
            done.store(true);
        }
    });

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!done.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    provider->cancel();
    wsThread.join();

    REQUIRE(serverErr.empty());
    REQUIRE(done.load());
    CHECK(taskRequestCount == 1);
    std::scoped_lock lock(mu);
    CHECK(finalText == "兜底成功。");
}
