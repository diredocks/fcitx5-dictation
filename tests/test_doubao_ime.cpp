#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <vector>
#include <zlib.h>

#include "asr/doubao/protocol.h"
#include "common/fd.h"
#include "test_http_server.h"

namespace {

using namespace fcitx::dictation;
using namespace fcitx::dictation::doubao;
using namespace fcitx::dictation::test;

void expect(bool cond, const char *msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

std::array<uint8_t, 64> sha512(std::span<const uint8_t> data) {
    std::array<uint8_t, 64> digest{};
    unsigned int len = 0;
    expect(EVP_Digest(data.data(), data.size(), digest.data(), &len,
                      EVP_sha512(), nullptr) == 1 &&
               len == 64,
           "EVP_sha512 failed");
    return digest;
}

std::vector<uint8_t> gzipDecompress(std::span<const uint8_t> input) {
    z_stream zs{};
    expect(inflateInit2(&zs, 15 + 16) == Z_OK, "inflateInit2 failed");
    auto guard = makeScopeExit([&zs]() { inflateEnd(&zs); });

    zs.next_in =
        const_cast<Bytef *>(reinterpret_cast<const Bytef *>(input.data()));
    zs.avail_in = static_cast<uInt>(input.size());

    std::vector<uint8_t> out;
    std::array<uint8_t, 4096> chunk{};
    int rc = Z_OK;
    do {
        zs.next_out = chunk.data();
        zs.avail_out = static_cast<uInt>(chunk.size());
        rc = inflate(&zs, Z_NO_FLUSH);
        expect(rc == Z_OK || rc == Z_STREAM_END, "zlib inflate failed");
        const std::size_t n = chunk.size() - zs.avail_out;
        out.insert(out.end(), chunk.data(), chunk.data() + n);
    } while (rc != Z_STREAM_END);
    return out;
}

std::vector<uint8_t> decodeTtEncrypt(std::span<const uint8_t> encrypted) {
    static constexpr std::array<uint8_t, 6> kMagic = {0x74, 0x63, 0x05,
                                                      0x10, 0x00, 0x00};
    static constexpr std::array<uint8_t, 64> kConst = {
        0x4d, 0xd4, 0xc2, 0xe6, 0xb8, 0x31, 0x62, 0x09, 0x0e, 0x52, 0xb3,
        0xc7, 0xa6, 0x73, 0x3b, 0xa4, 0x1c, 0xb2, 0x46, 0x2b, 0x82, 0x9a,
        0xb5, 0x8a, 0x19, 0x6b, 0x39, 0xdb, 0x57, 0x17, 0x75, 0x24, 0xf4,
        0x9b, 0xaf, 0x7f, 0x08, 0xe8, 0xd6, 0x8d, 0x26, 0xa7, 0x2e, 0x37,
        0xc1, 0xa9, 0x5a, 0x2f, 0x1f, 0x05, 0xa5, 0x18, 0x92, 0xae, 0xf2,
        0x94, 0x97, 0x32, 0xb6, 0x2a, 0x38, 0xaa, 0xdd, 0x58};
    expect(encrypted.size() > 38, "ttEncrypt payload too short");
    expect(std::equal(kMagic.begin(), kMagic.end(), encrypted.begin()),
           "ttEncrypt magic mismatch");
    expect((encrypted.size() - 38) % 16 == 0,
           "ttEncrypt ciphertext must be 16-byte aligned");

    const auto salt = encrypted.subspan(6, 32);
    const auto cipher = encrypted.subspan(38);
    const auto saltHash = sha512(salt);
    std::array<uint8_t, 128> mat{};
    std::copy(saltHash.begin(), saltHash.end(), mat.begin());
    std::copy(kConst.begin(), kConst.end(), mat.begin() + 64);
    const auto derived = sha512(mat);

    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    expect(ctx != nullptr, "EVP_CIPHER_CTX_new failed");
    auto guard = makeScopeExit([ctx]() { EVP_CIPHER_CTX_free(ctx); });

    expect(EVP_DecryptInit_ex(ctx, EVP_aes_128_cbc(), nullptr, derived.data(),
                              derived.data() + 16) == 1,
           "EVP_DecryptInit_ex failed");

    std::vector<uint8_t> plain(cipher.size() + 16);
    int len1 = 0;
    int len2 = 0;
    expect(EVP_DecryptUpdate(ctx, plain.data(), &len1, cipher.data(),
                             static_cast<int>(cipher.size())) == 1,
           "EVP_DecryptUpdate failed");
    expect(EVP_DecryptFinal_ex(ctx, plain.data() + len1, &len2) == 1,
           "EVP_DecryptFinal_ex failed");
    plain.resize(static_cast<std::size_t>(len1 + len2));
    expect(plain.size() >= 64, "decrypted plaintext too short");

    std::vector<uint8_t> payload(plain.begin() + 64, plain.end());
    const auto checkHash = sha512(payload);
    expect(std::equal(checkHash.begin(), checkHash.end(), plain.begin()),
           "ttEncrypt SHA-512 integrity check failed");
    return payload;
}

std::vector<uint8_t> buildWsResponse(std::string_view taskId,
                                     std::string_view event,
                                     int64_t statusCode = 0,
                                     std::string_view statusText = {},
                                     std::string_view payload = {},
                                     int64_t seqId = 0) {
    std::vector<uint8_t> out;
    auto pushStr = [&out](uint32_t field, std::string_view sv) {
        if (sv.empty()) {
            return;
        }
        appendVarint(out, (static_cast<uint64_t>(field) << 3) | 2);
        appendVarint(out, sv.size());
        out.insert(out.end(), sv.begin(), sv.end());
    };
    auto pushInt = [&out](uint32_t field, int64_t v) {
        if (v == 0) {
            return;
        }
        appendVarint(out, (static_cast<uint64_t>(field) << 3) | 0);
        appendVarint(out, static_cast<uint64_t>(v));
    };
    pushStr(1, taskId);
    pushStr(4, event);
    pushInt(5, statusCode);
    pushStr(6, statusText);
    pushStr(7, payload);
    pushInt(9, seqId);
    return out;
}

struct ParsedProtoField {
    uint64_t intVal = 0;
    std::vector<uint8_t> bytesVal;
    bool isBytes = false;
};

std::map<uint32_t, ParsedProtoField> parseRawFields(std::span<const uint8_t> d) {
    std::map<uint32_t, ParsedProtoField> fields;
    std::size_t idx = 0;
    while (idx < d.size()) {
        uint64_t key = 0;
        expect(decodeVarint(d, idx, key), "bad proto key");
        const uint32_t fn = static_cast<uint32_t>(key >> 3);
        const uint64_t wt = key & 0x07;
        ParsedProtoField f;
        if (wt == 0) {
            expect(decodeVarint(d, idx, f.intVal), "bad proto varint");
        } else if (wt == 2) {
            uint64_t len = 0;
            expect(decodeVarint(d, idx, len) && len <= d.size() - idx,
                   "bad proto bytes");
            f.isBytes = true;
            f.bytesVal.assign(d.begin() + static_cast<std::ptrdiff_t>(idx),
                              d.begin() +
                                  static_cast<std::ptrdiff_t>(idx + len));
            idx += static_cast<std::size_t>(len);
        } else {
            throw std::runtime_error("unexpected wire type in test");
        }
        fields[fn] = std::move(f);
    }
    return fields;
}

std::string fieldAsStr(const std::map<uint32_t, ParsedProtoField> &fields,
                       uint32_t fn) {
    const auto it = fields.find(fn);
    if (it == fields.end() || !it->second.isBytes) {
        return {};
    }
    return std::string(it->second.bytesVal.begin(), it->second.bytesVal.end());
}

void writeCachedIdentity(const std::filesystem::path &path) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path);
    nlohmann::json j = {
        {"device_id", "dev-loopback-1"},
        {"install_id", "iid-loopback-1"},
        {"cdid", "cdid-1"},
        {"openudid", "0123456789abcdef0123"},
        {"clientudid", "client-1"},
        {"first_install_time", 1700000000000},
    };
    out << j.dump();
}

