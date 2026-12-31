#include "asr/wetype/protocol.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <string>
#include <vector>

#include "asr/audio_utils.h"
#include "asr/crypto_utils.h"
#include "asr/curl_session.h"
#include "asr/opus_encoder.h"
#include "asr/protobuf_utils.h"

namespace fcitx::dictation::wetype {

namespace {

using Clock = std::chrono::steady_clock;

std::array<uint8_t, 32> keyFromStr(std::string_view keyStr) {
    std::array<uint8_t, 32> k{};
    const std::size_t n = std::min<std::size_t>(32, keyStr.size());
    std::memcpy(k.data(), keyStr.data(), n);
    return k;
}

std::vector<uint8_t> aesEnc(std::string_view keyStr,
                            std::span<const uint8_t> data) {
    return crypto::aes256EcbEncrypt(keyFromStr(keyStr), data);
}

bool aesDec(std::string_view keyStr, std::span<const uint8_t> cipher,
            std::vector<uint8_t> &out, std::string &error) {
    return crypto::aes256EcbDecrypt(keyFromStr(keyStr), cipher, out, error);
}

class WeTypeSession {
public:
    WeTypeSession(const WeTypeConfig &cfg, const AsrSessionParams &params,
                  PcmRingBuffer &audioBuffer, const AsrEventCallback &callback,
                  std::stop_token st)
        : cfg_(cfg),
          sessionId_(params.session_id),
          audioBuffer_(audioBuffer),
          callback_(callback),
          st_(st),
          reader_(audioBuffer, cfg.leadSilenceFrames) {}

    ~WeTypeSession() { ws_.closeGracefully(); }

    void run() {
        std::string error;
        CurlHeaderList headers;
        headers.append("Sec-WebSocket-Protocol: wxws_pb");
        CurlCommonConfig curlCfg{cfg_.connectTimeoutMs, 0, "", cfg_.noProxy};
        if (!ws_.connect(cfg_.wsEndpoint, headers, curlCfg,
                         cfg_.handshakeTimeoutMs, st_, error)) {
            if (!st_.stop_requested()) {
                emit(AsrEventKind::Error, std::move(error));
            }
            return;
        }

        if (!handshake(error)) {
            if (!st_.stop_requested()) {
                emit(AsrEventKind::Error, std::move(error));
            }
            return;
        }

        OpusEncoderConfig opusCfg;
        opusCfg.bitrate = 64000;
        opusCfg.complexity = 9;
        if (!encoder_.init(opusCfg, error)) {
            emit(AsrEventKind::Error, std::move(error));
            return;
        }

        emit(AsrEventKind::Ready);

        voiceId_ = crypto::generateUuidV4Compact(false);
        std::vector<std::vector<uint8_t>> batch;
        std::array<int16_t, kOpusFrameSamples> pcm{};
        std::vector<uint8_t> opus;

        while (!st_.stop_requested()) {
            const auto rs = reader_.readNext20ms(
                pcm, st_, std::chrono::milliseconds(200));
            if (rs == PcmRingBuffer::ReadStatus::Aborted) {
                return;
            }
            if (rs == PcmRingBuffer::ReadStatus::Timeout) {
                continue;
            }
            if (rs == PcmRingBuffer::ReadStatus::Eof) {
                break;
            }
            if (!encoder_.encodeFrame(pcm, opus, error)) {
                emit(AsrEventKind::Error, std::move(error));
                return;
            }
            batch.push_back(opus);
            if (batch.size() >= kPacketsPerRequest) {
                if (!uploadBatch(batch, false, error)) {
                    if (!st_.stop_requested()) {
                        emit(AsrEventKind::Error, std::move(error));
                    }
                    return;
                }
                batch.clear();
            }
        }

        if (st_.stop_requested()) {
            return;
        }

        if (!uploadBatch(batch, true, error)) {
            if (!st_.stop_requested()) {
                emit(AsrEventKind::Error, std::move(error));
            }
            return;
        }

        int polls = 0;
        const auto deadline =
            Clock::now() + std::chrono::milliseconds(cfg_.finishGraceMs);
        while (!st_.stop_requested() &&
               (needsPoll(cfg_.waitForFinal, polls, recognized_, polished_) &&
                (cfg_.waitForFinal ? (polls < cfg_.maxPolishPolls || !recognized_)
                                   : !recognized_))) {
            if (Clock::now() >= deadline) {
                break;
            }
            const auto sleepLeft = std::min<int64_t>(
                cfg_.pollIntervalMs,
                std::max<int64_t>(
                    0, std::chrono::duration_cast<std::chrono::milliseconds>(
                           deadline - Clock::now())
                           .count()));
            if (sleepLeft > 0) {
                ws_.waitSocket(POLLIN, static_cast<int>(sleepLeft));
            }
            if (st_.stop_requested()) {
                return;
            }
            if (!sendVoice({}, 0, true, error)) {
                if (!st_.stop_requested()) {
                    emit(AsrEventKind::Error, std::move(error));
                }
                return;
            }
            ++polls;
        }

        if (st_.stop_requested()) {
            return;
        }

        const bool usePolished =
            !polished_.empty() && (cfg_.waitForFinal || latestText_.empty());
        emit(AsrEventKind::Final, usePolished ? polished_ : latestText_);
    }

private:
    void emit(AsrEventKind kind, std::string text = {}) {
        if (callback_) {
            callback_(AsrEvent{sessionId_, kind, std::move(text)});
        }
    }

