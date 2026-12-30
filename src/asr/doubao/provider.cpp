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

class DoubaoImeProvider final : public StreamingAsrBase {
public:
    DoubaoImeProvider(ThreadReaper &reaper, DoubaoImeConfig config)
        : StreamingAsrBase(reaper), config_(std::move(config)) {}

protected:
    void runSession(const AsrSessionParams &params, PcmRingBuffer &audioBuffer,
                    const AsrEventCallback &callback,
                    std::stop_token st) override {
        auto emit = [&callback, sid = params.session_id](AsrEventKind kind,
                                                         std::string text = {}) {
            if (callback) callback(AsrEvent{sid, kind, std::move(text)});
        };

        std::string error;
        DeviceIdentity identity;
        if (!ensureDeviceIdentity(config_, st, identity, error)) {
            if (!st.stop_requested()) emit(AsrEventKind::Error, std::move(error));
            return;
        }
        OpusFrameEncoder encoder;
        if (!encoder.init(error)) {
            emit(AsrEventKind::Error, std::move(error));
            return;
        }

        CurlHeaderList headers;
        headers.append("proto-version: v2");
        headers.append("sdk-version: 2");
        headers.append("x-custom-keepalive: true");

        CurlCommonConfig curlCfg{config_.connectTimeoutMs, 0, "",
                                 config_.noProxy};
        CurlWebSocket ws;
        if (!ws.connect(buildWsUrl(config_, identity), headers, curlCfg,
                        config_.handshakeTimeoutMs, st, error)) {
            if (!st.stop_requested()) emit(AsrEventKind::Error, std::move(error));
            return;
        }

        const std::string taskId = generateUuidV4();
        auto sendReq = [&](std::string_view event, std::string payload = {},
                           std::vector<uint8_t> audio = {},
                           int64_t seqId = 0) -> bool {
            WsRequest req;
            req.namespace_name = std::string(kNamespace);
            req.event = std::string(event);
            req.task_id = taskId;
            if (event != "TaskRequest") req.appkey = std::string(kAppKey);
            req.payload = std::move(payload);
            req.audio = std::move(audio);
            req.seq_id = seqId;
            return ws.sendBinary(serializeWsRequest(req), st, error);
        };

        const std::string startPayload =
            nlohmann::json{
                {"audio_info",
                 {{"sample_rate", kOpusSampleRate},
                  {"channel", kOpusChannels},
                  {"format", "speech_opus"}}},
                {"extra",
                 {{"enable_punctuation", true},
                  {"enable_asr_twopass", true},
                  {"enable_asr_threepass", true},
                  {"end_smooth_window_ms", 800},
                  {"did", identity.device_id},
                  {"app_name", "oime"},
                  {"app_version", "1.5.1"}}},
            }
                .dump();
        if (!sendReq("StartTask") || !sendReq("StartSession", startPayload)) {
            if (!st.stop_requested()) emit(AsrEventKind::Error, std::move(error));
            return;
        }

        TranscriptState transcript;
        bool sessionReady = false, finalReceived = false, upstreamError = false;
        bool wsClosed = false, audioEof = false;
        int64_t seq = 0;
        std::vector<uint8_t> rx, opus;
        std::array<int16_t, kOpusFrameSamples> pcm{};

        auto drainIncoming = [&]() -> bool {
            while (!st.stop_requested() && !finalReceived && !upstreamError) {
                const auto s = ws.recvNextBinary(rx, st, error);
                if (s == CurlWebSocket::RecvStatus::Again) return true;
                if (s == CurlWebSocket::RecvStatus::Closed) {
                    wsClosed = true;
                    return false;
                }
                if (s == CurlWebSocket::RecvStatus::Error) {
                    upstreamError = true;
                    emit(AsrEventKind::Error, std::move(error));
                    return false;
                }
                WsResponse resp;
                std::string parseErr;
                if (!parseWsResponse(rx, resp, parseErr)) continue;
                if (!resp.task_id.empty() && resp.task_id != taskId) continue;
                if (resp.event == "Ping") {
                    if (!sendReq("Pong")) {
                        upstreamError = true;
                        if (!st.stop_requested())
                            emit(AsrEventKind::Error, std::move(error));
                        return false;
                    }
                    continue;
                }
                if (resp.event == "Pong") continue;
                if (resp.event == "SessionStarted") {
                    sessionReady = true;
                    continue;
                }
                if (resp.event == "SessionFailed" ||
                    resp.event == "TaskFailed") {
                    upstreamError = true;
                    emit(AsrEventKind::Error,
                         resp.event + ": " + std::to_string(resp.status_code) +
                             " " + resp.status_text);
                    return false;
                }
                if (!resp.payload.empty()) {
                    sessionReady = true;
                    if (auto t =
                            transcript.applyPayload(resp.payload, resp.seq_id)) {
                        emit(AsrEventKind::Partial, *t);
                    }
                }
                if (resp.event == "SessionFinished" ||
                    resp.event == "TaskFinished") {
                    finalReceived = true;
                    if (resp.event != "TaskFinished") sendReq("FinishTask");
                    return true;
                }
            }
            return true;
        };

        // Wait for SessionStarted (with bounded fallback) before flushing
        // pre-connect buffered PCM so the server does not drop opening frames.
        const auto readyDeadline =
            Clock::now() + std::chrono::milliseconds(config_.sessionReadyTimeoutMs);
        while (!sessionReady && !finalReceived && !upstreamError && !wsClosed &&
               !st.stop_requested()) {
            if (!drainIncoming() || sessionReady || finalReceived ||
                upstreamError || st.stop_requested()) {
                break;
            }
            const auto left =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    readyDeadline - Clock::now())
                    .count();
            if (left <= 0) break;
            ws.waitSocket(POLLIN,
                          static_cast<int>(std::clamp<int64_t>(left, 1, 50)));
        }

