#include "asr/doubao/protocol.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <utility>

#include "asr/crypto_utils.h"
#include "asr/curl_session.h"
#include "asr/opus_encoder.h"
#include "common/utf8_utils.h"

namespace fcitx::dictation::doubao {

namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t kMaxFramesPerDrain = 50;
constexpr std::size_t kMaxContextTextBytes = 512;

std::string buildWsUrl(const DoubaoImeConfig &cfg, const DeviceIdentity &id) {
    std::string url = cfg.wsEndpoint;
    url += (url.find('?') == std::string::npos) ? '?' : '&';
    url += "aid=" + std::to_string(kAid);
    url += "&device_id=" + crypto::urlEncodeRfc3986(id.device_id);
    if (!id.install_id.empty()) {
        url += "&iid=" + crypto::urlEncodeRfc3986(id.install_id);
    }
    return url;
}

std::string buildContextBase64(const AsrSessionParams &params) {
    if (!params.has_surrounding_text || params.surrounding_text.empty()) {
        return {};
    }
    std::string clean = sanitizeUtf8(params.surrounding_text);
    if (clean.empty()) {
        return {};
    }
    const std::size_t cut = clampUtf8Boundary(clean, kMaxContextTextBytes);
    clean.resize(cut);
    if (clean.empty()) {
        return {};
    }
    std::size_t cursorPos = params.surrounding_cursor;
    if (cursorPos > clean.size()) {
        cursorPos = clean.size();
    }
    const std::string dataJson =
        nlohmann::json{{"text", clean}, {"cursor_position", cursorPos}}.dump();
    const std::string ctxJson =
        nlohmann::json{{"chat", nlohmann::json::array({{{"data", dataJson}}})}}
            .dump();
    return crypto::base64Encode(crypto::asBytes(ctxJson));
}

std::string buildStartSessionPayload(const DeviceIdentity &id,
                                     const AsrSessionParams &params) {
    nlohmann::json extra = {
        {"app_name", std::string(kAppName)},
        {"app_version", std::string(kAppVersion)},
        {"device_platform", std::string(kDevicePlatform)},
        {"did", id.device_id},
        {"input_mode", "realtime"},
        {"enable_asr_twopass", true},
        {"enable_asr_threepass", true},
        {"use_twopass_retry", true},
        {"enable_asr_format", true},
        {"enable_asr_streaming", true},
        {"enable_text_filter", true},
        {"enable_print_chinese", false},
        {"disable_user_words", false},
        {"join_user_experience_improve_program", false},
        {"remove_space_between_han_num", true},
        {"remove_space_between_han_eng", false},
    };
    const std::string contextB64 = buildContextBase64(params);
    if (!contextB64.empty()) {
        extra["context"] = contextB64;
    }

    return nlohmann::json{
        {"audio_info",
         {{"channel", kOpusChannels},
          {"sample_rate", kOpusSampleRate},
          {"format", "speech_opus"}}},
        {"enable_punctuation", true},
        {"enable_speech_rejection", false},
        {"extra", std::move(extra)},
    }
        .dump();
}

class DoubaoSession {
public:
    DoubaoSession(const DoubaoImeConfig &cfg, const AsrSessionParams &params,
                  PcmRingBuffer &audioBuffer, const AsrEventCallback &callback,
                  std::stop_token st)
        : cfg_(cfg),
          params_(params),
          sessionId_(params.session_id),
          audioBuffer_(audioBuffer),
          callback_(callback),
          st_(std::move(st)) {}

    ~DoubaoSession() { ws_.closeGracefully(); }

    DoubaoSession(const DoubaoSession &) = delete;
    DoubaoSession &operator=(const DoubaoSession &) = delete;
    DoubaoSession(DoubaoSession &&) = delete;
    DoubaoSession &operator=(DoubaoSession &&) = delete;

