#include "asr/ifly/protocol.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "asr/audio_utils.h"
#include "asr/crypto_utils.h"
#include "asr/curl_session.h"
#include "asr/opus_encoder.h"

namespace fcitx::dictation::ifly {

namespace {

using Clock = std::chrono::steady_clock;

class IflySession {
public:
    IflySession(const IflytekImeConfig &cfg, const AsrSessionParams &params,
                PcmRingBuffer &audioBuffer, const AsrEventCallback &callback,
                std::stop_token st)
        : cfg_(cfg),
          sessionId_(params.session_id),
          audioBuffer_(audioBuffer),
          callback_(callback),
          st_(st),
          reader_(audioBuffer, cfg.leadSilenceFrames) {}

    ~IflySession() { ws_.closeGracefully(); }

    void run() {
        const std::string url =
            buildIflyAuthUrl(cfg_.wsScheme, cfg_.host, cfg_.path,
                             crypto::currentHttpGmtDate());
        CurlHeaderList headers;
        CurlCommonConfig curlCfg{cfg_.connectTimeoutMs, 0, "", cfg_.noProxy};
        std::string error;
        if (!ws_.connect(url, headers, curlCfg, cfg_.handshakeTimeoutMs, st_,
                         error)) {
            if (!st_.stop_requested()) {
                emit(AsrEventKind::Error, "iFlytek " + error);
            }
            return;
        }

        emit(AsrEventKind::Ready);

        bool first = true;
        bool isFinal = false;
        std::vector<uint8_t> buf;
        std::array<int16_t, kOpusFrameSamples> pcm{};

        auto handleRx = [&](std::span<const uint8_t> rx) -> bool {
            const std::string_view sv(
                reinterpret_cast<const char *>(rx.data()), rx.size());
            std::string text;
            bool changed = false;
            std::string appErr;
            if (!transcript_.applyJson(sv, text, changed, isFinal, appErr)) {
                emit(AsrEventKind::Error, "iFlytek " + appErr);
                return false;
            }
            if (changed) {
                emit(AsrEventKind::Partial, text);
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
                    return true;
                }
                if (s == CurlWebSocket::RecvStatus::Error) {
                    if (!st_.stop_requested()) {
                        emit(AsrEventKind::Error, std::move(error));
                    }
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
            if (!drainIncoming()) {
                return;
            }
            if (isFinal) {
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
            appendPcmLeBytes(pcm, buf);
            while (buf.size() >= kPcmChunkBytes) {
                const auto chunk =
                    std::span<const uint8_t>(buf.data(), kPcmChunkBytes);
                const std::string frame =
                    buildIflyFrameJson(first ? 0 : 1, chunk, first);
                first = false;
                if (!ws_.sendText(frame, st_, error)) {
                    if (!st_.stop_requested()) {
                        emit(AsrEventKind::Error, std::move(error));
                    }
                    return;
                }
                buf.erase(buf.begin(),
                          buf.begin() +
                              static_cast<std::ptrdiff_t>(kPcmChunkBytes));
            }
        }

        if (st_.stop_requested()) {
            return;
        }

        if (!isFinal && !buf.empty()) {
            const std::string frame =
                buildIflyFrameJson(first ? 0 : 1, buf, first);
            first = false;
            if (!ws_.sendText(frame, st_, error)) {
                if (!st_.stop_requested()) {
                    emit(AsrEventKind::Error, std::move(error));
                }
                return;
            }
            buf.clear();
        }
        if (!isFinal) {
            const std::string endFrame = buildIflyFrameJson(2, {}, first);
            if (!ws_.sendText(endFrame, st_, error)) {
                if (!st_.stop_requested()) {
                    emit(AsrEventKind::Error, std::move(error));
                }
                return;
            }
        }

        const auto deadline =
            Clock::now() + std::chrono::milliseconds(cfg_.finishGraceMs);
        while (!isFinal && !st_.stop_requested() && Clock::now() < deadline) {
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
                if (transcript_.latestText().empty()) {
                    emit(AsrEventKind::Error, std::move(error));
                    return;
                }
                break;
            }
            if (!handleRx(rx)) {
                return;
            }
        }

        if (st_.stop_requested()) {
            return;
        }
        emit(AsrEventKind::Final, transcript_.latestText());
    }

private:
    void emit(AsrEventKind kind, std::string text = {}) {
        if (callback_) {
            callback_(AsrEvent{sessionId_, kind, std::move(text)});
        }
    }

    const IflytekImeConfig &cfg_;
    uint64_t sessionId_ = 0;
    PcmRingBuffer &audioBuffer_;
    const AsrEventCallback &callback_;
    std::stop_token st_;
    PcmFrameReader reader_;
    CurlWebSocket ws_;
    IflyTranscriptState transcript_;
};

class IflytekImeProvider final : public StreamingAsrBase {
public:
    IflytekImeProvider(ThreadReaper &reaper, IflytekImeConfig config)
        : StreamingAsrBase(reaper), config_(std::move(config)) {}

protected:
    void runSession(const AsrSessionParams &params, PcmRingBuffer &audioBuffer,
                    const AsrEventCallback &callback,
                    std::stop_token st) override {
        IflySession(config_, params, audioBuffer, callback, st).run();
    }

private:
    IflytekImeConfig config_;
};

} // namespace

std::string buildIflyAuthUrl(std::string_view scheme, std::string_view host,
                             std::string_view path, std::string_view gmtDate) {
    const std::string origin = "host: " + std::string(host) + "\ndate: " +
                               std::string(gmtDate) + "\nGET " +
                               std::string(path) + " HTTP/1.1";
    const auto mac = crypto::hmacSha256(
        std::span<const uint8_t>(
            reinterpret_cast<const uint8_t *>(kApiSecret.data()),
            kApiSecret.size()),
        std::span<const uint8_t>(
            reinterpret_cast<const uint8_t *>(origin.data()), origin.size()));
    const std::string sig = crypto::base64Encode(mac);
    const std::string authOrigin =
        "api_key=\"" + std::string(kApiKey) +
        "\", algorithm=\"hmac-sha256\", headers=\"host date request-line\", "
        "signature=\"" +
        sig + "\"";
    const std::string auth = crypto::base64Encode(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t *>(authOrigin.data()),
        authOrigin.size()));

