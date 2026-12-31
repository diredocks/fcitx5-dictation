#include "asr/chatterfly/protocol.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "asr/audio_utils.h"
#include "asr/crypto_utils.h"
#include "asr/curl_session.h"
#include "asr/opus_encoder.h"

namespace fcitx::dictation::chatterfly {

namespace {

using Clock = std::chrono::steady_clock;

std::string readEnvOrDefault(const char *name, std::string_view fallback) {
    if (const char *val = std::getenv(name); val && val[0] != '\0') {
        return std::string(val);
    }
    return std::string(fallback);
}

class ChatterflySession {
public:
    ChatterflySession(const ChatterflyConfig &cfg,
                      const AsrSessionParams &params,
                      PcmRingBuffer &audioBuffer,
                      const AsrEventCallback &callback, std::stop_token st)
        : cfg_(cfg),
          sessionId_(params.session_id),
          audioBuffer_(audioBuffer),
          callback_(callback),
          st_(st),
          reader_(audioBuffer, cfg.leadSilenceFrames) {}

    ~ChatterflySession() { ws_.closeGracefully(); }

    void run() {
        const std::string lang =
            cfg_.language.empty()
                ? readEnvOrDefault("CHATTERFLY_LANG", "zh-cmn-Hans-CN")
                : cfg_.language;
        const std::string token =
            cfg_.token.empty() ? readEnvOrDefault("CHATTERFLY_TOKEN", "")
                               : cfg_.token;

        const std::string cfgJson = buildChatterflyConfigJson(lang, token);
        SealedConfig sealed;
        std::string error;
        if (!sealChatterflyConfig(cfgJson, cfg_.pubKeyDer, sealed, error)) {
            emit(AsrEventKind::Error, "Chatterfly " + error);
            return;
        }

        CurlHeaderList headers;
        headers.append("X-Srss-Cipher-Key-Type: 1");
        headers.append("X-Srss-Cipher-Key-Sec: " + sealed.sec);
        headers.append("X-Srss-Cipher-Key-Vec: " + sealed.vec);
        if (!token.empty()) {
            headers.append("Authorization: Bearer " + token);
        }

        CurlCommonConfig curlCfg{cfg_.connectTimeoutMs, 0, "", cfg_.noProxy};
        if (!ws_.connect(cfg_.wsEndpoint, headers, curlCfg,
                         cfg_.handshakeTimeoutMs, st_, error)) {
            if (!st_.stop_requested()) {
                emit(AsrEventKind::Error, "Chatterfly " + error);
            }
            return;
        }

        if (!ws_.sendText(sealed.body, st_, error)) {
            if (!st_.stop_requested()) {
                emit(AsrEventKind::Error, "Chatterfly " + error);
            }
            return;
        }

        emit(AsrEventKind::Ready);

        std::string latestText;
        bool isFinal = false;
        bool transportError = false;
        bool audioEof = false;
        auto idleDeadline =
            Clock::now() + std::chrono::milliseconds(cfg_.idleTimeoutMs);
        Clock::time_point finishDeadline = Clock::time_point::max();
        std::array<int16_t, kOpusFrameSamples> pcm{};
        std::vector<uint8_t> pcmBytes;

        auto handleRx = [&](std::span<const uint8_t> rx) -> bool {
            idleDeadline =
                Clock::now() + std::chrono::milliseconds(cfg_.idleTimeoutMs);
            const std::string_view sv(
                reinterpret_cast<const char *>(rx.data()), rx.size());
            std::string parsedText;
            bool finalFlag = false;
            std::string appErr;
            if (!parseChatterflyResponse(sv, parsedText, finalFlag, appErr)) {
                if (!appErr.empty()) {
                    emit(AsrEventKind::Error, appErr);
                    return false;
                }
                return true;
            }
            if (parsedText != latestText) {
                latestText = std::move(parsedText);
                emit(AsrEventKind::Partial, latestText);
            }
            if (finalFlag) {
                isFinal = true;
            }
            return true;
        };

        auto drainIncoming = [&]() -> bool {
            while (!st_.stop_requested()) {
                CurlWebSocket::FrameType ft = CurlWebSocket::FrameType::Text;
                std::vector<uint8_t> rx;
                const auto s = ws_.recvNextFrame(ft, rx, st_, error);
                if (s == CurlWebSocket::RecvStatus::Again) {
                    return true;
                }
                if (s == CurlWebSocket::RecvStatus::Closed) {
                    transportError = latestText.empty();
                    if (transportError) {
                        error = "Chatterfly connection closed unexpectedly";
                    }
                    return false;
                }
                if (s == CurlWebSocket::RecvStatus::Error) {
                    transportError = true;
                    return false;
                }
                if (!handleRx(rx)) {
                    return false;
                }
                if (isFinal) {
                    return true;
                }
            }
            return false;
        };

        while (!st_.stop_requested() && !isFinal) {
            if (Clock::now() >= idleDeadline) {
                transportError = latestText.empty();
                error = "Chatterfly idle timeout";
                break;
            }
            if (!drainIncoming()) {
                if (st_.stop_requested()) {
                    return;
                }
                if (!transportError) {
                    // Server error was already emitted or closed after text.
                    if (latestText.empty()) {
                        return;
                    }
                }
                break;
            }
            if (isFinal) {
                break;
            }

            if (!audioEof) {
                const auto rs = reader_.readNext20ms(
                    pcm, st_, std::chrono::milliseconds(20));
                if (rs == PcmRingBuffer::ReadStatus::Aborted) {
                    return;
                }
                if (rs == PcmRingBuffer::ReadStatus::Timeout) {
                    continue;
                }
                if (rs == PcmRingBuffer::ReadStatus::Eof) {
                    audioEof = true;
                    if (!ws_.sendText("{}", st_, error)) {
                        transportError = latestText.empty();
                        break;
                    }
                    finishDeadline =
                        Clock::now() +
                        std::chrono::milliseconds(cfg_.finishGraceMs);
                    continue;
                }
                pcmBytes.clear();
                appendPcmLeBytes(pcm, pcmBytes);
                if (!ws_.sendBinary(pcmBytes, st_, error)) {
                    transportError = latestText.empty();
                    break;
                }
            } else {
                const auto left = std::min(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        finishDeadline - Clock::now())
                        .count(),
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        idleDeadline - Clock::now())
                        .count());
                if (left <= 0) {
                    break;
                }
                CurlWebSocket::FrameType ft = CurlWebSocket::FrameType::Text;
                std::vector<uint8_t> rx;
                const auto s = ws_.recvFrameWithTimeout(
                    ft, rx, static_cast<int>(std::min<int64_t>(left, 100)), st_,
                    error);
                if (s == CurlWebSocket::RecvStatus::Again) {
                    continue;
                }
                if (s == CurlWebSocket::RecvStatus::Closed) {
                    break;
                }
                if (s == CurlWebSocket::RecvStatus::Error) {
                    transportError = latestText.empty();
                    break;
                }
                if (!handleRx(rx)) {
                    return;
                }
            }
        }