void testGzipAndTtEncrypt() {
    const std::string sample = R"({"hello":"doubao","num":42})";
    const auto gz = gzipCompress(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t *>(sample.data()), sample.size()));
    expect(gz.size() > 10 && gz[0] == 0x1F && gz[1] == 0x8B,
           "gzip magic mismatch");
    // mtime bytes [4..7] must be 0
    expect(gz[4] == 0 && gz[5] == 0 && gz[6] == 0 && gz[7] == 0,
           "gzip mtime must be 0");
    const auto inflated = gzipDecompress(gz);
    expect(std::string(inflated.begin(), inflated.end()) == sample,
           "gzip roundtrip mismatch");

    std::array<uint8_t, 32> salt{};
    for (std::size_t i = 0; i < salt.size(); ++i) {
        salt[i] = static_cast<uint8_t>(i);
    }
    const auto enc = encodeTtEncrypt(gz, salt);
    expect(std::equal(salt.begin(), salt.end(), enc.begin() + 6),
           "ttEncrypt salt placement mismatch");
    const auto recovered = decodeTtEncrypt(enc);
    expect(recovered == gz, "ttEncrypt decrypt roundtrip mismatch");
    std::cout << "[PASS] testGzipAndTtEncrypt\n";
}

void testProtobufCodec() {
    for (uint64_t val : {0ULL, 1ULL, 127ULL, 128ULL, 300ULL, 16384ULL,
                         1000000ULL, 9876543210ULL}) {
        std::vector<uint8_t> buf;
        appendVarint(buf, val);
        std::size_t idx = 0;
        uint64_t decoded = 0;
        expect(decodeVarint(buf, idx, decoded), "decodeVarint failed");
        expect(decoded == val && idx == buf.size(), "varint roundtrip mismatch");
    }

    // Truncated varint must fail
    std::vector<uint8_t> badVarint = {0x80, 0x80};
    std::size_t idx = 0;
    uint64_t decoded = 0;
    expect(!decodeVarint(badVarint, idx, decoded),
           "truncated varint must fail");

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
    expect(fieldAsStr(fields, 2) == kAppKey, "appkey field mismatch");
    expect(fieldAsStr(fields, 3) == kNamespace, "namespace field mismatch");
    expect(fieldAsStr(fields, 5) == "TaskRequest", "event field mismatch");
    expect(fieldAsStr(fields, 6) == R"({"extra":{}})", "payload field mismatch");
    expect(fields.at(7).bytesVal == std::vector<uint8_t>({0x01, 0x02, 0x03}),
           "audio field mismatch");
    expect(fieldAsStr(fields, 8) == "task-abc", "task_id field mismatch");
    expect(fields.at(9).intVal == 7, "seq_id field mismatch");

    // Response with unknown wire types (fixed64, fixed32, unknown varint/bytes)
    // and repeated field (last-wins).
    auto resWire = buildWsResponse("t-1", "OldEvent", 200, "OK", "{}", 3);
    appendVarint(resWire, (10ULL << 3) | 1);
    resWire.insert(resWire.end(), 8, 0xAA); // unknown fixed64
    appendVarint(resWire, (11ULL << 3) | 5);
    resWire.insert(resWire.end(), 4, 0xBB); // unknown fixed32
    auto repeatEvent = buildWsResponse("", "SessionFinished");
    resWire.insert(resWire.end(), repeatEvent.begin(), repeatEvent.end());

    WsResponse resp;
    std::string err;
    expect(parseWsResponse(resWire, resp, err), "parseWsResponse failed");
    expect(resp.task_id == "t-1", "resp.task_id mismatch");
    expect(resp.event == "SessionFinished", "last-wins event mismatch");
    expect(resp.status_code == 200 && resp.status_text == "OK",
           "resp status mismatch");
    expect(resp.seq_id == 3, "resp.seq_id mismatch");

    // Invalid wire type 3 must fail
    std::vector<uint8_t> badWire = {(1ULL << 3) | 3};
    expect(!parseWsResponse(badWire, resp, err),
           "unsupported wire type must fail");
    std::cout << "[PASS] testProtobufCodec\n";
}