    void run() {
        if (!connectAndStart()) return;
        state_ = State::Starting;
        phaseDeadline_ =
            Clock::now() + std::chrono::milliseconds(cfg_.sessionReadyTimeoutMs);

        while (!isTerminal()) {
            if (st_.stop_requested()) {
                state_ = State::Cancelled;
                break;
            }
            switch (state_) {
            case State::Starting:
                stepStarting();
                break;
            case State::Streaming:
                stepStreaming();
                break;
            case State::FinishingSession:
                stepFinishingSession();
                break;
            case State::FinishingTask:
                stepFinishingTask();
                break;
            case State::Completed:
            case State::Failed:
            case State::Cancelled:
                break;
            }
        }

        if (state_ == State::Completed) {
            emit(AsrEventKind::Final, transcript_.latestText());
        }
    }

private:
    enum class State {
        Starting,         // StartTask + StartSession sent; awaiting SessionStarted
        Streaming,        // Ready emitted; reading PCM and sending TaskRequest
        FinishingSession, // Audio EOF; FinishSession sent; awaiting SessionFinished
        FinishingTask,    // SessionFinished seen & FinishTask sent; awaiting TaskFinished
        Completed,        // Terminal success; emit Final after loop exits
        Failed,           // Terminal error; Error already emitted
        Cancelled,        // Terminal silent exit (stop_token or buffer abort)
    };

    bool isTerminal() const noexcept {
        return state_ == State::Completed || state_ == State::Failed ||
               state_ == State::Cancelled;
    }

