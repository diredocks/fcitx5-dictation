#include <atomic>
#include <exception>
#include <fstream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <stop_token>
#include <string>
#include <sys/stat.h>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "asr/doubao/doubao_test_helpers.h"
#include "asr/doubao/protocol.h"
#include "common/fd.h"
#include "support/loopback_http_server.h"
#include "support/scoped_temp_dir.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::doubao;
using namespace fcitx::dictation::test;

TEST_CASE("ensureDeviceIdentity generates and caches guest device_id locally",
          "[asr][doubao][identity]") {
    ScopedTempDir tmp("fcitx5_doubao_guest");
    const auto credPath = tmp.path() / "credentials.json";

    DoubaoImeConfig cfg;
    cfg.identityPath = credPath;
    CHECK_FALSE(cfg.enableDeviceRegistration);

    std::stop_source ss;
    DeviceIdentity id1;
    std::string err;
    REQUIRE(ensureDeviceIdentity(cfg, ss.get_token(), id1, err));
    CHECK(id1.device_id.size() == 16);
    CHECK(isValidDeviceId(id1.device_id));
    CHECK(id1.install_id.empty());

    struct stat st{};
    REQUIRE(::stat(credPath.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);

    // Second call must reuse cached guest ID.
    DeviceIdentity id2;
    REQUIRE(ensureDeviceIdentity(cfg, ss.get_token(), id2, err));
    CHECK(id2.device_id == id1.device_id);

    // Invalid cached device_id values must be rejected.
    CHECK_FALSE(isValidDeviceId(""));
    CHECK_FALSE(isValidDeviceId("0"));
    CHECK_FALSE(isValidDeviceId("abc123"));
    CHECK_FALSE(isValidDeviceId("999999999999999999999999"));

    const auto badPath = tmp.path() / "bad.json";
    {
        std::ofstream out(badPath);
        out << R"({"device_id":"not-a-number","cdid":"c","openudid":"o","clientudid":"u","first_install_time":1})";
    }
    DoubaoImeConfig badCfg = cfg;
    badCfg.identityPath = badPath;
    DeviceIdentity id3;
    CHECK_FALSE(ensureDeviceIdentity(badCfg, ss.get_token(), id3, err));
}

TEST_CASE("ensureDeviceIdentity registers via HTTP when enabled",
          "[asr][doubao][identity]") {
    ScopedTempDir tmp("fcitx5_doubao_id");
    const auto credPath = tmp.path() / "credentials.json";

    LoopbackListener server;
    std::atomic<int> reqCount{0};
    std::atomic<bool> returnZero{false};
    std::string observedTarget;
    std::string observedContentType;
    nlohmann::json observedBody;
    std::string serverErr;
    std::mutex mu;

    std::jthread serverThread([&](std::stop_token st) {
        try {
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
        } catch (const std::exception &e) {
            std::scoped_lock lock(mu);
            serverErr = e.what();
        }
    });

    DoubaoImeConfig cfg;
    cfg.enableDeviceRegistration = true;
    cfg.registrationUrl = "http://127.0.0.1:" + std::to_string(server.port()) +
                          "/service/2/device_register/";
    cfg.identityPath = credPath;
    cfg.noProxy = "127.0.0.1,localhost";

    std::stop_source ss;
    DeviceIdentity id1;
    std::string err;
    REQUIRE(ensureDeviceIdentity(cfg, ss.get_token(), id1, err));
    CHECK(id1.device_id == "1234567890");
    CHECK(id1.install_id == "9876543210");
    CHECK(reqCount.load() == 1);

    {
        std::scoped_lock lock(mu);
        CHECK(observedTarget.find("req_id=") != std::string::npos);
        CHECK(observedTarget.find("tt_data=a") != std::string::npos);
        CHECK(observedContentType == "application/octet-stream;tt-data=a");
        CHECK(observedBody.value("magic_tag", "") == "ss_app_log");
        CHECK(observedBody["header"].value("aid", 0) == kAid);
        CHECK(observedBody["header"].value("app_name", "") == "oime_windows");
        CHECK(observedBody["header"].value("app_version", "") == "1.2.2");
        CHECK(observedBody["header"].value("device_platform", "") == "windows");
    }

    struct stat st{};
    REQUIRE(::stat(credPath.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);

    // Second call must hit cache without contacting server
    DeviceIdentity id2;
    REQUIRE(ensureDeviceIdentity(cfg, ss.get_token(), id2, err));
    CHECK(id2.device_id == id1.device_id);
    CHECK(id2.install_id == id1.install_id);
    CHECK(reqCount.load() == 1);

    // Zero ID response must fail
    returnZero.store(true);
    DoubaoImeConfig badCfg = cfg;
    badCfg.identityPath = tmp.path() / "bad_credentials.json";
    DeviceIdentity id3;
    CHECK_FALSE(ensureDeviceIdentity(badCfg, ss.get_token(), id3, err));

    serverThread.request_stop();
    serverThread.join();
    std::scoped_lock lock(mu);
    REQUIRE(serverErr.empty());
}
