#include "asr/qwen/protocol.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <vector>

#include "asr/audio_utils.h"
#include "asr/crypto_utils.h"
#include "asr/curl_session.h"
#include "asr/protobuf_utils.h"

namespace fcitx::dictation::qwen {

namespace {

using Clock = std::chrono::steady_clock;

pb::Writer buildBasePacket(std::string_view route, std::string_view chid,
                           std::string_view sessionId,
                           std::string_view roundId, std::string_view reqtMs) {
    pb::Writer w;
    w.str(1, route)
        .str(2, chid)
        .kv(3, "clt-acs-reqt", reqtMs)
        .kv(4, "roundId", roundId)
        .kv(4, "sessionId", sessionId);
    return w;
}

class QwenSession {
public:
    QwenSession(const QwenImeConfig &cfg, const AsrSessionParams &params,
                PcmRingBuffer &audioBuffer, const AsrEventCallback &callback,
                std::stop_token st)
        : cfg_(cfg),
          sessionIdParam_(params.session_id),
          audioBuffer_(audioBuffer),
          callback_(callback),
          st_(st),
          reader_(audioBuffer, cfg.leadSilenceFrames) {}

    ~QwenSession() { ws_.closeGracefully(); }

    void run() {
        const auto idPath = identityPath();
        const std::string utdid = loadOrCreateUtdid(idPath);
        const std::string chid = crypto::generateUuidV4() + "_1";
        const std::string reqt = std::to_string(crypto::currentEpochMs());
        auth_ = buildQwenAuth(utdid, chid, reqt);

        const std::string url = buildQwenWsUrl(cfg_.wsEndpoint, auth_);
        CurlHeaderList headers;
        headers.append("Cache-Control: no-cache");
        headers.append("User-Agent: " + std::string(kUserAgent));
        headers.append("Origin: " + std::string(kOrigin));
        headers.append("clt-acs-ut: " + crypto::urlEncodeRfc3986(auth_.ut));
        headers.append("clt-acs-ve: " + std::string(kVe));
        headers.appendEmpty("clt-acs-kp");
        headers.append("clt-acs-reqt: " + auth_.reqt);
        headers.append("clt-acs-wsgnver: 1");
        headers.append("clt-acs-request-params: chid");
        headers.append("clt-acs-sign: " + auth_.sign);
        headers.append("clt-acs-caer: tlbe");
        headers.append("x-wpk-reqid: " + auth_.chid);

        std::string error;
        CurlCommonConfig curlCfg{cfg_.connectTimeoutMs, 0, "", cfg_.noProxy};
        if (!ws_.connect(url, headers, curlCfg, cfg_.handshakeTimeoutMs, st_,
                         error)) {
            if (!st_.stop_requested()) {
                std::error_code ec;
                std::filesystem::remove(idPath, ec);
                emit(AsrEventKind::Error, "Qwen " + error);
            }
            return;
        }

        if (!attach(error)) {
            if (!st_.stop_requested()) {
                emit(AsrEventKind::Error, std::move(error));
            }
            return;
        }

        emit(AsrEventKind::Ready);

        std::vector<uint8_t> pcmBytes;
        std::array<int16_t, kOpusFrameSamples> pcm{};
        bool transportError = false;

        while (!st_.stop_requested()) {
            if (!drainIncoming(error)) {
                transportError = true;
                break;
            }
            const auto rs =
                reader_.readNext20ms(pcm, st_, std::chrono::milliseconds(20));
            if (rs == PcmRingBuffer::ReadStatus::Aborted) {
                return;
            }
            if (rs == PcmRingBuffer::ReadStatus::Timeout) {
                continue;
            }
            if (rs == PcmRingBuffer::ReadStatus::Eof) {
                break;
            }
            appendPcmLeBytes(pcm, pcmBytes);
            while (pcmBytes.size() >= kPcmChunkBytes) {
                const auto chunk =
                    std::span<const uint8_t>(pcmBytes.data(), kPcmChunkBytes);
                const auto pkt = buildAsrSendPacket(
                    auth_.chid, qwenSessionId_, roundId_, chunk,
                    std::to_string(crypto::currentEpochMs()));
                if (!ws_.sendBinary(pkt, st_, error)) {
                    transportError = true;
                    break;
                }
                pcmBytes.erase(pcmBytes.begin(),
                               pcmBytes.begin() +
                                   static_cast<std::ptrdiff_t>(kPcmChunkBytes));
            }
            if (transportError) {
                break;
            }
        }

        if (st_.stop_requested()) {
            return;
        }

        if (!transportError) {
            if (!pcmBytes.empty()) {
                pcmBytes.resize(kPcmChunkBytes, 0);
                const auto pkt = buildAsrSendPacket(
                    auth_.chid, qwenSessionId_, roundId_, pcmBytes,
                    std::to_string(crypto::currentEpochMs()));
                if (!ws_.sendBinary(pkt, st_, error)) {
                    transportError = true;
                }
            }
        }
        if (!transportError) {
            const auto donePkt = buildAsrCompletePacket(
                auth_.chid, qwenSessionId_, roundId_,
                std::to_string(crypto::currentEpochMs()));
            if (!ws_.sendBinary(donePkt, st_, error)) {
                transportError = true;
            }
        }

        if (!transportError) {
            const auto deadline =
                Clock::now() + std::chrono::milliseconds(cfg_.finishGraceMs);
            while (!asrDone_ && !st_.stop_requested() &&
                   Clock::now() < deadline) {
                const auto left =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        deadline - Clock::now())
                        .count();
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
                    transportError = true;
                    break;
                }
                handleMessage(rx);
            }
        }