    static int64_t msUntil(Clock::time_point deadline) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   deadline - Clock::now())
            .count();
    }

    void waitForReadable(int timeoutMs) const {
        if (timeoutMs > 0) {
            ws_.waitSocket(POLLIN, timeoutMs);
        }
    }

    void emit(AsrEventKind kind, std::string text = {}) {
        if (callback_) callback_(AsrEvent{sessionId_, kind, std::move(text)});
    }

    void fail(std::string message) {
        if (isTerminal()) return;
        if (st_.stop_requested()) {
            state_ = State::Cancelled;
            return;
        }
        state_ = State::Failed;
        emit(AsrEventKind::Error, std::move(message));
    }

    void enterStreaming() {
        if (state_ != State::Starting) return;
        state_ = State::Streaming;
        emit(AsrEventKind::Ready);
    }

    void enterFinishingSession() {
        if (state_ != State::Streaming) return;
        if (!sendRequest("FinishSession")) return;
        state_ = State::FinishingSession;
        phaseDeadline_ =
            Clock::now() + std::chrono::milliseconds(cfg_.finishGraceMs);
    }

    void enterFinishingTask() {
        if (state_ == State::FinishingTask || isTerminal()) return;
        WsRequest req;
        req.appkey = std::string(kAppKey);
        req.namespace_name = std::string(kNamespace);
        req.event = "FinishTask";
        req.task_id = taskId_;
        std::string error;
        if (!ws_.sendBinary(serializeWsRequest(req), st_, error) ||
            cfg_.finishTaskTimeoutMs <= 0) {
            state_ = State::Completed;
            return;
        }
        state_ = State::FinishingTask;
        phaseDeadline_ =
            Clock::now() + std::chrono::milliseconds(cfg_.finishTaskTimeoutMs);
    }

    void stepStarting() {
        maybeSendPing();
        drainIncoming();
        if (state_ != State::Starting) return;
        const int64_t left = msUntil(phaseDeadline_);
        if (left <= 0) {
            enterStreaming();
        } else {
            waitForReadable(static_cast<int>(std::clamp<int64_t>(left, 1, 50)));
        }
    }

    void stepStreaming() {
        maybeSendPing();
        drainIncoming();
        if (state_ != State::Streaming) return;

        bool audioEof = false;
        const std::size_t sent = sendAudioBatch(audioEof);
        if (state_ != State::Streaming) return;

        drainIncoming();
        if (state_ != State::Streaming) return;

        if (audioEof) {
            enterFinishingSession();
        } else if (sent == 0) {
            waitForReadable(10);
        }
    }

    void stepFinishingSession() {
        maybeSendPing();
        drainIncoming();
        if (state_ != State::FinishingSession) return;
        const int64_t left = msUntil(phaseDeadline_);
        if (left <= 0) {
            state_ = State::Completed;
        } else {
            waitForReadable(static_cast<int>(std::clamp<int64_t>(left, 1, 50)));
        }
    }

    void stepFinishingTask() {
        drainIncoming();
        if (state_ != State::FinishingTask) return;
        const int64_t left = msUntil(phaseDeadline_);
        if (left <= 0) {
            state_ = State::Completed;
        } else {
            waitForReadable(static_cast<int>(std::clamp<int64_t>(left, 1, 50)));
        }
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
        headers.append("proto-version: " + std::string(kProtoVersion));
        headers.append("sdk-version: " + std::string(kSdkVersion));
        headers.append("x-tt-e-k: " + identity.device_id + "+W");
        headers.append("x-tt-e-b: 1");
        headers.append("x-custom-keepalive: true");

        CurlCommonConfig curlCfg{cfg_.connectTimeoutMs, 0, "", cfg_.noProxy};
        if (!ws_.connect(buildWsUrl(cfg_, identity), headers, curlCfg,
                         cfg_.handshakeTimeoutMs, st_, error)) {
            fail(std::move(error));
            return false;
        }

        lastPingAt_ = Clock::now();
        taskId_ = "ime_win_" + crypto::generateUuidV4();
        return sendRequest("StartTask") &&
               sendRequest("StartSession",
                           buildStartSessionPayload(identity, params_));
    }

    bool sendRequest(std::string_view event, std::string payload = {},
                     std::vector<uint8_t> audio = {}, uint64_t seqId = 0) {
        WsRequest req;
        req.appkey = std::string(kAppKey);
        req.namespace_name = std::string(kNamespace);
        req.event = std::string(event);
        req.task_id = taskId_;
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

    void maybeSendPing() {
        if (cfg_.pingIntervalMs <= 0 || isTerminal()) return;
        const auto now = Clock::now();
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(now -
                                                                  lastPingAt_)
                .count();
        if (elapsed < cfg_.pingIntervalMs) return;
        std::string error;
        if (!ws_.sendText("ping", st_, error)) {
            fail(std::move(error));
            return;
        }
        lastPingAt_ = now;
    }

    void handleTextFrame(std::span<const uint8_t> data) {
        const std::string_view sv(reinterpret_cast<const char *>(data.data()),
                                  data.size());
        if (sv == "pong") {
            return;
        }
        if (sv == "ping") {
            std::string error;
            if (!ws_.sendText("pong", st_, error)) {
                fail(std::move(error));
            }
        }
    }

    void handleResponse(const WsResponse &resp) {
        if (!resp.task_id.empty() && resp.task_id != taskId_) return;
        if (resp.event == "TaskStarted" || resp.event == "Pong") {
            return;
        }
        if (resp.event == "Ping") {
            sendRequest("Pong");
            return;
        }
        if (resp.event == "SessionFailed" || resp.event == "TaskFailed") {
            fail(resp.event + ": " + std::to_string(resp.status_code) + " " +
                 resp.status_text);
            return;
        }
        if (resp.status_code != 0 && resp.status_code != kStatusOk) {
            fail((resp.event.empty() ? std::string("ServerError") : resp.event) +
                 ": " + std::to_string(resp.status_code) + " " +
                 resp.status_text);
            return;
        }
        if (resp.event == "SessionStarted") {
            enterStreaming();
        }
        if (!resp.payload.empty()) {
            if (state_ == State::Starting) {
                enterStreaming();
            }
            if (auto t = transcript_.applyPayload(resp.payload)) {
                emit(AsrEventKind::Partial, *t);
            }
        }
        if (resp.event == "SessionFinished") {
            enterFinishingTask();
        } else if (resp.event == "TaskFinished") {
            state_ = State::Completed;
        }
    }

    void drainIncoming() {
        std::string error;
        while (!isTerminal()) {
            if (st_.stop_requested()) {
                state_ = State::Cancelled;
                return;
            }
            CurlWebSocket::FrameType frameType =
                CurlWebSocket::FrameType::Binary;
            const auto s = ws_.recvNextFrame(frameType, rx_, st_, error);
            if (s == CurlWebSocket::RecvStatus::Again) return;
            if (s == CurlWebSocket::RecvStatus::Closed ||
                s == CurlWebSocket::RecvStatus::Error) {
                if (st_.stop_requested()) {
                    state_ = State::Cancelled;
                } else if (state_ == State::FinishingTask) {
                    state_ = State::Completed;
                } else {
                    fail(s == CurlWebSocket::RecvStatus::Closed
                             ? std::string(
                                   "Doubao IME connection closed unexpectedly")
                             : std::move(error));
                }
                return;
            }
            if (frameType == CurlWebSocket::FrameType::Text) {
                handleTextFrame(rx_);
                continue;
            }
            WsResponse resp;
            std::string parseErr;
            if (parseWsResponse(rx_, resp, parseErr)) handleResponse(resp);
        }
    }

    std::size_t sendAudioBatch(bool &audioEof) {
        std::size_t sent = 0;
        std::string error;
        while (sent < kMaxFramesPerDrain && state_ == State::Streaming) {
            std::size_t n = 0;
            const auto rs = audioBuffer_.readFrame(
                pcm_, n, st_, std::chrono::milliseconds(0));
            if (rs == PcmRingBuffer::ReadStatus::Aborted) {
                state_ = State::Cancelled;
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
            if (!encoder_.encodeFrame(pcm_, opus_, error)) {
                fail(std::move(error));
                return sent;
            }
            const std::string payload =
                R"({"extra":{},"timestamp_ms":)" +
                std::to_string(crypto::currentEpochMs()) + "}";
            if (!sendRequest("TaskRequest", payload, opus_, ++seq_)) {
                return sent;
            }
            ++sent;
        }
        return sent;
    }

    const DoubaoImeConfig &cfg_;
    const AsrSessionParams &params_;
    uint64_t sessionId_ = 0;
    PcmRingBuffer &audioBuffer_;
    const AsrEventCallback &callback_;
    std::stop_token st_;

    OpusFrameEncoder encoder_;
    CurlWebSocket ws_;
    TranscriptState transcript_;
    std::string taskId_;
    uint64_t seq_ = 0;
    State state_ = State::Starting;
    Clock::time_point phaseDeadline_;
    Clock::time_point lastPingAt_;
    std::vector<uint8_t> rx_;
    std::vector<uint8_t> opus_;
    std::array<int16_t, kOpusFrameSamples> pcm_{};
};

class DoubaoImeProvider final : public StreamingAsrBase {
public:
    DoubaoImeProvider(ThreadReaper &reaper, DoubaoImeConfig config)
        : StreamingAsrBase(reaper), config_(std::move(config)) {}

protected:
    void runSession(const AsrSessionParams &params, PcmRingBuffer &audioBuffer,
                    const AsrEventCallback &callback,
                    std::stop_token st) override {
        DoubaoSession(config_, params, audioBuffer, callback, st).run();
    }

private:
    DoubaoImeConfig config_;
};

} // namespace

std::unique_ptr<AsrProvider> createDoubaoImeProvider(ThreadReaper &reaper,
                                                     DoubaoImeConfig config) {
    return std::make_unique<DoubaoImeProvider>(reaper, std::move(config));
}

} // namespace fcitx::dictation::doubao

namespace fcitx::dictation {

std::unique_ptr<AsrProvider> createDoubaoImeProvider(ThreadReaper &reaper) {
    return doubao::createDoubaoImeProvider(reaper, doubao::DoubaoImeConfig{});
}

} // namespace fcitx::dictation