        if (st.stop_requested() || upstreamError) {
            ws.closeGracefully();
            return;
        }
        if (wsClosed && !finalReceived) {
            ws.closeGracefully();
            emit(AsrEventKind::Error,
                 "Doubao IME connection closed unexpectedly");
            return;
        }

        emit(AsrEventKind::Ready);

        while (!st.stop_requested() && !audioEof && !finalReceived &&
               !upstreamError) {
            if (!drainIncoming() || finalReceived || upstreamError ||
                st.stop_requested()) {
                break;
            }
            std::size_t sent = 0;
            while (sent < kMaxFramesPerDrain && !st.stop_requested() &&
                   !finalReceived && !upstreamError) {
                std::size_t n = 0;
                const auto rs = audioBuffer.readFrame(
                    pcm, n, st, std::chrono::milliseconds(0));
                if (rs == PcmRingBuffer::ReadStatus::Aborted) {
                    ws.closeGracefully();
                    return;
                }
                if (rs == PcmRingBuffer::ReadStatus::Eof) {
                    audioEof = true;
                    break;
                }
                if (rs == PcmRingBuffer::ReadStatus::Timeout) break;
                if (n < pcm.size()) {
                    std::fill(pcm.begin() + static_cast<std::ptrdiff_t>(n),
                              pcm.end(), int16_t{0});
                }
                if (!encoder.encode10ms(pcm, opus, error)) {
                    upstreamError = true;
                    emit(AsrEventKind::Error, std::move(error));
                    break;
                }
                const std::string payload =
                    R"({"extra":{},"timestamp_ms":)" + std::to_string(nowMs()) +
                    "}";
                if (!sendReq("TaskRequest", payload, opus, ++seq)) {
                    upstreamError = true;
                    if (!st.stop_requested())
                        emit(AsrEventKind::Error, std::move(error));
                    break;
                }
                ++sent;
            }
            if (!drainIncoming()) break;
            if (!audioEof && !finalReceived && !upstreamError && sent == 0) {
                ws.waitSocket(POLLIN, 10);
            }
        }

        if (audioEof && !finalReceived && !upstreamError &&
            !st.stop_requested() && !wsClosed) {
            if (!sendReq("FinishSession")) {
                ws.closeGracefully();
                if (!st.stop_requested())
                    emit(AsrEventKind::Error, std::move(error));
                return;
            }
            const auto deadline =
                Clock::now() + std::chrono::milliseconds(config_.finishGraceMs);
            while (!finalReceived && !upstreamError && !st.stop_requested()) {
                if (!drainIncoming() || finalReceived || upstreamError) break;
                const auto left =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        deadline - Clock::now())
                        .count();
                if (left <= 0) break;
                ws.waitSocket(
                    POLLIN,
                    static_cast<int>(std::clamp<int64_t>(left, 1, 50)));
            }
        }

        ws.closeGracefully();
        if (st.stop_requested() || upstreamError) return;
        if (wsClosed && !finalReceived) {
            emit(AsrEventKind::Error,
                 "Doubao IME connection closed unexpectedly");
            return;
        }
        emit(AsrEventKind::Final, transcript.latestText());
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