    std::filesystem::path identityPath() const {
        return cfg_.identityPath.empty()
                   ? defaultProviderIdentityPath("wetype", "identity.json")
                   : cfg_.identityPath;
    }

    bool roundtrip(std::string_view path, std::span<const uint8_t> body,
                   uint64_t cmd, std::string_view compress,
                   std::string_view token, Reply &out, std::string &error) {
        const bool isDh = (cmd == kCmdDh);
        const bool isGenUin = (cmd == kCmdUin);
        if (!isDh && !isGenUin) {
            ++taskCounter_;
        }
        const uint64_t taskId = (isDh || isGenUin) ? cmd : taskCounter_;
        const std::string trace = crypto::generateRandomLowerAscii(16);
        const std::string ts = std::to_string(crypto::currentEpochMs());

        const auto frame =
            buildHttpWsFrame(path, body, cmd, compress, token, uin_, taskId,
                             sessionKey_, cfg_.hostHeader, ts, trace);
        if (!ws_.sendBinary(frame, st_, error)) {
            return false;
        }

        const auto deadline =
            Clock::now() + std::chrono::milliseconds(cfg_.roundtripTimeoutMs);
        while (!st_.stop_requested()) {
            const auto left =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - Clock::now())
                    .count();
            if (left <= 0) {
                error = "WeType roundtrip timed out";
                return false;
            }
            CurlWebSocket::FrameType ft = CurlWebSocket::FrameType::Binary;
            std::vector<uint8_t> rx;
            const auto s = ws_.recvFrameWithTimeout(
                ft, rx, static_cast<int>(std::min<int64_t>(left, 200)), st_,
                error);
            if (s == CurlWebSocket::RecvStatus::Again) {
                continue;
            }
            if (s == CurlWebSocket::RecvStatus::Closed) {
                error = "WeType connection closed unexpectedly";
                return false;
            }
            if (s == CurlWebSocket::RecvStatus::Error) {
                return false;
            }
            if (ft == CurlWebSocket::FrameType::Binary) {
                return parseHttpWsReply(rx, out, error);
            }
        }
        error = "Cancelled";
        return false;
    }

    bool requestPost(std::string_view path, std::span<const uint8_t> body,
                     uint64_t cmd, std::string_view token,
                     std::vector<uint8_t> &outBody, std::string &error) {
        Reply r;
        if (!roundtrip(path, body, cmd, "1", token, r, error)) {
            return false;
        }
        if (r.status != 200 || r.body.empty()) {
            error = "WeType " + std::string(path) + " failed with status " +
                    std::to_string(r.status);
            return false;
        }
        outBody = std::move(r.body);
        return true;
    }

