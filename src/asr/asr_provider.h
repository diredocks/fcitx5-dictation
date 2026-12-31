#pragma once

#include <functional>
#include <memory>
#include <stop_token>

#include "asr/asr_types.h"
#include "common/async_worker.h"
#include "common/ring_buffer.h"

namespace fcitx::dictation {

class AsrProvider {
public:
    virtual ~AsrProvider() = default;
    AsrProvider(const AsrProvider &) = delete;
    AsrProvider &operator=(const AsrProvider &) = delete;
    AsrProvider(AsrProvider &&) = delete;
    AsrProvider &operator=(AsrProvider &&) = delete;

    virtual void start(const AsrSessionParams &params,
                       std::shared_ptr<PcmRingBuffer> audioBuffer,
                       AsrEventCallback callback) = 0;
    virtual void stop() = 0;
    virtual void cancel() = 0;

protected:
    AsrProvider() = default;
};

/// Shared worker/ring-buffer lifecycle base for streaming ASR backends so
/// concrete providers only implement protocol I/O.
class StreamingAsrBase : public AsrProvider {
public:
    explicit StreamingAsrBase(ThreadReaper &reaper);
    ~StreamingAsrBase() override;

    StreamingAsrBase(const StreamingAsrBase &) = delete;
    StreamingAsrBase &operator=(const StreamingAsrBase &) = delete;
    StreamingAsrBase(StreamingAsrBase &&) = delete;
    StreamingAsrBase &operator=(StreamingAsrBase &&) = delete;

    void start(const AsrSessionParams &params,
               std::shared_ptr<PcmRingBuffer> audioBuffer,
               AsrEventCallback callback) final;
    void stop() final;
    void cancel() final;

protected:
    virtual void runSession(const AsrSessionParams &params,
                            PcmRingBuffer &audioBuffer,
                            const AsrEventCallback &callback,
                            std::stop_token st) = 0;

private:
    AsyncWorker worker_;
    std::shared_ptr<PcmRingBuffer> buffer_;
};

using AsrProviderFactory =
    std::function<std::unique_ptr<AsrProvider>(AsrEngine, ThreadReaper &)>;

std::unique_ptr<AsrProvider> createDoubaoImeProvider(ThreadReaper &reaper);
std::unique_ptr<AsrProvider> createWeTypeProvider(ThreadReaper &reaper);
std::unique_ptr<AsrProvider> createQwenImeProvider(ThreadReaper &reaper);
std::unique_ptr<AsrProvider> createBaiduImeProvider(ThreadReaper &reaper);
std::unique_ptr<AsrProvider> createSogouImeProvider(ThreadReaper &reaper);
std::unique_ptr<AsrProvider> createIflytekImeProvider(ThreadReaper &reaper);
std::unique_ptr<AsrProvider> createChatterflyProvider(ThreadReaper &reaper);
std::unique_ptr<AsrProvider> createAgyCliProvider(ThreadReaper &reaper);
std::unique_ptr<AsrProvider> createAsrProvider(AsrEngine engine,
                                               ThreadReaper &reaper);

} // namespace fcitx::dictation
