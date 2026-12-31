#include "asr/baidu/protocol.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "asr/audio_utils.h"
#include "asr/crypto_utils.h"
#include "asr/curl_session.h"
#include "common/fd.h"

namespace fcitx::dictation::baidu {

namespace {

using Clock = std::chrono::steady_clock;

void appendLe32(std::vector<uint8_t> &out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

void appendBe32(std::vector<uint8_t> &out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

uint32_t readLe32(const uint8_t *p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::string toUpperAscii(std::string s) {
    for (char &c : s) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - ('a' - 'A'));
        }
    }
    return s;
}

struct UploadState {
    std::deque<uint8_t> queue;
    bool eof = false;
    bool paused = false;
};

std::size_t uploadReadCallback(char *ptr, std::size_t size, std::size_t nmemb,
                               void *userdata) {
    auto *st = static_cast<UploadState *>(userdata);
    const std::size_t cap = size * nmemb;
    if (!st || cap == 0) {
        return 0;
    }
    if (st->queue.empty()) {
        if (st->eof) {
            return 0;
        }
        st->paused = true;
        return CURL_READFUNC_PAUSE;
    }
    const std::size_t n = std::min(cap, st->queue.size());
    for (std::size_t i = 0; i < n; ++i) {
        ptr[i] = static_cast<char>(st->queue.front());
        st->queue.pop_front();
    }
    return n;
}

struct DownloadState {
    BaiduFrameParser parser;
    std::vector<ParsedFrameUpdate> updates;
};

std::size_t downloadWriteCallback(char *ptr, std::size_t size,
                                  std::size_t nmemb, void *userdata) {
    const std::size_t total = size * nmemb;
    auto *st = static_cast<DownloadState *>(userdata);
    if (!st || !ptr || total == 0) {
        return total;
    }
    st->parser.feed(std::span<const uint8_t>(
                        reinterpret_cast<const uint8_t *>(ptr), total),
                    st->updates);
    return total;
}

class BaiduSession {
public:
    BaiduSession(const BaiduImeConfig &cfg, const AsrSessionParams &params,
                 PcmRingBuffer &audioBuffer, const AsrEventCallback &callback,
                 std::stop_token st)
        : cfg_(cfg),
          sessionId_(params.session_id),
          audioBuffer_(audioBuffer),
          callback_(callback),
          st_(st),
          reader_(audioBuffer, cfg.leadSilenceFrames) {}

