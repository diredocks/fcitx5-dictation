#include "asr/doubao/protocol.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <utility>

#include "asr/curl_session.h"

namespace fcitx::voice::doubao {

namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t kMaxFramesPerDrain = 50;

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string buildWsUrl(const DoubaoImeConfig &cfg, const DeviceIdentity &id) {
    UniqueCurl esc = makeCurlEasy();
    std::string url = cfg.wsEndpoint;
    url += (url.find('?') == std::string::npos) ? '?' : '&';
    url += "device_id=" + curlUrlEncode(esc.get(), id.device_id);
    url += "&aid=" + std::to_string(kAid);
    if (!id.install_id.empty()) {
        url += "&iid=" + curlUrlEncode(esc.get(), id.install_id);
    }
    return url;
}

std::string buildStartSessionPayload(const DeviceIdentity &id) {
    return nlohmann::json{
        {"audio_info",
         {{"sample_rate", kOpusSampleRate},
          {"channel", kOpusChannels},
          {"format", "speech_opus"}}},
        {"extra",
         {{"enable_punctuation", true},
          {"enable_asr_twopass", true},
          {"enable_asr_threepass", true},
          {"end_smooth_window_ms", 800},
          {"did", id.device_id},
          {"app_name", "oime"},
          {"app_version", "1.5.1"}}},
    }
        .dump();
}

class DoubaoSession {
public:
    DoubaoSession(const DoubaoImeConfig &cfg, uint64_t sessionId,
                  PcmRingBuffer &audioBuffer, const AsrEventCallback &callback,
                  std::stop_token st)
        : cfg_(cfg),
          sessionId_(sessionId),
          audioBuffer_(audioBuffer),
          callback_(callback),
          st_(st) {}

    ~DoubaoSession() { ws_.closeGracefully(); }

    DoubaoSession(const DoubaoSession &) = delete;
    DoubaoSession &operator=(const DoubaoSession &) = delete;

    void run() {
        if (!connectAndStart()) return;
        waitUntil([this] { return sessionReady_; }, cfg_.sessionReadyTimeoutMs);
        if (!checkHealthy()) return;

        emit(AsrEventKind::Ready);
        if (!streamAudio()) return;

        if (!finalReceived_ && !sendRequest("FinishSession")) return;
        waitUntil([this] { return finalReceived_; }, cfg_.finishGraceMs);
        if (!checkHealthy()) return;

        emit(AsrEventKind::Final, transcript_.latestText());
    }

private:
    bool active() const noexcept {
        return !st_.stop_requested() && !failed_ && !aborted_ && !wsClosed_ &&
               !finalReceived_;
    }

    void emit(AsrEventKind kind, std::string text = {}) {
        if (callback_) callback_(AsrEvent{sessionId_, kind, std::move(text)});
    }

    void fail(std::string message) {
        failed_ = true;
        if (!st_.stop_requested()) emit(AsrEventKind::Error, std::move(message));
    }

    bool checkHealthy() {
        if (st_.stop_requested() || failed_ || aborted_) return false;
        if (wsClosed_ && !finalReceived_) {
            emit(AsrEventKind::Error,
                 "Doubao IME connection closed unexpectedly");
            return false;
        }
        return true;
    }

    bool connectAndStart() {
        std::string error;
        DeviceIdentity identity;
        if (!ensureDeviceIdentity(cfg_, st_, identity, error)) {
            fail(std::move(error));
            return false;
        }
        if (!encoder_.init(error)) {
            fail(std::move(error));
            return false;
        }

        CurlHeaderList headers;
        headers.append("proto-version: v2");
        headers.append("sdk-version: 2");
        headers.append("x-custom-keepalive: true");

        CurlCommonConfig curlCfg{cfg_.connectTimeoutMs, 0, "", cfg_.noProxy};
        if (!ws_.connect(buildWsUrl(cfg_, identity), headers, curlCfg,
                         cfg_.handshakeTimeoutMs, st_, error)) {
            fail(std::move(error));
            return false;
        }

        taskId_ = generateUuidV4();
        return sendRequest("StartTask") &&
               sendRequest("StartSession", buildStartSessionPayload(identity));
    }

    bool sendRequest(std::string_view event, std::string payload = {},
                     std::vector<uint8_t> audio = {}, int64_t seqId = 0) {
        WsRequest req;
        req.namespace_name = std::string(kNamespace);
        req.event = std::string(event);
        req.task_id = taskId_;
        if (event != "TaskRequest") req.appkey = std::string(kAppKey);
        req.payload = std::move(payload);
        req.audio = std::move(audio);
        req.seq_id = seqId;

        std::string error;
        if (!ws_.sendBinary(serializeWsRequest(req), st_, error)) {
            fail(std::move(error));
            return false;
        }
        return true;
    }