void testOpusFrameEncoder() {
    OpusFrameEncoder enc;
    std::string err;
    expect(enc.init(err), "OpusFrameEncoder init failed");

    std::vector<int16_t> badFrame(100, 0);
    std::vector<uint8_t> packet;
    expect(!enc.encode10ms(badFrame, packet, err),
           "invalid frame size must be rejected");

    std::array<int16_t, kOpusFrameSamples> sine{};
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = static_cast<int16_t>(
            12000.0 * std::sin(2.0 * 3.14159265358979 * i / 16.0));
    }
    expect(enc.encode10ms(sine, packet, err), "encode10ms failed");
    expect(!packet.empty(), "encoded Opus packet must be non-empty");
    std::cout << "[PASS] testOpusFrameEncoder\n";
}

void testTranscriptState() {
    TranscriptState st;
    expect(st.applyPayload("not json") == std::nullopt,
           "invalid JSON must be ignored");
    expect(st.applyPayload(R"({"results":[{"text":"   "}]})") == std::nullopt,
           "blank text must be ignored");
    expect(st.applyPayload(R"({"results":[{"text":"早上"}]})") == "早上",
           "first interim mismatch");
    expect(st.applyPayload(R"({"results":[{"text":"早上"}]})") == std::nullopt,
           "unchanged interim must not re-emit");
    expect(st.applyPayload(
               R"({"results":[{"text":"早上九点。","is_vad_finished":true}]})",
               10) == "早上九点。",
           "VAD commit mismatch");
    expect(st.committedText() == "早上九点。", "committed text mismatch");
    // Duplicate VAD final with same seq_id must be ignored
    expect(st.applyPayload(
               R"({"results":[{"text":"早上九点。","is_vad_finished":true}]})",
               10) == std::nullopt,
           "duplicate VAD seq_id must be ignored");
    expect(st.applyPayload(R"({"results":[{"text":"去开会"}]})", 11) ==
               "早上九点。去开会",
           "next segment must append to committed text");
    expect(st.applyPayload(
               R"({"results":[{"text":"去开会。","is_vad_finished":true}]})",
               12) == "早上九点。去开会。",
           "second VAD commit mismatch");
    std::cout << "[PASS] testTranscriptState\n";
}

