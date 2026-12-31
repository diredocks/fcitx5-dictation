#include "asr/doubao/protocol.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <limits>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <sys/stat.h>

#include "asr/crypto_utils.h"
#include "asr/curl_session.h"
#include "common/file_utils.h"

namespace fcitx::dictation::doubao {

namespace {

constexpr std::array<uint8_t, 6> kTtMagic = {0x74, 0x63, 0x05, 0x10, 0x00, 0x00};
constexpr std::array<uint8_t, 64> kTtConst = {
    0x4d, 0xd4, 0xc2, 0xe6, 0xb8, 0x31, 0x62, 0x09, 0x0e, 0x52, 0xb3, 0xc7,
    0xa6, 0x73, 0x3b, 0xa4, 0x1c, 0xb2, 0x46, 0x2b, 0x82, 0x9a, 0xb5, 0x8a,
    0x19, 0x6b, 0x39, 0xdb, 0x57, 0x17, 0x75, 0x24, 0xf4, 0x9b, 0xaf, 0x7f,
    0x08, 0xe8, 0xd6, 0x8d, 0x26, 0xa7, 0x2e, 0x37, 0xc1, 0xa9, 0x5a, 0x2f,
    0x1f, 0x05, 0xa5, 0x18, 0x92, 0xae, 0xf2, 0x94, 0x97, 0x32, 0xb6, 0x2a,
    0x38, 0xaa, 0xdd, 0x58};

bool validNonZero(const std::string &v) { return !v.empty() && v != "0"; }

std::string jsonStr(const nlohmann::json &j, const char *key,
                    const char *fallback = nullptr) {
    for (const char *k : {key, fallback}) {
        if (!k) continue;
        auto it = j.find(k);
        if (it == j.end() || it->is_null()) continue;
        if (it->is_string() && !it->get<std::string>().empty())
            return it->get<std::string>();
        if (it->is_number_unsigned()) return std::to_string(it->get<uint64_t>());
        if (it->is_number_integer()) return std::to_string(it->get<int64_t>());
    }
    return {};
}

bool saveIdentity(const std::filesystem::path &path, const DeviceIdentity &s,
                  std::string &error) {
    nlohmann::json j = {
        {"cdid", s.cdid},
        {"openudid", s.openudid},
        {"clientudid", s.clientudid},
        {"first_install_time", s.first_install_time},
    };
    if (!s.device_id.empty()) j["device_id"] = s.device_id;
    if (!s.install_id.empty()) j["install_id"] = s.install_id;
    return writeFileAtomic(path, j.dump(), 0600, error);
}

bool loadIdentity(const std::filesystem::path &path, DeviceIdentity &out,
                  std::string &error) {
    std::string text;
    if (!readTextFile(path, text, error)) return false;
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(text);
    } catch (const std::exception &e) {
        error = std::string("Invalid credential JSON: ") + e.what();
        return false;
    }
    if (!j.is_object()) {
        error = "Credential cache must be a JSON object";
        return false;
    }
    out.device_id = jsonStr(j, "device_id");
    out.install_id = jsonStr(j, "install_id");
    out.cdid = jsonStr(j, "cdid");
    out.openudid = jsonStr(j, "openudid");
    out.clientudid = jsonStr(j, "clientudid");
    out.first_install_time = j.value("first_install_time", int64_t{0});
    return true;
}

} // namespace

int64_t currentEpochMs() { return crypto::currentEpochMs(); }

std::vector<uint8_t> gzipCompress(std::span<const uint8_t> input) {
    return crypto::gzipCompress(input);
}

