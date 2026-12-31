#include "asr/sogou/protocol.h"

#include <array>
#include <chrono>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "asr/audio_utils.h"
#include "asr/crypto_utils.h"
#include "asr/curl_session.h"
#include "asr/opus_encoder.h"

namespace fcitx::dictation::sogou {

namespace {

std::string toUpperAscii(std::string s) {
    for (char &c : s) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - ('a' - 'A'));
        }
    }
    return s;
}

class SogouSession {
public:
    SogouSession(const SogouImeConfig &cfg, const AsrSessionParams &params,
                 PcmRingBuffer &audioBuffer, const AsrEventCallback &callback,
                 std::stop_token st)
        : cfg_(cfg),
          sessionId_(params.session_id),
          callback_(callback),
          st_(std::move(st)),
          reader_(audioBuffer, cfg.leadSilenceFrames) {}

    ~SogouSession() = default;
    SogouSession(const SogouSession &) = delete;
    SogouSession &operator=(const SogouSession &) = delete;
    SogouSession(SogouSession &&) = delete;
    SogouSession &operator=(SogouSession &&) = delete;

    void run() {
        std::string error;
        OpusEncoderConfig opusCfg;
        opusCfg.bitrate = 16000;
        opusCfg.complexity = 5;
        if (!encoder_.init(opusCfg, error)) {
            emit(AsrEventKind::Error, std::move(error));
            return;
        }

        const std::string imei = loadOrCreateImei(identityPath());
        const int64_t startMs = crypto::currentEpochMs();
        emit(AsrEventKind::Ready);

        CurlHttpClient httpClient;
        CurlCommonConfig curlCfg{cfg_.connectTimeoutMs, cfg_.requestTimeoutMs,
                                 "", cfg_.noProxy, true, false};
        CurlHeaderList headers;
        headers.append("Expect:");

        std::vector<uint8_t> batch;
        std::vector<uint8_t> opus;
        std::array<int16_t, kOpusFrameSamples> pcm{};
        std::size_t frameCount = 0;
        uint64_t seq = 0;
        std::string latestText;

        auto sendBatch = [&]() -> bool {
            if (batch.empty()) {
                return true;
            }
            const std::string url =
                buildSogouUrl(cfg_.endpointUrl, imei, startMs, seq++,
                              batch.size(), crypto::currentEpochMs());
            static constexpr std::string_view kPrefix = "voice_content=";
            std::vector<uint8_t> body;
            body.reserve(kPrefix.size() + batch.size());
            body.insert(body.end(), kPrefix.begin(), kPrefix.end());
            body.insert(body.end(), batch.begin(), batch.end());
            batch.clear();
            frameCount = 0;

            HttpPostResult res;
            std::string reqErr;
            if (!httpClient.post(url, body, headers, curlCfg, st_, res,
                                 reqErr)) {
                if (!st_.stop_requested()) {
                    emit(AsrEventKind::Error, "Sogou " + reqErr);
                }
                return false;
            }
            if (res.statusCode < 200 || res.statusCode >= 300) {
                emit(AsrEventKind::Error,
                     "Sogou HTTP " + std::to_string(res.statusCode));
                return false;
            }
            std::string parsedText;
            std::string respErr;
            if (!parseSogouResponse(res.body, parsedText, respErr)) {
                if (latestText.empty()) {
                    emit(AsrEventKind::Error, "Sogou " + respErr);
                    return false;
                }
                return true;
            }
            if (!parsedText.empty() && parsedText != latestText) {
                latestText = std::move(parsedText);
                emit(AsrEventKind::Partial, latestText);
            }
            return true;
        };

        while (!st_.stop_requested()) {
            const auto rs =
                reader_.readNext20ms(pcm, st_, std::chrono::milliseconds(200));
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
            const auto wrapped = wrapSogouOpusFrame(opus);
            batch.insert(batch.end(), wrapped.begin(), wrapped.end());
            ++frameCount;
            if (frameCount >= kPackFrames && !sendBatch()) {
                return;
            }
        }

        if (st_.stop_requested()) {
            return;
        }
        if (!sendBatch()) {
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

    std::filesystem::path identityPath() const {
        return cfg_.identityPath.empty()
                   ? defaultProviderIdentityPath("sogou", "identity.json")
                   : cfg_.identityPath;
    }

    static std::string loadOrCreateImei(const std::filesystem::path &path) {
        nlohmann::json saved;
        if (loadCachedJson(path, saved)) {
            const std::string imei = saved.value("imei", "");
            if (!imei.empty()) {
                return imei;
            }
        }
        const std::string imei = toUpperAscii(crypto::generateUuidV4());
        std::string err;
        saveCachedJson(path, {{"imei", imei}}, err);
        return imei;
    }

    const SogouImeConfig &cfg_;
    uint64_t sessionId_ = 0;
    const AsrEventCallback &callback_;
    std::stop_token st_;
    PcmFrameReader reader_;
    OpusFrameEncoder encoder_;
};

class SogouImeProvider final : public StreamingAsrBase {
public:
    SogouImeProvider(ThreadReaper &reaper, SogouImeConfig config)
        : StreamingAsrBase(reaper), config_(std::move(config)) {}

protected:
    void runSession(const AsrSessionParams &params, PcmRingBuffer &audioBuffer,
                    const AsrEventCallback &callback,
                    std::stop_token st) override {
        SogouSession(config_, params, audioBuffer, callback, st).run();
    }

private:
    SogouImeConfig config_;
};

} // namespace

std::vector<uint8_t> wrapSogouOpusFrame(std::span<const uint8_t> opus) {
    std::vector<uint8_t> out;
    out.reserve(8 + opus.size());
    out.push_back('o');
    out.push_back('p');
    out.push_back('u');
    out.push_back('s');
    const auto len = static_cast<uint32_t>(opus.size());
    out.push_back(static_cast<uint8_t>(len & 0xFFu));
    out.push_back(static_cast<uint8_t>((len >> 8u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((len >> 16u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((len >> 24u) & 0xFFu));
    out.insert(out.end(), opus.begin(), opus.end());
    return out;
}

std::string buildSogouUrl(std::string_view baseUrl, std::string_view imei,
                          int64_t startMs, uint64_t seq, std::size_t blobLen,
                          int64_t nowMs) {
    std::string url(baseUrl);
    url += (url.find('?') == std::string::npos) ? '?' : '&';
    url += "area=0&base_no=&cancel=0&imei_no=";
    url += imei;
    url += "&start_time=" + std::to_string(startMs);
    url += "&sequence_no=" + std::to_string(seq);
    url += "&voice_length=" + std::to_string(blobLen);
    url += "&result_amount=5&type_no=" + std::to_string(kTypeNo);
    url += "&v=" + std::to_string(kVersion);
    url += "&package_name=" + std::string(kPackageName);
    url += "&action_type=0&input_type=0&partial=1&token=0&net_type=wifi";
    url += "&action_time=" + std::to_string(nowMs);
    url += "&entry_type=0&contactkey=%7C%7C";
    url += imei;
    url += "%7C%7C&chuosign=0&audio_type=1";
    return url;
}

bool parseSogouResponse(std::string_view jsonBody, std::string &outText,
                        std::string &outError) {
    outText.clear();
    outError.clear();
    nlohmann::json v;
    try {
        v = nlohmann::json::parse(jsonBody);
    } catch (const std::exception &e) {
        outError = std::string("invalid JSON: ") + e.what();
        return false;
    }
    if (!v.is_object()) {
        outError = "invalid response object";
        return false;
    }
    if (auto resIt = v.find("result");
        resIt != v.end() && resIt->is_array() && !resIt->empty() &&
        (*resIt)[0].is_object()) {
        const auto &r0 = (*resIt)[0];
        if (auto vsIt = r0.find("vs");
            vsIt != r0.end() && vsIt->is_array() && !vsIt->empty() &&
            (*vsIt)[0].is_object()) {
            const auto &v0 = (*vsIt)[0];
            if (auto sIt = v0.find("s"); sIt != v0.end() && sIt->is_string()) {
                outText = sIt->get<std::string>();
            }
        }
    }
    const int64_t status = v.value("status", int64_t{0});
    if (status < 0) {
        outError = v.value("message", "recognition failed");
        return false;
    }
    return true;
}

std::unique_ptr<AsrProvider> createSogouImeProvider(ThreadReaper &reaper,
                                                    SogouImeConfig config) {
    return std::make_unique<SogouImeProvider>(reaper, std::move(config));
}

} // namespace fcitx::dictation::sogou

namespace fcitx::dictation {

std::unique_ptr<AsrProvider> createSogouImeProvider(ThreadReaper &reaper) {
    return sogou::createSogouImeProvider(reaper, sogou::SogouImeConfig{});
}

} // namespace fcitx::dictation