void testDeviceIdentityRegistrationAndCache() {
    ScopedTempDir tmp("fcitx5_doubao_id");
    const auto credPath = tmp.path() / "credentials.json";

    LoopbackListener server;
    std::atomic<int> reqCount{0};
    std::atomic<bool> returnZero{false};
    std::string observedTarget;
    std::string observedContentType;
    nlohmann::json observedBody;
    std::mutex mu;

    std::jthread serverThread([&](std::stop_token st) {
        while (!st.stop_requested()) {
            const int cfd = server.acceptOne(100);
            if (cfd < 0) {
                continue;
            }
            UniqueFd client(cfd);
            HttpRequestData req;
            if (!readHttpRequest(client.get(), req)) {
                continue;
            }
            reqCount.fetch_add(1);
            const auto gz = decodeTtEncrypt(req.body);
            const auto jsonBytes = gzipDecompress(gz);
            const auto parsed = nlohmann::json::parse(
                std::string(jsonBytes.begin(), jsonBytes.end()));
            {
                std::scoped_lock lock(mu);
                observedTarget = req.target;
                observedContentType = req.headers["content-type"];
                observedBody = parsed;
            }
            const std::string respBody =
                returnZero.load()
                    ? R"({"device_id":"0","install_id":"0"})"
                    : R"({"device_id_str":"1234567890","install_id_str":"9876543210"})";
            sendHttpResponse(client.get(), 200, "OK", "application/json",
                             respBody);
        }
    });

    DoubaoImeConfig cfg;
    cfg.registrationUrl = "http://127.0.0.1:" + std::to_string(server.port()) +
                          "/service/2/device_register/";
    cfg.identityPath = credPath;
    cfg.noProxy = "127.0.0.1,localhost";

    std::stop_source ss;
    DeviceIdentity id1;
    std::string err;
    expect(ensureDeviceIdentity(cfg, ss.get_token(), id1, err),
           "first ensureDeviceIdentity failed");
    expect(id1.device_id == "1234567890" && id1.install_id == "9876543210",
           "registered IDs mismatch");
    expect(reqCount.load() == 1, "expected exactly 1 registration HTTP call");

    {
        std::scoped_lock lock(mu);
        expect(observedTarget.find("req_id=") != std::string::npos &&
                   observedTarget.find("tt_data=a") != std::string::npos,
               "registration query params missing");
        expect(observedContentType == "application/octet-stream;tt-data=a",
               "registration content-type mismatch");
        expect(observedBody.value("magic_tag", "") == "ss_app_log",
               "magic_tag mismatch");
        expect(observedBody["header"].value("aid", 0) == kAid,
               "header.aid mismatch");
        expect(observedBody["header"].value("app_name", "") == "oime",
               "header.app_name mismatch");
    }

    struct stat st{};
    expect(::stat(credPath.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600,
           "credential file must have 0600 permissions");

    // Second call must hit cache without contacting server
    DeviceIdentity id2;
    expect(ensureDeviceIdentity(cfg, ss.get_token(), id2, err),
           "cached ensureDeviceIdentity failed");
    expect(id2.device_id == id1.device_id && id2.install_id == id1.install_id,
           "cached IDs mismatch");
    expect(reqCount.load() == 1, "cache hit must not call server again");

    // Zero ID response must fail
    returnZero.store(true);
    DoubaoImeConfig badCfg = cfg;
    badCfg.identityPath = tmp.path() / "bad_credentials.json";
    DeviceIdentity id3;
    expect(!ensureDeviceIdentity(badCfg, ss.get_token(), id3, err),
           "zero IDs must be rejected");

    serverThread.request_stop();
    std::cout << "[PASS] testDeviceIdentityRegistrationAndCache\n";
}

void testEndToEndWebSocketStreaming() {
    ScopedTempDir tmp("fcitx5_doubao_ws");
    const auto credPath = tmp.path() / "credentials.json";
    writeCachedIdentity(credPath);

    LoopbackListener server;
    std::vector<std::string> events;
    int taskRequestCount = 0;
    int taskRequestsBeforeSessionStarted = 0;
    bool sentSessionStarted = false;
    std::string observedTarget;
    std::map<std::string, std::string> observedHeaders;
    bool startTaskHadAppkey = false;
    bool taskRequestOmittedAppkey = true;
    std::string serverErr;

    std::jthread wsThread([&]() {
        HttpRequestData req;
        UniqueFd client = acceptAndUpgradeWs(server, req, 5000);
        if (!client) {
            serverErr = "failed to accept/upgrade WS";
            return;
        }
        observedTarget = req.target;
        observedHeaders = req.headers;

        std::string taskId;
        bool sentPing = false;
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
            const auto fields = parseRawFields(payload);
            const std::string ev = fieldAsStr(fields, 5);
            events.push_back(ev);
            if (taskId.empty()) {
                taskId = fieldAsStr(fields, 8);
            }
            if (ev == "StartTask") {
                startTaskHadAppkey = (fieldAsStr(fields, 2) == kAppKey);
                sendWsBinaryFrame(client.get(),
                                  buildWsResponse(taskId, "TaskStarted"));
            } else if (ev == "StartSession" && !sentPing) {
                sentPing = true;
                const auto ping = buildWsResponse(taskId, "Ping");
                sendWsBinaryFrame(client.get(), ping);
            } else if (ev == "Pong" && !sentSessionStarted) {
                sentSessionStarted = true;
                sendWsBinaryFrame(client.get(),
                                  buildWsResponse(taskId, "SessionStarted"));
            } else if (ev == "TaskRequest") {
                if (!sentSessionStarted) {
                    ++taskRequestsBeforeSessionStarted;
                }
                ++taskRequestCount;
                if (!fieldAsStr(fields, 2).empty()) {
                    taskRequestOmittedAppkey = false;
                }
                if (taskRequestCount == 1) {
                    const auto partial = buildWsResponse(
                        taskId, "TaskResponse", 0, "",
                        R"({"results":[{"text":"你好","is_vad_finished":false}]})",
                        1);
                    sendWsBinaryFrame(client.get(), partial);
                } else if (taskRequestCount == 2) {
                    const auto vad = buildWsResponse(
                        taskId, "TaskResponse", 0, "",
                        R"({"results":[{"text":"你好，","is_vad_finished":true}]})",
                        2);
                    sendWsBinaryFrame(client.get(), vad);
                }
            } else if (ev == "FinishSession") {
                const auto seg2 = buildWsResponse(
                    taskId, "SessionFinished", 0, "",
                    R"({"results":[{"text":"世界。","is_vad_finished":true}]})",
                    3);
                sendWsBinaryFrame(client.get(), seg2);
            } else if (ev == "FinishTask") {
                break;
            }
        }
    });

    ThreadReaper reaper;
    DoubaoImeConfig cfg;
    cfg.wsEndpoint = "ws://127.0.0.1:" + std::to_string(server.port()) +
                     "/ocean/api/v1/ws";
    cfg.identityPath = credPath;
    cfg.noProxy = "127.0.0.1,localhost";
    cfg.finishGraceMs = 3000;

    auto provider = createDoubaoImeProvider(reaper, cfg);
    auto audioBuf = std::make_shared<PcmRingBuffer>();

    // Pre-buffer 2 full 10ms frames + 30 trailing samples before connecting.
    std::vector<int16_t> preAudio(2 * kOpusFrameSamples + 30, 500);
    audioBuf->write(preAudio);
    audioBuf->markEof();

    std::mutex evMu;
    std::vector<AsrEvent> received;
    std::atomic<bool> done{false};
    AsrSessionParams params;
    params.session_id = 99;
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

    expect(serverErr.empty(), serverErr.c_str());
    expect(observedTarget.find("device_id=dev-loopback-1") != std::string::npos &&
               observedTarget.find("aid=401734") != std::string::npos &&
               observedTarget.find("iid=iid-loopback-1") != std::string::npos,
           "WS query parameters mismatch");
    expect(observedHeaders["proto-version"] == "v2" &&
               observedHeaders["sdk-version"] == "2" &&
               observedHeaders["x-custom-keepalive"] == "true",
           "WS custom headers mismatch");
    expect(startTaskHadAppkey, "StartTask must include appkey");
    expect(taskRequestOmittedAppkey, "TaskRequest must omit appkey");
    expect(taskRequestsBeforeSessionStarted == 0,
           "must wait for SessionStarted before flushing TaskRequest audio");
    expect(taskRequestCount == 3,
           "expected 3 TaskRequests (2 full + 1 padded trailing frame)");

    auto hasEvent = [&events](const std::string &name) {
        return std::find(events.begin(), events.end(), name) != events.end();
    };
    expect(hasEvent("StartTask") && hasEvent("StartSession") &&
               hasEvent("Pong") && hasEvent("FinishSession") &&
               hasEvent("FinishTask"),
           "missing expected WS protocol events");

    expect(done.load(), "provider must finish and emit Final");
    std::scoped_lock lock(evMu);
    bool sawReady = false;
    bool sawFinal = false;
    std::string finalText;
    for (const auto &ev : received) {
        expect(ev.session_id == 99, "event session_id mismatch");
        expect(ev.kind != AsrEventKind::Error, "unexpected error event");
        if (ev.kind == AsrEventKind::Ready) {
            sawReady = true;
        } else if (ev.kind == AsrEventKind::Final) {
            sawFinal = true;
            finalText = ev.text;
        }
    }
    expect(sawReady && sawFinal, "must emit Ready and Final");
    expect(finalText == "你好，世界。", "final merged transcript mismatch");
    std::cout << "[PASS] testEndToEndWebSocketStreaming\n";
}