    bool exchangeKey(bool needUin, std::string &error) {
        const Keypair kp = secp128r1Keypair();
        pb::Writer req;
        req.str(1, kp.pubHex).str(2, kp.pubHex);
        if (needUin) {
            req.varint(3, 1);
        }
        req.str(4, device_);
        if (!needUin) {
            uint64_t uinNum = 0;
            try {
                uinNum = std::stoull(uin_);
            } catch (...) {
                uinNum = 0;
            }
            req.varint(5, uinNum);
        }
        req.str(7, "").str(8, kDeviceModel).str(9, "");

        const auto encReq = aesEnc(kBootKey, req.data());
        std::vector<uint8_t> respBody;
        if (!requestPost("/oauth_pubkey_v2", encReq, kCmdDh, "", respBody,
                         error)) {
            return false;
        }
        std::vector<uint8_t> plain;
        if (!aesDec(kBootKey, respBody, plain, error)) {
            return false;
        }
        pb::Message msg;
        if (!pb::Message::parse(plain, msg, error)) {
            return false;
        }
        auto serverPub = msg.str(2);
        auto uinTok = msg.str(4);
        if (!serverPub || (needUin && !uinTok)) {
            error = "WeType key exchange response incomplete";
            return false;
        }
        if (!secp128r1SharedX(kp.priv, *serverPub, sessionKey_, error)) {
            return false;
        }
        serverPub_ = std::move(*serverPub);
        uinToken_ = uinTok.value_or("");
        return true;
    }

    bool registerDevice(std::string &error) {
        uin_ = "0";
        const std::size_t padLen =
            (kDeviceModel.size() < 17) ? (17 - kDeviceModel.size()) : 0;
        const std::string body = "MAC" + std::string(padLen, '0') +
                                 std::string(kDeviceModel) +
                                 crypto::generateRandomLowerAscii(12);
        const std::string sigInput = body + std::string(kSignKey);
        const std::string sig = crypto::hexEncode(
            crypto::md5(std::span<const uint8_t>(
                reinterpret_cast<const uint8_t *>(sigInput.data()),
                sigInput.size())),
            true);
        device_ = body + sig;

        if (!exchangeKey(true, error)) {
            return false;
        }
        pb::Writer req;
        req.str(1, device_).str(2, serverPub_).str(4, uinToken_);
        const auto encReq = aesEnc(sessionKey_, req.data());
        std::vector<uint8_t> respBody;
        if (!requestPost("/gen_uin_v2", encReq, kCmdUin, uinToken_, respBody,
                         error)) {
            return false;
        }
        std::vector<uint8_t> plain;
        if (!aesDec(sessionKey_, respBody, plain, error)) {
            return false;
        }
        pb::Message msg;
        if (!pb::Message::parse(plain, msg, error)) {
            return false;
        }
        const auto issued = msg.varint(2);
        if (!issued || *issued == 0) {
            error = "WeType did not issue a valid UIN";
            return false;
        }
        uin_ = std::to_string(*issued);
        return true;
    }

    bool handshake(std::string &error) {
        Reply tsReply;
        if (!roundtrip("/timestamp", {}, 0, "1", "", tsReply, error)) {
            return false;
        }

        const auto idPath = identityPath();
        nlohmann::json saved;
        std::string savedDevice;
        std::string savedUin;
        bool hasSaved = false;
        if (loadCachedJson(idPath, saved)) {
            savedDevice = saved.value("device", "");
            savedUin = saved.value("uin", "");
            if (!savedDevice.empty() && !savedUin.empty()) {
                hasSaved = true;
                device_ = savedDevice;
                uin_ = savedUin;
                std::string exErr;
                if (!exchangeKey(false, exErr)) {
                    if (!registerDevice(error)) {
                        return false;
                    }
                }
            }
        }
        if (!hasSaved) {
            if (!registerDevice(error)) {
                return false;
            }
        }

        if (!hasSaved || savedDevice != device_ || savedUin != uin_) {
            std::string saveErr;
            saveCachedJson(idPath, {{"device", device_}, {"uin", uin_}},
                           saveErr);
        }

        const auto notifyBody = aesEnc(sessionKey_, {});
        Reply notifyReply;
        return roundtrip("/api_v2", notifyBody, kCmdNotify, "1", "",
                         notifyReply, error);
    }

