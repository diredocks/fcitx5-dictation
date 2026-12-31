#include "asr/asr_provider.h"

#include <vector>

namespace fcitx::dictation {

namespace {

/// Placeholder provider inheriting StreamingAsrBase until the Antigravity CLI
/// streaming RPC backend is implemented.
class AgyCliProvider final : public StreamingAsrBase {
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

std::unique_ptr<AsrProvider> createAgyCliProvider(ThreadReaper &reaper) {
    return std::make_unique<AgyCliProvider>(reaper);
}

} // namespace fcitx::dictation