    void run() {
        std::string error;
        OpusEncoderConfig opusCfg;
        opusCfg.bitrate = 32000;
        opusCfg.complexity = 10;
        opusCfg.vbr = false;
        if (!encoder_.init(opusCfg, error)) {
            emit(AsrEventKind::Error, std::move(error));
            return;
        }

        const std::string sn = crypto::generateUuidV4();
        const std::string cuid = loadOrCreateCuid(identityPath());

        UniqueCurlMulti multi = makeCurlMulti();
        UniqueCurl down = makeCurlEasy();
        UniqueCurl up = makeCurlEasy();
        if (!multi || !down || !up) {
            emit(AsrEventKind::Error, "Failed to initialize libcurl handles");
            return;
        }

        CurlCommonConfig curlCfg{cfg_.connectTimeoutMs, 0, "", cfg_.noProxy,
                                 true, true};
        applyCurlCommonConfig(down.get(), curlCfg);
        applyCurlCommonConfig(up.get(), curlCfg);

        const std::string downUrl = cfg_.baseUrl + "/down?sn=" + sn;
        const std::string upUrl = cfg_.baseUrl + "/up?sn=" + sn;

        CurlHeaderList downHeaders;
        downHeaders.append("Content-Type: text/json");
        downHeaders.append("Accept-Encoding: identity");
        downHeaders.append("Expect:");

        CurlHeaderList upHeaders;
        upHeaders.append("Content-Type: application/octet-stream");
        upHeaders.append("Transfer-Encoding: chunked");
        upHeaders.append("Expect:");

        DownloadState downState;
        curl_easy_setopt(down.get(), CURLOPT_URL, downUrl.c_str());
        curl_easy_setopt(down.get(), CURLOPT_HTTPHEADER, downHeaders.get());
        curl_easy_setopt(down.get(), CURLOPT_POST, 1L);
        curl_easy_setopt(down.get(), CURLOPT_POSTFIELDS, "");
        curl_easy_setopt(down.get(), CURLOPT_POSTFIELDSIZE, 0L);
        curl_easy_setopt(down.get(), CURLOPT_WRITEFUNCTION,
                         downloadWriteCallback);
        curl_easy_setopt(down.get(), CURLOPT_WRITEDATA, &downState);

        UploadState upState;
        const auto startPkt = buildStartPacket(sn, cuid);
        static constexpr std::string_view kRealtimeLog =
            R"({"realtime-log":"INPUT&a1&13.3.16.2&0&com.baidu.input"})";
        const auto logPkt = wrapBaiduPacket(
            5, std::span<const uint8_t>(
                   reinterpret_cast<const uint8_t *>(kRealtimeLog.data()),
                   kRealtimeLog.size()));
        upState.queue.insert(upState.queue.end(), startPkt.begin(),
                             startPkt.end());
        upState.queue.insert(upState.queue.end(), logPkt.begin(), logPkt.end());

        curl_easy_setopt(up.get(), CURLOPT_URL, upUrl.c_str());
        curl_easy_setopt(up.get(), CURLOPT_HTTPHEADER, upHeaders.get());
        curl_easy_setopt(up.get(), CURLOPT_POST, 1L);
        curl_easy_setopt(up.get(), CURLOPT_READFUNCTION, uploadReadCallback);
        curl_easy_setopt(up.get(), CURLOPT_READDATA, &upState);

        bool downAdded = false;
        bool upAdded = false;
        auto removeGuard = makeScopeExit([&]() {
            if (downAdded) {
                curl_multi_remove_handle(multi.get(), down.get());
            }
            if (upAdded) {
                curl_multi_remove_handle(multi.get(), up.get());
            }
        });

        curl_multi_add_handle(multi.get(), down.get());
        downAdded = true;
        curl_multi_add_handle(multi.get(), up.get());
        upAdded = true;

        emit(AsrEventKind::Ready);

        auto enqueueUp = [&](std::span<const uint8_t> bytes) {
            if (bytes.empty()) {
                return;
            }
            upState.queue.insert(upState.queue.end(), bytes.begin(),
                                 bytes.end());
            if (upState.paused) {
                upState.paused = false;
                curl_easy_pause(up.get(), CURLPAUSE_SEND_CONT);
            }
        };

        std::vector<uint8_t> batch;
        std::size_t batchFrames = 0;
        bool firstAudioPkt = true;
        bool audioEof = false;
        bool done = false;
        bool downDone = false;
        bool upDone = false;
        std::string serverErr;
        std::string transportErr;
        std::string latestText;
        Clock::time_point finishDeadline = Clock::time_point::max();
        std::array<int16_t, kOpusFrameSamples> pcm{};
        std::vector<uint8_t> opusFrame;

        auto flushBatch = [&]() {
            if (batch.empty()) {
                return;
            }
            std::vector<uint8_t> payload;
            payload.reserve((firstAudioPkt ? 4 : 0) + batch.size());
            if (firstAudioPkt) {
                firstAudioPkt = false;
                payload.push_back(0x44);
                payload.push_back(0);
                payload.push_back(0);
                payload.push_back(0);
            }
            payload.insert(payload.end(), batch.begin(), batch.end());
            const auto pkt = wrapBaiduPacket(1, payload);
            enqueueUp(pkt);
            batch.clear();
            batchFrames = 0;
        };

        while (!st_.stop_requested() && !done) {
            if (!audioEof) {
                while (!st_.stop_requested()) {
                    const auto rs = reader_.readNext20ms(
                        pcm, st_, std::chrono::milliseconds(0));
                    if (rs == PcmRingBuffer::ReadStatus::Aborted) {
                        return;
                    }
                    if (rs == PcmRingBuffer::ReadStatus::Timeout) {
                        break;
                    }
                    if (rs == PcmRingBuffer::ReadStatus::Eof) {
                        audioEof = true;
                        flushBatch();
                        enqueueUp(wrapBaiduPacket(9, {}));
                        enqueueUp(wrapBaiduPacket(7, {}));
                        upState.eof = true;
                        if (upState.paused) {
                            upState.paused = false;
                            curl_easy_pause(up.get(), CURLPAUSE_SEND_CONT);
                        }
                        finishDeadline =
                            Clock::now() +
                            std::chrono::milliseconds(cfg_.finishGraceMs);
                        break;
                    }
                    if (!encodeBaiduOpusFrame(encoder_, pcm, opusFrame,
                                              error)) {
                        emit(AsrEventKind::Error, std::move(error));
                        return;
                    }
                    batch.insert(batch.end(), opusFrame.begin(),
                                 opusFrame.end());
                    ++batchFrames;
                    if (batchFrames >= kPackFrames) {
                        flushBatch();
                    }
                }
            }

            if (st_.stop_requested()) {
                return;
            }

            int stillRunning = 0;
            curl_multi_perform(multi.get(), &stillRunning);

            int msgsLeft = 0;
            while (CURLMsg *msg = curl_multi_info_read(multi.get(), &msgsLeft)) {
                if (msg->msg != CURLMSG_DONE) {
                    continue;
                }
                CURL *easy = msg->easy_handle;
                const CURLcode rc = msg->data.result;
                long statusCode = 0;
                curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &statusCode);

                if (easy == down.get()) {
                    downDone = true;
                    if (rc != CURLE_OK) {
                        transportErr =
                            std::string("Baidu down failed: ") +
                            curl_easy_strerror(rc);
                    } else if (statusCode < 200 || statusCode >= 300) {
                        transportErr = "Baidu down HTTP " +
                                       std::to_string(statusCode);
                    }
                } else if (easy == up.get()) {
                    upDone = true;
                    if (rc != CURLE_OK) {
                        transportErr =
                            std::string("Baidu up failed: ") +
                            curl_easy_strerror(rc);
                    } else if (statusCode < 200 || statusCode >= 300) {
                        transportErr =
                            "Baidu up HTTP " + std::to_string(statusCode);
                    }
                }
            }

            for (const auto &upd : downState.updates) {
                if (upd.hasText && upd.text != latestText) {
                    latestText = upd.text;
                    emit(AsrEventKind::Partial, latestText);
                }
                if (!upd.error.empty() && latestText.empty()) {
                    serverErr = upd.error;
                }
                if (upd.done) {
                    done = true;
                }
            }
            downState.updates.clear();

            if (done) {
                break;
            }
            if (downDone) {
                if (audioEof || !transportErr.empty() || !serverErr.empty()) {
                    break;
                }
            }
            if (audioEof && Clock::now() >= finishDeadline) {
                break;
            }
            if (stillRunning == 0 && downDone && upDone) {
                break;
            }

            curl_multi_poll(multi.get(), nullptr, 0, 20, nullptr);
        }