    bool uploadBatch(std::span<const std::vector<uint8_t>> batch, bool isEnd,
                     std::string &error) {
        ++seq_;
        const auto framed = frameWeTypeOpusBatch(batch, seq_ == 1);
        totalBytes_ += framed.size();
        return sendVoice(framed, seq_, isEnd, error);
    }

    bool sendVoice(std::span<const uint8_t> opus, uint64_t seq, bool isEnd,
                   std::string &error) {
        pb::Writer inner;
        inner.str(2, voiceId_);
        if (!opus.empty()) {
            inner.bytes(4, opus);
        }
        inner.varint(5, 5);
        if (isEnd) {
            inner.varint(6, 1);
        }
        inner.varint(7, seq);
        if (totalBytes_ > 0) {
            inner.varint(11, totalBytes_);
        }
        inner.varint(22, 1).varint(23, 1).varint(24, 1);

        pb::Writer outer;
        outer.msg(1, inner);
        const auto compressed = snappyCompress(outer.data());
        const auto body = aesEnc(sessionKey_, compressed);

        Reply r;
        if (!roundtrip("/api_v2", body, kCmdVoice, "2", "", r, error)) {
            return false;
        }
        if (r.status != 200 || r.body.empty()) {
            error = "WeType voice request failed with status " +
                    std::to_string(r.status);
            return false;
        }
        std::vector<uint8_t> plain;
        if (!aesDec(sessionKey_, r.body, plain, error)) {
            return false;
        }
        auto compIt = r.headers.find("Kb-CompressionType");
        if (compIt == r.headers.end()) {
            compIt = r.headers.find("CompressionType");
        }
        if (compIt != r.headers.end() && compIt->second == "2") {
            std::vector<uint8_t> decomp;
            if (!snappyDecompress(plain, decomp, error)) {
                return false;
            }
            plain = std::move(decomp);
        }

        pb::Message top;
        if (!pb::Message::parse(plain, top, error)) {
            return false;
        }
        pb::Message f;
        const auto innerSpan = top.bytes(1).value_or(std::span<const uint8_t>(plain));
        if (!pb::Message::parse(innerSpan, f, error)) {
            return false;
        }

        const std::string text = f.str(4).value_or("");
        const std::string polished = f.str(14).value_or("");
        const bool rec = (f.varint(5).value_or(0) == 1);
        recognized_ |= (isEnd && rec);
        if (!text.empty() && text != latestText_) {
            latestText_ = text;
            emit(AsrEventKind::Partial, latestText_);
        }
        if (!polished.empty()) {
            polished_ = polished;
        }
        return true;
    }

    const WeTypeConfig &cfg_;
    uint64_t sessionId_ = 0;
    PcmRingBuffer &audioBuffer_;
    const AsrEventCallback &callback_;
    std::stop_token st_;
    PcmFrameReader reader_;
    OpusFrameEncoder encoder_;
    CurlWebSocket ws_;

    uint64_t taskCounter_ = 0;
    std::string uin_ = "0";
    std::string device_;
    std::string sessionKey_;
    std::string serverPub_;
    std::string uinToken_;

    std::string voiceId_;
    std::size_t totalBytes_ = 0;
    uint64_t seq_ = 0;
    std::string latestText_;
    std::string polished_;
    bool recognized_ = false;
};

class WeTypeProvider final : public StreamingAsrBase {
public:
    WeTypeProvider(ThreadReaper &reaper, WeTypeConfig config)
        : StreamingAsrBase(reaper), config_(std::move(config)) {}

protected:
    void runSession(const AsrSessionParams &params, PcmRingBuffer &audioBuffer,
                    const AsrEventCallback &callback,
                    std::stop_token st) override {
        WeTypeSession(config_, params, audioBuffer, callback, st).run();
    }

private:
    WeTypeConfig config_;
};

} // namespace

std::unique_ptr<AsrProvider> createWeTypeProvider(ThreadReaper &reaper,
                                                  WeTypeConfig config) {
    return std::make_unique<WeTypeProvider>(reaper, std::move(config));
}

} // namespace fcitx::dictation::wetype

namespace fcitx::dictation {

std::unique_ptr<AsrProvider> createWeTypeProvider(ThreadReaper &reaper) {
    return wetype::createWeTypeProvider(reaper, wetype::WeTypeConfig{});
}

} // namespace fcitx::dictation