        if (st_.stop_requested()) {
            return;
        }
        if (transportError && latestText_.empty()) {
            emit(AsrEventKind::Error,
                 error.empty() ? std::string("Qwen transport error")
                               : std::move(error));
            return;
        }
        emit(AsrEventKind::Final, latestText_);
    }

private:
    void emit(AsrEventKind kind, std::string text = {}) {
        if (callback_) {
            callback_(AsrEvent{sessionIdParam_, kind, std::move(text)});
        }
    }

    std::filesystem::path identityPath() const {
        return cfg_.identityPath.empty()
                   ? defaultProviderIdentityPath("qwen", "identity.json")
                   : cfg_.identityPath;
    }

    static std::string loadOrCreateUtdid(const std::filesystem::path &path) {
        nlohmann::json saved;
        if (loadCachedJson(path, saved)) {
            const std::string utdid = saved.value("utdid", "");
            if (!utdid.empty()) {
                return utdid;
            }
        }
        const std::string utdid =
            "VK" + crypto::generateUuidV4Compact(true).substr(0, 20);
        std::string err;
        saveCachedJson(path, {{"utdid", utdid}}, err);
        return utdid;
    }

    bool attach(std::string &error) {
        const auto pkt =
            buildAttachPacket(auth_.chid,
                              std::to_string(crypto::currentEpochMs()));
        if (!ws_.sendBinary(pkt, st_, error)) {
            return false;
        }
        const auto deadline =
            Clock::now() + std::chrono::milliseconds(cfg_.attachTimeoutMs);
        while (!st_.stop_requested() && qwenSessionId_.empty()) {
            const auto left =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - Clock::now())
                    .count();
            if (left <= 0) {
                error = "Qwen attach timed out without sessionId";
                return false;
            }
            CurlWebSocket::FrameType ft = CurlWebSocket::FrameType::Text;
            std::vector<uint8_t> rx;
            const auto s = ws_.recvFrameWithTimeout(
                ft, rx, static_cast<int>(std::min<int64_t>(left, 200)), st_,
                error);
            if (s == CurlWebSocket::RecvStatus::Again) {
                continue;
            }
            if (s == CurlWebSocket::RecvStatus::Closed) {
                error = "Qwen connection closed during attach";
                return false;
            }
            if (s == CurlWebSocket::RecvStatus::Error) {
                return false;
            }
            handleMessage(rx);
        }
        return !qwenSessionId_.empty();
    }

    bool drainIncoming(std::string &error) {
        while (!st_.stop_requested()) {
            CurlWebSocket::FrameType ft = CurlWebSocket::FrameType::Text;
            std::vector<uint8_t> rx;
            const auto s = ws_.recvNextFrame(ft, rx, st_, error);
            if (s == CurlWebSocket::RecvStatus::Again) {
                return true;
            }
            if (s == CurlWebSocket::RecvStatus::Closed) {
                error = "Qwen connection closed unexpectedly";
                return false;
            }
            if (s == CurlWebSocket::RecvStatus::Error) {
                return false;
            }
            handleMessage(rx);
        }
        return false;
    }

    void noteSession(const std::string &id, const std::string &round) {
        qwenSessionId_ = id;
        roundId_ = round.empty() ? ("ro_" + id + "_0") : round;
    }

    void handleMessage(std::span<const uint8_t> data) {
        nlohmann::json v;
        try {
            v = nlohmann::json::parse(data.begin(), data.end());
        } catch (...) {
            return;
        }
        if (!v.is_object()) {
            return;
        }
        if (const auto dataIt = v.find("data");
            dataIt != v.end() && dataIt->is_object()) {
            const std::string sid = dataIt->value("sessionId", "");
            if (!sid.empty()) {
                if (qwenSessionId_.empty() ||
                    v.value("route", "") == "/voice_assistant/channel/attach") {
                    noteSession(sid, dataIt->value("roundId", ""));
                }
                const std::string nr = dataIt->value("newRoundId", "");
                if (!nr.empty()) {
                    roundId_ = nr;
                    asrDone_ = true;
                }
            }
        }
        std::string extracted;
        extractQwenTranscript(v, extracted);
        if (!extracted.empty() && extracted != latestText_) {
            latestText_ = std::move(extracted);
            emit(AsrEventKind::Partial, latestText_);
        }
    }

    const QwenImeConfig &cfg_;
    uint64_t sessionIdParam_ = 0;
    PcmRingBuffer &audioBuffer_;
    const AsrEventCallback &callback_;
    std::stop_token st_;
    PcmFrameReader reader_;
    CurlWebSocket ws_;
    QwenAuth auth_;

    std::string qwenSessionId_;
    std::string roundId_;
    std::string latestText_;
    bool asrDone_ = false;
};

