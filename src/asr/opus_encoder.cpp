#include "asr/opus_encoder.h"

#include <opus.h>
#include <utility>

namespace fcitx::dictation {

namespace {

constexpr std::size_t kMaxOpusPacketBytes = 1275;

} // namespace

void OpusEncoderDeleter::operator()(::OpusEncoder *encoder) const noexcept {
    if (encoder) {
        opus_encoder_destroy(encoder);
    }
}

bool OpusFrameEncoder::init(std::string &error) {
    OpusEncoderConfig cfg;
    cfg.sampleRate = kOpusSampleRate;
    cfg.channels = kOpusChannels;
    cfg.application = OPUS_APPLICATION_AUDIO;
    cfg.bitrate = 32000;
    cfg.vbr = false;
    cfg.set20msFrameDuration = true;
    return init(cfg, error);
}

bool OpusFrameEncoder::init(const OpusEncoderConfig &cfg, std::string &error) {
    encoder_.reset();
    int err = OPUS_OK;
    std::unique_ptr<::OpusEncoder, OpusEncoderDeleter> enc(
        opus_encoder_create(cfg.sampleRate, cfg.channels, cfg.application,
                            &err));
    if (!enc || err != OPUS_OK) {
        error = "Opus encoder creation failed: " + std::to_string(err);
        return false;
    }

    bool ok = opus_encoder_ctl(enc.get(), OPUS_SET_BITRATE(cfg.bitrate)) ==
              OPUS_OK;
    if (ok && cfg.complexity.has_value()) {
        ok = opus_encoder_ctl(enc.get(),
                              OPUS_SET_COMPLEXITY(*cfg.complexity)) == OPUS_OK;
    }
    if (ok && cfg.vbr.has_value()) {
        ok = opus_encoder_ctl(enc.get(), OPUS_SET_VBR(*cfg.vbr ? 1 : 0)) ==
             OPUS_OK;
    }
    if (ok && cfg.set20msFrameDuration) {
        ok = opus_encoder_ctl(
                 enc.get(),
                 OPUS_SET_EXPERT_FRAME_DURATION(OPUS_FRAMESIZE_20_MS)) ==
             OPUS_OK;
    }

    if (!ok) {
        error = "Opus encoder configuration failed";
        return false;
    }
    encoder_ = std::move(enc);
    return true;
}

bool OpusFrameEncoder::encodeFrame(std::span<const int16_t> pcm,
                                   std::vector<uint8_t> &out,
                                   std::string &error) {
    if (!encoder_) {
        error = "Opus encoder is not initialized";
        return false;
    }
    if (pcm.size() != kOpusFrameSamples) {
        error = "Opus frame must contain exactly 320 samples (20 ms)";
        return false;
    }
    out.resize(kMaxOpusPacketBytes);
    const opus_int32 n =
        opus_encode(encoder_.get(), pcm.data(),
                    static_cast<int>(kOpusFrameSamples), out.data(),
                    static_cast<opus_int32>(out.size()));
    if (n < 0) {
        out.clear();
        error = "Opus encoding failed: " + std::to_string(n);
        return false;
    }
    out.resize(static_cast<std::size_t>(n));
    return true;
}

bool OpusFrameEncoder::encodeFrameWithFinalRange(std::span<const int16_t> pcm,
                                                 std::vector<uint8_t> &out,
                                                 uint32_t &finalRange,
                                                 std::string &error) {
    if (!encodeFrame(pcm, out, error)) {
        return false;
    }
    opus_uint32 range = 0;
    if (opus_encoder_ctl(encoder_.get(), OPUS_GET_FINAL_RANGE(&range)) !=
        OPUS_OK) {
        out.clear();
        error = "Opus OPUS_GET_FINAL_RANGE failed";
        return false;
    }
    finalRange = static_cast<uint32_t>(range);
    return true;
}

} // namespace fcitx::dictation