    void handleResponse(const WsResponse &resp) {
        if (!resp.task_id.empty() && resp.task_id != taskId_) return;
        if (resp.event == "Ping") {
            sendRequest("Pong");
            return;
        }
        if (resp.event == "Pong") return;
        if (resp.event == "SessionStarted") {
            sessionReady_ = true;
            return;
        }
        if (resp.event == "SessionFailed" || resp.event == "TaskFailed") {
            failed_ = true;
            emit(AsrEventKind::Error,
                 resp.event + ": " + std::to_string(resp.status_code) + " " +
                     resp.status_text);
            return;
        }
        if (!resp.payload.empty()) {
            sessionReady_ = true;
            if (auto t = transcript_.applyPayload(resp.payload, resp.seq_id)) {
                emit(AsrEventKind::Partial, *t);
            }
        }
        if (resp.event == "SessionFinished" || resp.event == "TaskFinished") {
            finalReceived_ = true;
            if (resp.event != "TaskFinished") sendRequest("FinishTask");
        }
    }

    void drainIncoming() {
        std::string error;
        while (active()) {
            const auto s = ws_.recvNextBinary(rx_, st_, error);
            if (s == CurlWebSocket::RecvStatus::Again) return;
            if (s == CurlWebSocket::RecvStatus::Closed) {
                wsClosed_ = true;
                return;
            }
            if (s == CurlWebSocket::RecvStatus::Error) {
                fail(std::move(error));
                return;
            }
            WsResponse resp;
            std::string parseErr;
            if (parseWsResponse(rx_, resp, parseErr)) handleResponse(resp);
        }
    }

    template <typename Pred>
    void waitUntil(Pred &&pred, int timeoutMs) {
        const auto deadline =
            Clock::now() + std::chrono::milliseconds(timeoutMs);
        while (active() && !pred()) {
            drainIncoming();
            if (!active() || pred()) return;
            const auto left =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - Clock::now())
                    .count();
            if (left <= 0) return;
            ws_.waitSocket(POLLIN,
                           static_cast<int>(std::clamp<int64_t>(left, 1, 50)));
        }
    }

    std::size_t sendAudioBatch(bool &audioEof) {
        std::size_t sent = 0;
        std::string error;
        while (sent < kMaxFramesPerDrain && active()) {
            std::size_t n = 0;
            const auto rs = audioBuffer_.readFrame(
                pcm_, n, st_, std::chrono::milliseconds(0));
            if (rs == PcmRingBuffer::ReadStatus::Aborted) {
                aborted_ = true;
                return sent;
            }
            if (rs == PcmRingBuffer::ReadStatus::Eof) {
                audioEof = true;
                return sent;
            }
            if (rs == PcmRingBuffer::ReadStatus::Timeout) return sent;

            if (n < pcm_.size()) {
                std::fill(pcm_.begin() + static_cast<std::ptrdiff_t>(n),
                          pcm_.end(), int16_t{0});
            }
            if (!encoder_.encode10ms(pcm_, opus_, error)) {
                fail(std::move(error));
                return sent;
            }
            const std::string payload =
                R"({"extra":{},"timestamp_ms":)" + std::to_string(nowMs()) +
                "}";
            if (!sendRequest("TaskRequest", payload, opus_, ++seq_)) {
                return sent;
            }
            ++sent;
        }
        return sent;
    }

    bool streamAudio() {
        bool audioEof = false;
        while (active() && !audioEof) {
            drainIncoming();
            if (!active()) break;

            const std::size_t sent = sendAudioBatch(audioEof);
            if (!active()) break;

            drainIncoming();
            if (active() && !audioEof && sent == 0) {
                ws_.waitSocket(POLLIN, 10);
            }
        }
        return checkHealthy();
    }

    const DoubaoImeConfig &cfg_;
    uint64_t sessionId_ = 0;
    PcmRingBuffer &audioBuffer_;
    const AsrEventCallback &callback_;
    std::stop_token st_;

    OpusFrameEncoder encoder_;
    CurlWebSocket ws_;
    TranscriptState transcript_;
    std::string taskId_;
    int64_t seq_ = 0;
    std::vector<uint8_t> rx_;
    std::vector<uint8_t> opus_;
    std::array<int16_t, kOpusFrameSamples> pcm_{};

    bool sessionReady_ = false;
    bool finalReceived_ = false;
    bool wsClosed_ = false;
    bool failed_ = false;
    bool aborted_ = false;
};

class DoubaoImeProvider final : public StreamingAsrBase {
public:
    DoubaoImeProvider(ThreadReaper &reaper, DoubaoImeConfig config)
        : StreamingAsrBase(reaper), config_(std::move(config)) {}

protected:
    void runSession(const AsrSessionParams &params, PcmRingBuffer &audioBuffer,
                    const AsrEventCallback &callback,
                    std::stop_token st) override {
        DoubaoSession(config_, params.session_id, audioBuffer, callback, st)
            .run();
    }

private:
    DoubaoImeConfig config_;
};

} // namespace

std::unique_ptr<AsrProvider> createDoubaoImeProvider(ThreadReaper &reaper,
                                                     DoubaoImeConfig config) {
    return std::make_unique<DoubaoImeProvider>(reaper, std::move(config));
}

} // namespace fcitx::voice::doubao

namespace fcitx::voice {

std::unique_ptr<AsrProvider> createDoubaoImeProvider(ThreadReaper &reaper) {
    return doubao::createDoubaoImeProvider(reaper, doubao::DoubaoImeConfig{});
}

} // namespace fcitx::voice