    return std::string(scheme) + "://" + std::string(host) + std::string(path) +
           "?authorization=" + crypto::urlEncodeRfc3986(auth) +
           "&date=" + crypto::urlEncodeRfc3986(gmtDate) +
           "&host=" + std::string(host);
}

std::string buildIflyFrameJson(int status, std::span<const uint8_t> pcmBytes,
                               bool isFirst) {
    const std::string audioB64 = crypto::base64Encode(pcmBytes);
    nlohmann::json data = {
        {"status", status},
        {"format", "audio/L16;rate=16000"},
        {"encoding", "raw"},
        {"audio", audioB64},
    };
    if (isFirst) {
        return nlohmann::json{
            {"common", {{"app_id", std::string(kAppId)}}},
            {"business",
             {{"language", "zh_cn"},
              {"domain", "iat"},
              {"accent", "mandarin"},
              {"vad_eos", 3000},
              {"dwa", "wpgs"},
              {"nunum", 1},
              {"ptt", 1}}},
            {"data", std::move(data)},
        }
            .dump();
    }
    return nlohmann::json{{"data", std::move(data)}}.dump();
}

bool IflyTranscriptState::applyJson(std::string_view jsonStr,
                                    std::string &outText, bool &outTextChanged,
                                    bool &outIsFinal, std::string &outError) {
    outText = latestText_;
    outTextChanged = false;
    outIsFinal = false;
    outError.clear();

    nlohmann::json v;
    try {
        v = nlohmann::json::parse(jsonStr);
    } catch (const std::exception &e) {
        outError = std::string("invalid JSON: ") + e.what();
        return false;
    }
    if (!v.is_object()) {
        outError = "invalid response object";
        return false;
    }
    const int64_t code = v.value("code", int64_t{-1});
    if (code != 0) {
        outError = v.value("message", "recognition failed");
        return false;
    }
    if (auto dataIt = v.find("data");
        dataIt != v.end() && dataIt->is_object()) {
        if (dataIt->value("status", int64_t{0}) == 2) {
            outIsFinal = true;
        }
        if (auto resIt = dataIt->find("result");
            resIt != dataIt->end() && resIt->is_object()) {
            const auto &r = *resIt;
            if (auto snIt = r.find("sn");
                snIt != r.end() && snIt->is_number_integer()) {
                const int64_t sn = snIt->get<int64_t>();
                std::string segText;
                if (auto wsIt = r.find("ws");
                    wsIt != r.end() && wsIt->is_array()) {
                    for (const auto &w : *wsIt) {
                        if (!w.is_object()) {
                            continue;
                        }
                        if (auto cwIt = w.find("cw");
                            cwIt != w.end() && cwIt->is_array() &&
                            !cwIt->empty() && (*cwIt)[0].is_object()) {
                            const auto &c0 = (*cwIt)[0];
                            if (auto wStr = c0.find("w");
                                wStr != c0.end() && wStr->is_string()) {
                                segText += wStr->get<std::string>();
                            }
                        }
                    }
                }
                if (r.value("pgs", "") == "rpl") {
                    if (auto rgIt = r.find("rg");
                        rgIt != r.end() && rgIt->is_array() &&
                        rgIt->size() == 2 && (*rgIt)[0].is_number_integer() &&
                        (*rgIt)[1].is_number_integer()) {
                        const int64_t a = (*rgIt)[0].get<int64_t>();
                        const int64_t b = (*rgIt)[1].get<int64_t>();
                        for (auto it = segments_.begin();
                             it != segments_.end();) {
                            if (it->first >= a && it->first <= b) {
                                it = segments_.erase(it);
                            } else {
                                ++it;
                            }
                        }
                    }
                }
                segments_[sn] = std::move(segText);
                std::string joined;
                for (const auto &[k, val] : segments_) {
                    joined += val;
                }
                if (joined != latestText_) {
                    latestText_ = joined;
                    outText = latestText_;
                    outTextChanged = true;
                }
            }
        }
    }
    return true;
}

std::unique_ptr<AsrProvider> createIflytekImeProvider(ThreadReaper &reaper,
                                                      IflytekImeConfig config) {
    return std::make_unique<IflytekImeProvider>(reaper, std::move(config));
}

} // namespace fcitx::dictation::ifly

namespace fcitx::dictation {

std::unique_ptr<AsrProvider> createIflytekImeProvider(ThreadReaper &reaper) {
    return ifly::createIflytekImeProvider(reaper, ifly::IflytekImeConfig{});
}

} // namespace fcitx::dictation
