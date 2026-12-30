#include "asr/asr_provider.h"

#include <vector>

namespace fcitx::voice {

namespace {

/// Step 1 placeholder inheriting StreamingAsrBase so microphone capture,
/// ring-buffer draining, and Classic UI RMS metering work end-to-end.
/// Full Doubao WebSocket + Opus + Protobuf protocol is Step 2.
class DoubaoImeProvider final : public StreamingAsrBase {
public:
    using StreamingAsrBase::StreamingAsrBase;

protected:
    void runSession(const AsrSessionParams &params, PcmRingBuffer &audioBuffer,
                    const AsrEventCallback &callback,
                    std::stop_token st) override {
        if (callback) {
            callback(AsrEvent{params.session_id, AsrEventKind::Ready, {}});
        }
        std::vector<int16_t> chunk;
        while (!st.stop_requested()) {
            const auto status = audioBuffer.read(
                chunk, PcmRingBuffer::kFrameSamples10ms * 10, st);
            if (status == PcmRingBuffer::ReadStatus::Aborted) {
                return;
            }
            if (status == PcmRingBuffer::ReadStatus::Eof) {
                if (callback) {
                    callback(AsrEvent{params.session_id, AsrEventKind::Final, {}});
                }
                return;
            }
        }
    }
};

} // namespace

std::unique_ptr<AsrProvider> createDoubaoImeProvider(ThreadReaper &reaper) {
    return std::make_unique<DoubaoImeProvider>(reaper);
}

} // namespace fcitx::voice