        if (st_.stop_requested()) {
            return;
        }
        if (!serverErr.empty() && latestText.empty()) {
            emit(AsrEventKind::Error, "Baidu " + serverErr);
            return;
        }
        if (!transportErr.empty() && latestText.empty()) {
            emit(AsrEventKind::Error, transportErr);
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
                   ? defaultProviderIdentityPath("baidu", "identity.json")
                   : cfg_.identityPath;
    }

    static std::string loadOrCreateCuid(const std::filesystem::path &path) {
        nlohmann::json saved;
        if (loadCachedJson(path, saved)) {
            const std::string cuid = saved.value("cuid", "");
            if (!cuid.empty()) {
                return cuid;
            }
        }
        const std::string cuid =
            crypto::generateUuidV4Compact(true) + "|" +
            toUpperAscii(crypto::generateRandomLowerAscii(9));
        std::string err;
        saveCachedJson(path, {{"cuid", cuid}}, err);
        return cuid;
    }

    const BaiduImeConfig &cfg_;
    uint64_t sessionId_ = 0;
    PcmRingBuffer &audioBuffer_;
    const AsrEventCallback &callback_;
    std::stop_token st_;
    PcmFrameReader reader_;
    OpusFrameEncoder encoder_;
};

class BaiduImeProvider final : public StreamingAsrBase {
public:
    BaiduImeProvider(ThreadReaper &reaper, BaiduImeConfig config)
        : StreamingAsrBase(reaper), config_(std::move(config)) {}

protected:
    void runSession(const AsrSessionParams &params, PcmRingBuffer &audioBuffer,
                    const AsrEventCallback &callback,
                    std::stop_token st) override {
        BaiduSession(config_, params, audioBuffer, callback, st).run();
    }

private:
    BaiduImeConfig config_;
};

} // namespace

std::vector<uint8_t> wrapBaiduPacket(uint8_t type,
                                     std::span<const uint8_t> payload) {
    std::vector<uint8_t> v;
    v.reserve(5 + payload.size());
    appendLe32(v, static_cast<uint32_t>(payload.size() + 1));
    v.push_back(type);
    v.insert(v.end(), payload.begin(), payload.end());
    return v;
}

std::vector<uint8_t> buildStartPacket(std::string_view sn,
                                      std::string_view cuid) {
    const std::string raw =
        nlohmann::json{
            {"key", std::string(kKey)},
            {"appid", kPid},
            {"pam", ""},
            {"vp_pam", ""},
            {"wwd", ""},
            {"ctl",
             R"({"s_wake":true,"s_sdk_vad_mode":1,"s_link_switch":"ws"})"},
            {"cuid", std::string(cuid)},
            {"sdk_vad_mode", 0},
            {"pfm", ""},
            {"ver", std::string(kVersion)},
            {"use_mapping", 0},
            {"map_multi_info", ""},
            {"pid", kPid},
            {"smr", 16000},
            {"trig", 0},
            {"enable_combined_tts", 1},
            {"sn", std::string(sn)},
            {"lsn", std::string(sn)},
            {"rgn_id", ""},
            {"app", std::string(kApp)},
            {"offline_auth_ctrl", 0},
            {"cid", 0},
            {"prop_list", nlohmann::json::array({10005})},
            {"debug", 0},
            {"msn", std::string(sn)},
            {"crt", 0},
            {"dep", R"({"pkg":"com.apple.mobilenotes"})"},
            {"cookie", ""},
            {"masr", 0},
            {"midx", 1},
            {"fun", 537198592},
        }
            .dump(2);

    const auto rawSpan = std::span<const uint8_t>(
        reinterpret_cast<const uint8_t *>(raw.data()), raw.size());
    const auto deflated = crypto::rawDeflateCompress(rawSpan, Z_BEST_COMPRESSION);
    const uint32_t crc = crypto::crc32Checksum(rawSpan);

    std::vector<uint8_t> payload;
    payload.reserve(10 + deflated.size() + 8);
    payload.push_back('u');
    payload.push_back('{');
    static constexpr std::array<uint8_t, 8> kHdr = {8, 0, 0, 0, 0, 0, 0, 3};
    payload.insert(payload.end(), kHdr.begin(), kHdr.end());
    payload.insert(payload.end(), deflated.begin(), deflated.end());
    appendLe32(payload, crc);
    appendLe32(payload, static_cast<uint32_t>(raw.size()));
    return wrapBaiduPacket(0, payload);
}

bool encodeBaiduOpusFrame(OpusFrameEncoder &encoder,
                          std::span<const int16_t> pcm,
                          std::vector<uint8_t> &out, std::string &error) {
    out.clear();
    std::vector<uint8_t> opus;
    uint32_t finalRange = 0;
    if (!encoder.encodeFrameWithFinalRange(pcm, opus, finalRange, error)) {
        return false;
    }
    out.reserve(8 + opus.size());
    appendBe32(out, static_cast<uint32_t>(opus.size()));
    appendBe32(out, finalRange);
    out.insert(out.end(), opus.begin(), opus.end());
    return true;
}

void BaiduFrameParser::feed(std::span<const uint8_t> chunk,
                            std::vector<ParsedFrameUpdate> &updates) {
    buf_.insert(buf_.end(), chunk.begin(), chunk.end());
    while (buf_.size() >= 4) {
        const uint32_t n = readLe32(buf_.data());
        if (n == 0 || n > 1000000U || buf_.size() < 4U + n) {
            break;
        }
        const uint8_t typ = buf_[4];
        const std::string_view body(reinterpret_cast<const char *>(buf_.data() + 5),
                                    n - 1);
        if (typ == 243) {
            ParsedFrameUpdate upd;
            upd.done = true;
            updates.push_back(std::move(upd));
        } else if (typ != 244 && !body.empty()) {
            try {
                const auto v = nlohmann::json::parse(body);
                if (v.is_object()) {
                    ParsedFrameUpdate upd;
                    if (auto rIt = v.find("result");
                        rIt != v.end() && rIt->is_object()) {
                        if (auto wIt = rIt->find("word");
                            wIt != rIt->end() && wIt->is_array() &&
                            !wIt->empty() && (*wIt)[0].is_string()) {
                            upd.hasText = true;
                            upd.text = (*wIt)[0].get<std::string>();
                        }
                    }
                    const int64_t errNo = v.value("err_no", int64_t{0});
                    if (errNo != 0) {
                        upd.error = v.value("err_msg", "recognition failed");
                        upd.done = true;
                    }
                    if (v.value("result_type", "") ==
                        "TS_RESULT_TYPE_ONEBSET") {
                        upd.done = true;
                    }
                    if (upd.hasText || upd.done || !upd.error.empty()) {
                        updates.push_back(std::move(upd));
                    }
                }
            } catch (...) {
                // Ignore non-JSON frames.
            }
        }
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(4U + n));
    }
}

std::unique_ptr<AsrProvider> createBaiduImeProvider(ThreadReaper &reaper,
                                                    BaiduImeConfig config) {
    return std::make_unique<BaiduImeProvider>(reaper, std::move(config));
}

} // namespace fcitx::dictation::baidu

namespace fcitx::dictation {

std::unique_ptr<AsrProvider> createBaiduImeProvider(ThreadReaper &reaper) {
    return baidu::createBaiduImeProvider(reaper, baidu::BaiduImeConfig{});
}

} // namespace fcitx::dictation