std::vector<uint8_t> encodeTtEncrypt(std::span<const uint8_t> gzipBytes,
                                     std::span<const uint8_t> salt) {
    std::array<uint8_t, 32> actualSalt{};
    if (salt.empty()) {
        crypto::randomBytes(actualSalt);
    } else if (salt.size() == 32) {
        std::copy(salt.begin(), salt.end(), actualSalt.begin());
    } else {
        throw std::invalid_argument("ttEncrypt salt must be exactly 32 bytes");
    }

    const auto saltHash = crypto::sha512(actualSalt);
    std::array<uint8_t, 128> keyMat{};
    std::copy(saltHash.begin(), saltHash.end(), keyMat.begin());
    std::copy(kTtConst.begin(), kTtConst.end(), keyMat.begin() + 64);
    const auto derived = crypto::sha512(keyMat);

    const auto payloadHash = crypto::sha512(gzipBytes);
    std::vector<uint8_t> plain(payloadHash.begin(), payloadHash.end());
    plain.insert(plain.end(), gzipBytes.begin(), gzipBytes.end());

    std::array<uint8_t, 16> key{};
    std::array<uint8_t, 16> iv{};
    std::copy_n(derived.data(), 16, key.begin());
    std::copy_n(derived.data() + 16, 16, iv.begin());
    const auto cipher = crypto::aes128CbcEncrypt(key, iv, plain);

    std::vector<uint8_t> out(kTtMagic.begin(), kTtMagic.end());
    out.insert(out.end(), actualSalt.begin(), actualSalt.end());
    out.insert(out.end(), cipher.begin(), cipher.end());
    return out;
}

std::string base64Encode(std::span<const uint8_t> data) {
    return crypto::base64Encode(data);
}

std::filesystem::path defaultIdentityPath() {
    return xdgCacheDir() / "fcitx5-dictation/doubaoime/credentials.json";
}

std::string generateGuestDeviceId() {
    constexpr uint64_t kMin = 1000000000000000ULL;
    constexpr uint64_t kRange = 9000000000000000ULL;
    uint64_t raw = 0;
    crypto::randomBytes(
        std::span<uint8_t>(reinterpret_cast<uint8_t *>(&raw), sizeof(raw)));
    const uint64_t did = kMin + (raw % kRange);
    return std::to_string(did);
}

bool isValidDeviceId(std::string_view id) noexcept {
    if (id.empty() || id == "0") {
        return false;
    }
    uint64_t val = 0;
    constexpr uint64_t kMaxInt64 =
        static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
    for (char ch : id) {
        if (!std::isdigit(static_cast<unsigned char>(ch))) {
            return false;
        }
        const uint64_t digit = static_cast<uint64_t>(ch - '0');
        if (val > (kMaxInt64 - digit) / 10) {
            return false;
        }
        val = val * 10 + digit;
    }
    return val > 0;
}

std::string generateRandomHex(std::size_t numBytes) {
    return crypto::generateRandomHex(numBytes, false);
}

std::string generateUuidV4() { return crypto::generateUuidV4(); }

std::string buildRegistrationPayloadJson(const DeviceIdentity &state,
                                         std::string_view reqId,
                                         int64_t timestampMs) {
    return nlohmann::json{
        {"magic_tag", "ss_app_log"},
        {"_gen_time", timestampMs},
        {"header",
         {{"aid", kAid},
          {"app_name", std::string(kAppName)},
          {"channel", "official"},
          {"app_version", std::string(kAppVersion)},
          {"device_platform", std::string(kDevicePlatform)},
          {"os", "Windows"},
          {"os_version", "10.0.22631"},
          {"language", "zh"},
          {"timezone", 8},
          {"tz_name", "Asia/Shanghai"},
          {"tz_offset", 28800},
          {"openudid", state.openudid},
          {"clientudid", state.clientudid},
          {"cdid", state.cdid},
          {"req_id", std::string(reqId)},
          {"apk_first_install_time", state.first_install_time}}},
    }
        .dump();
}