        if (st_.stop_requested()) {
            return;
        }
        if (transportError && latestText.empty()) {
            emit(AsrEventKind::Error,
                 error.empty() ? std::string("Chatterfly transport error")
                               : std::move(error));
            return;
        }
        emit(AsrEventKind::Final, latestText);
    }

private:
    void emit(AsrEventKind kind, std::string text = {}) {
        if (callback_) {
            callback_(AsrEvent{sessionId_, kind, std::move(text)});
        }
    }

    const ChatterflyConfig &cfg_;
    uint64_t sessionId_ = 0;
    PcmRingBuffer &audioBuffer_;
    const AsrEventCallback &callback_;
    std::stop_token st_;
    PcmFrameReader reader_;
    CurlWebSocket ws_;
};

class ChatterflyProvider final : public StreamingAsrBase {
public:
    ChatterflyProvider(ThreadReaper &reaper, ChatterflyConfig config)
        : StreamingAsrBase(reaper), config_(std::move(config)) {}

protected:
    void runSession(const AsrSessionParams &params, PcmRingBuffer &audioBuffer,
                    const AsrEventCallback &callback,
                    std::stop_token st) override {
        ChatterflySession(config_, params, audioBuffer, callback, st).run();
    }

private:
    ChatterflyConfig config_;
};

} // namespace