void testUpstreamFailureAndCancel() {
    ScopedTempDir tmp("fcitx5_doubao_fail");
    const auto credPath = tmp.path() / "credentials.json";
    writeCachedIdentity(credPath);

    // 1. TaskFailed emits Error and never Final
    {
        LoopbackListener server;
        std::jthread wsThread([&]() {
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

        expect(sawError.load(), "TaskFailed must emit Error");
        expect(!sawFinal.load(), "TaskFailed must not emit Final");
        std::scoped_lock lock(mu);
        expect(errMsg.find("TaskFailed") != std::string::npos &&
                   errMsg.find("400") != std::string::npos,
               "TaskFailed error text mismatch");
    }

    // 2. cancel() mid-session exits promptly without Error or Final
    {
        LoopbackListener server;
        std::jthread wsThread([&](std::stop_token st) {
            HttpRequestData req;
            UniqueFd client = acceptAndUpgradeWs(server, req, 2000);
            if (!client) return;
            uint8_t opcode = 0;
            std::vector<uint8_t> payload;
            if (recvWsFrame(client.get(), opcode, payload)) {
                const std::string taskId = fieldAsStr(parseRawFields(payload), 8);
                sendWsBinaryFrame(client.get(),
                                  buildWsResponse(taskId, "SessionStarted"));
            }
            while (!st.stop_requested()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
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
        expect(sawReady.load(), "cancel test must reach Ready");
        provider->cancel();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        wsThread.request_stop();
        expect(!sawFinalOrError.load(),
               "cancelled session must not emit Final or Error");
    }

    std::cout << "[PASS] testUpstreamFailureAndCancel\n";
}

void testStalledPartialWsFrameCancel() {
    ScopedTempDir tmp("fcitx5_doubao_partial");
    const auto credPath = tmp.path() / "credentials.json";
    writeCachedIdentity(credPath);

    LoopbackListener server;
    std::atomic<bool> sawReady{false};
    std::atomic<bool> sawFinalOrError{false};
    std::jthread wsThread([&](std::stop_token st) {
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
    expect(sawReady.load(), "partial-frame cancel test must reach Ready");
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    const auto t0 = std::chrono::steady_clock::now();
    provider->cancel();
    provider.reset();
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0)
            .count();
    wsThread.request_stop();

    expect(elapsedMs < 500, "cancel during stalled partial WS frame must return promptly");
    expect(!sawFinalOrError.load(),
           "cancelled stalled partial WS frame must not emit Final or Error");
    std::cout << "[PASS] testStalledPartialWsFrameCancel\n";
}

void testSessionReadyTimeoutFallback() {
    ScopedTempDir tmp("fcitx5_doubao_ready_timeout");
    const auto credPath = tmp.path() / "credentials.json";
    writeCachedIdentity(credPath);

    LoopbackListener server;
    int taskRequestCount = 0;
    std::jthread wsThread([&]() {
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
                        taskId, "SessionFinished", 0, "",
                        R"({"results":[{"text":"兜底成功。","is_vad_finished":true}]})",
                        1));
            } else if (ev == "FinishTask") {
                break;
            }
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

    expect(done.load(), "timeout fallback must still complete and emit Final");
    expect(taskRequestCount == 1,
           "timeout fallback must flush buffered audio frame");
    std::scoped_lock lock(mu);
    expect(finalText == "兜底成功。", "timeout fallback final text mismatch");
    std::cout << "[PASS] testSessionReadyTimeoutFallback\n";
}

} // namespace

int main() {
    try {
        testGzipAndTtEncrypt();
        testProtobufCodec();
        testOpusFrameEncoder();
        testTranscriptState();
        testDeviceIdentityRegistrationAndCache();
        testEndToEndWebSocketStreaming();
        testUpstreamFailureAndCancel();
        testStalledPartialWsFrameCancel();
        testSessionReadyTimeoutFallback();
        std::cout << "ALL DOUBAO IME TESTS PASSED\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "TEST FAILED: " << e.what() << "\n";
        return 1;
    }
}