class QwenImeProvider final : public StreamingAsrBase {
public:
    QwenImeProvider(ThreadReaper &reaper, QwenImeConfig config)
        : StreamingAsrBase(reaper), config_(std::move(config)) {}

protected:
    void runSession(const AsrSessionParams &params, PcmRingBuffer &audioBuffer,
                    const AsrEventCallback &callback,
                    std::stop_token st) override {
        QwenSession(config_, params, audioBuffer, callback, st).run();
    }

private:
    QwenImeConfig config_;
};

} // namespace

QwenAuth buildQwenAuth(std::string_view utdid, std::string_view chid,
                       std::string_view reqtMs) {
    std::array<uint8_t, 16> key{};
    std::memcpy(key.data(), kAesKey.data(), 16);
    const auto enc = crypto::aes128CbcEncrypt(
        key, key,
        std::span<const uint8_t>(
            reinterpret_cast<const uint8_t *>(utdid.data()), utdid.size()));
    std::vector<uint8_t> packed;
    packed.reserve(2 + enc.size());
    packed.push_back(0x4E);
    packed.push_back(0xA4);
    packed.insert(packed.end(), enc.begin(), enc.end());

    const std::string ut = crypto::base64Encode(packed);
    std::string signInput;
    signInput.append(ut).append(kVe).append(chid).append(reqtMs);
    const auto mac = crypto::hmacSha1(
        std::span<const uint8_t>(
            reinterpret_cast<const uint8_t *>(kHmacKey.data()), kHmacKey.size()),
        std::span<const uint8_t>(
            reinterpret_cast<const uint8_t *>(signInput.data()),
            signInput.size()));
    return QwenAuth{ut, std::string(chid), std::string(reqtMs),
                    "4ea4" + crypto::hexEncode(mac, false)};
}