std::string buildChatterflyConfigJson(std::string_view language,
                                      std::string_view token) {
    const nlohmann::json dev = {
        {"device_category", "mac"},
        {"device_uuid", crypto::generateRandomHex(16, false)},
        {"device_aid", crypto::generateRandomHex(16, false)},
        {"device_qid", crypto::generateRandomHex(16, false)},
    };
    nlohmann::json config = {
        {"encoding", "LINEAR16"},
        {"language_code", std::string(language)},
        {"model", "default"},
        {"punctuation_mode", "NORMAL_PUNCTUATION"},
        {"convert_number", true},
        {"metadata",
         {{"client_info",
           {{"product_category", "ime"},
            {"product_id", std::string(kProduct)},
            {"product_version", std::string(kProductVersion)}}},
          {"sdk_info",
           {{"sdk_category", "mac"},
            {"sdk_id", "nsrss"},
            {"sdk_version", "1.0.0"}}},
          {"record_device_info", dev},
          {"record_os_info",
           {{"os_category", "mac"}, {"os_id", "mac"}, {"os_version", "14.0"}}},
          {"host_device_info", dev},
          {"host_os_info",
           {{"os_category", "mac"}, {"os_id", "mac"}, {"os_version", "14.0"}}},
          {"user_info", {{"user_category", "normal"}, {"user_id", "0"}}},
          {"audio_info",
           {{"audio_id", crypto::generateRandomHex(16, false)},
            {"audio_slice_id", crypto::generateRandomHex(16, false)}}},
          {"network_info",
           {{"network_type", "wifi"}, {"network_proxy_type", "none"}}},
          {"runtime_info",
           {{"consumer_product_id", std::string(kProduct)},
            {"consumer_purpose", "ime"},
            {"consumer_input_type", "voice"}}}}},
    };
    if (!token.empty()) {
        config["auth_token"] = std::string(token);
    }
    return nlohmann::json{
        {"config", std::move(config)},
        {"interim_results", true},
        {"single_utterance", false},
    }
        .dump();
}

bool sealChatterflyConfig(std::string_view plainJson,
                          std::span<const uint8_t> pubKeyDer,
                          SealedConfig &outSealed, std::string &error) {
    outSealed = SealedConfig{};
    std::array<uint8_t, 32> key{};
    std::array<uint8_t, 16> iv{};
    crypto::randomBytes(key);
    crypto::randomBytes(iv);

    const auto body = crypto::aes256CbcEncrypt(
        key, iv,
        std::span<const uint8_t>(
            reinterpret_cast<const uint8_t *>(plainJson.data()),
            plainJson.size()));

    std::vector<uint8_t> sec;
    if (!crypto::rsaOaepSha256Encrypt(pubKeyDer, key, sec, error)) {
        return false;
    }

    outSealed.body = crypto::base64Encode(body);
    outSealed.sec = crypto::base64Encode(sec);
    outSealed.vec = crypto::base64Encode(iv);
    return true;
}

bool parseChatterflyResponse(std::string_view jsonStr, std::string &outText,
                             bool &outIsFinal, std::string &outError) {
    outText.clear();
    outIsFinal = false;
    outError.clear();

    nlohmann::json v;
    try {
        v = nlohmann::json::parse(jsonStr);
    } catch (...) {
        return false;
    }
    if (!v.is_object()) {
        return false;
    }
    if (auto errIt = v.find("error");
        errIt != v.end() && errIt->is_object()) {
        const int64_t code = errIt->value("code", int64_t{-1});
        const std::string msg = errIt->value("message", "recognition failed");
        outError = "Chatterfly " + msg + " (" + std::to_string(code) + ")";
        return false;
    }

    if (auto resIt = v.find("results");
        resIt != v.end() && resIt->is_array()) {
        for (const auto &r : *resIt) {
            if (!r.is_object()) {
                continue;
            }
            if (r.value("is_final", false)) {
                outIsFinal = true;
            }
            if (auto altIt = r.find("alternatives");
                altIt != r.end() && altIt->is_array() && !altIt->empty() &&
                (*altIt)[0].is_object()) {
                const auto &a0 = (*altIt)[0];
                if (auto tIt = a0.find("transcript");
                    tIt != a0.end() && tIt->is_string()) {
                    outText += tIt->get<std::string>();
                }
            }
        }
    }
    return true;
}

std::unique_ptr<AsrProvider> createChatterflyProvider(ThreadReaper &reaper,
                                                      ChatterflyConfig config) {
    return std::make_unique<ChatterflyProvider>(reaper, std::move(config));
}

} // namespace fcitx::dictation::chatterfly

namespace fcitx::dictation {

std::unique_ptr<AsrProvider> createChatterflyProvider(ThreadReaper &reaper) {
    return chatterfly::createChatterflyProvider(
        reaper, chatterfly::ChatterflyConfig{});
}

} // namespace fcitx::dictation