bool registerDeviceHttp(const DeviceIdentity &state, const DoubaoImeConfig &cfg,
                        std::stop_token st, std::string &outDeviceId,
                        std::string &outInstallId, std::string &error) {
    const std::string reqId = generateUuidV4();
    const std::string rawJson =
        buildRegistrationPayloadJson(state, reqId, currentEpochMs());

    std::vector<uint8_t> encrypted;
    try {
        encrypted = encodeTtEncrypt(gzipCompress(std::span<const uint8_t>(
            reinterpret_cast<const uint8_t *>(rawJson.data()), rawJson.size())));
    } catch (const std::exception &e) {
        error = std::string("ttEncrypt failed: ") + e.what();
        return false;
    }

    std::string target = cfg.registrationUrl;
    target += (target.find('?') == std::string::npos) ? '?' : '&';
    target += "req_id=" + reqId + "&tt_data=a";

    CurlCommonConfig curlCfg{cfg.connectTimeoutMs, cfg.registrationTimeoutMs,
                             "", cfg.noProxy};
    CurlHeaderList headers;
    headers.append("Content-Type: application/octet-stream;tt-data=a");
    headers.append("Expect:");

    HttpPostResult http;
    if (!curlHttpPost(target, encrypted, headers, curlCfg, st, http, error)) {
        return false;
    }
    if (http.statusCode < 200 || http.statusCode >= 300) {
        error = "Device registration HTTP error: " +
                std::to_string(http.statusCode);
        return false;
    }

    nlohmann::json resp;
    try {
        resp = nlohmann::json::parse(http.body);
    } catch (const std::exception &e) {
        error = std::string("Invalid registration response JSON: ") + e.what();
        return false;
    }
    if (!resp.is_object()) {
        error = "Registration response must be a JSON object";
        return false;
    }

    const std::string did = jsonStr(resp, "device_id_str", "device_id");
    const std::string iid = jsonStr(resp, "install_id_str", "install_id");
    if (!validNonZero(did) || !validNonZero(iid)) {
        error =
            "Registration did not return nonzero device and installation IDs";
        return false;
    }
    outDeviceId = did;
    outInstallId = iid;
    return true;
}

bool ensureDeviceIdentity(const DoubaoImeConfig &cfg, std::stop_token st,
                          DeviceIdentity &out, std::string &error) {
    const std::filesystem::path path =
        cfg.identityPath.empty() ? defaultIdentityPath() : cfg.identityPath;
    FileLock lock;
    if (!lock.acquire(path.string() + ".lock", std::chrono::seconds(10), st,
                      error)) {
        return false;
    }

    DeviceIdentity state;
    std::error_code ec;
    if (std::filesystem::exists(path, ec) && !ec) {
        if (!loadIdentity(path, state, error)) return false;
    } else {
        state.openudid = generateRandomHex(10);
        state.clientudid = generateUuidV4();
        state.cdid = generateUuidV4();
        state.first_install_time = currentEpochMs();
    }

    if (!state.device_id.empty()) {
        if (!isValidDeviceId(state.device_id)) {
            error = "Identity cache contains an invalid device_id";
            return false;
        }
        if (cfg.enableDeviceRegistration && !validNonZero(state.install_id)) {
            error = "Identity cache contains an incomplete or zero install_id";
            return false;
        }
        ::chmod(path.c_str(), 0600);
        out = std::move(state);
        return true;
    }

    if (state.cdid.empty() || state.openudid.empty() ||
        state.clientudid.empty() || state.first_install_time <= 0) {
        error = "Identity cache contains an incomplete installation";
        return false;
    }
    if (!cfg.enableDeviceRegistration) {
        state.device_id = generateGuestDeviceId();
        if (!saveIdentity(path, state, error)) return false;
        out = std::move(state);
        return true;
    }
    if (!saveIdentity(path, state, error)) return false;
    if (!registerDeviceHttp(state, cfg, st, state.device_id, state.install_id,
                            error)) {
        return false;
    }
    if (!saveIdentity(path, state, error)) return false;
    out = std::move(state);
    return true;
}

} // namespace fcitx::dictation::doubao