std::string buildQwenWsUrl(std::string_view baseEndpoint,
                           const QwenAuth &auth) {
    std::string url(baseEndpoint);
    url += (url.find('?') == std::string::npos) ? '?' : '&';
    url += "chid=" + auth.chid;
    url += "&biz_id=ai_qwen_input&from=kkframenew_quark_asr"
           "&uc_param_str=vepffrprsvchut&ut=" +
           crypto::urlEncodeRfc3986(auth.ut);
    url += "&ve=" + std::string(kVe);
    url += "&pf=8002&pr=qwen&fr=mac&sv=release&ch=qianwen-ime";
    return url;
}

std::vector<uint8_t> buildAttachPacket(std::string_view chid,
                                       std::string_view reqtMs) {
    const std::string asrJson =
        nlohmann::json{
            {"body",
             {{"bitDepth", "16"},
              {"channel", "mono"},
              {"format", "pcm"},
              {"maxEndSilence", "180000"},
              {"maxStartSilence", "180000"},
              {"sampleRate", "16000"},
              {"type", "manualStreamStop"}}},
            {"chid", std::string(chid)},
            {"header",
             {{"clt-acs-reqt", std::string(reqtMs)}, {"ai_polish_mode", "off"}}},
            {"param", nlohmann::json::object()},
            {"route", "/app/live/init"},
        }
            .dump();
    const std::string pipeJson =
        nlohmann::json{
            {"biz_data", nlohmann::json::object()},
            {"biz_id", "ai_command"},
            {"chat_client", "native"},
            {"client_tm", std::string(reqtMs)},
            {"endpoint_config", nlohmann::json::object()},
            {"from", "kkframenew_quark_asr"},
            {"scene", "voice_input_assistant"},
            {"ai_polish_mode", "off"},
        }
            .dump();

    pb::Writer w;
    w.str(1, "/voice_assistant/channel/attach")
        .str(2, chid)
        .kv(3, "clt-acs-reqt", reqtMs)
        .kv(5, "asrConfig", asrJson)
        .kv(5, "pipelineContext", pipeJson)
        .kv(5, "trigger", "local_device");
    return std::move(w).take();
}

std::vector<uint8_t> buildAsrSendPacket(std::string_view chid,
                                        std::string_view sessionId,
                                        std::string_view roundId,
                                        std::span<const uint8_t> pcm,
                                        std::string_view reqtMs) {
    pb::Writer audio;
    audio.str(1, "audio").str(2, "pcm").bytes(3, pcm);
    auto w = buildBasePacket("/voice_assistant/channel/asr/send", chid,
                             sessionId, roundId, reqtMs);
    w.kv(5, "streamInputState", "process").msg(6, audio);
    return std::move(w).take();
}

std::vector<uint8_t> buildAsrCompletePacket(std::string_view chid,
                                            std::string_view sessionId,
                                            std::string_view roundId,
                                            std::string_view reqtMs) {
    auto w = buildBasePacket("/voice_assistant/channel/asr/complete", chid,
                             sessionId, roundId, reqtMs);
    return std::move(w).take();
}

void extractQwenTranscript(const nlohmann::json &v, std::string &outText) {
    if (v.is_object()) {
        if (auto contentIt = v.find("content");
            contentIt != v.end() && contentIt->is_object()) {
            if (auto textIt = contentIt->find("text");
                textIt != contentIt->end() && textIt->is_string()) {
                const std::string t = textIt->get<std::string>();
                if (!t.empty()) {
                    outText = t;
                }
            }
        }
        for (const auto &[k, val] : v.items()) {
            if (val.is_string() &&
                (k == "translatedText" || k == "translated_text")) {
                continue;
            }
            extractQwenTranscript(val, outText);
        }
    } else if (v.is_array()) {
        for (const auto &item : v) {
            extractQwenTranscript(item, outText);
        }
    }
}

std::unique_ptr<AsrProvider> createQwenImeProvider(ThreadReaper &reaper,
                                                   QwenImeConfig config) {
    return std::make_unique<QwenImeProvider>(reaper, std::move(config));
}

} // namespace fcitx::dictation::qwen

namespace fcitx::dictation {

std::unique_ptr<AsrProvider> createQwenImeProvider(ThreadReaper &reaper) {
    return qwen::createQwenImeProvider(reaper, qwen::QwenImeConfig{});
}

} // namespace fcitx::dictation
