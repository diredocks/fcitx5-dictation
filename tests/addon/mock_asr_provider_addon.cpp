#include <memory>
#include <vector>

#include <fcitx-config/configuration.h>
#include <fcitx-config/iniparser.h>
#include <fcitx-config/option.h>
#include <fcitx-utils/standardpaths.h>
#include <fcitx/addonfactory.h>

#include <fcitx5-dictation/asr_addon.h>

namespace {

constexpr const char *kConfigPath = "conf/dictation_asr_mock.conf";

FCITX_CONFIGURATION(
    MockAddonConfig,
    fcitx::Option<bool> sendSurroundingText{this, "SendSurroundingText",
                                            "Send Surrounding Text", false};
    fcitx::Option<bool> sendClientProgram{this, "SendClientProgram",
                                          "Send Client Program Name", false};);

class MockAsrProvider final : public fcitx::dictation::StreamingAsrBase {
public:
    using StreamingAsrBase::StreamingAsrBase;

protected:
    void runSession(const fcitx::dictation::AsrSessionParams &params,
                    fcitx::dictation::PcmRingBuffer &audioBuffer,
                    const fcitx::dictation::AsrEventCallback &callback,
                    std::stop_token st) override {
        if (callback) {
            callback(fcitx::dictation::AsrEvent{
                params.session_id, fcitx::dictation::AsrEventKind::Ready, {}});
        }
        std::vector<int16_t> chunk;
        while (!st.stop_requested()) {
            const auto status = audioBuffer.read(
                chunk, fcitx::dictation::PcmRingBuffer::kFrameSamples10ms * 10,
                st);
            if (status == fcitx::dictation::PcmRingBuffer::ReadStatus::Aborted) {
                return;
            }
            if (status == fcitx::dictation::PcmRingBuffer::ReadStatus::Eof) {
                if (callback) {
                    callback(fcitx::dictation::AsrEvent{
                        params.session_id,
                        fcitx::dictation::AsrEventKind::Final, "mock"});
                }
                return;
            }
        }
    }
};

class MockAsrAddon final : public fcitx::dictation::AsrProviderAddon {
public:
    MockAsrAddon() { reloadConfig(); }

    void reloadConfig() override {
        fcitx::readAsIni(config_, fcitx::StandardPathsType::PkgConfig,
                         kConfigPath);
    }

    void save() override {
        fcitx::safeSaveAsIni(config_, fcitx::StandardPathsType::PkgConfig,
                             kConfigPath);
    }

    const fcitx::Configuration *getConfig() const override { return &config_; }

    void setConfig(const fcitx::RawConfig &raw) override {
        config_.load(raw, true);
        save();
    }

    fcitx::dictation::AsrProviderPrivacy privacyPolicy() const override {
        return fcitx::dictation::AsrProviderPrivacy{
            config_.sendSurroundingText.value(),
            config_.sendClientProgram.value()};
    }

protected:
    std::unique_ptr<fcitx::dictation::AsrProvider>
    createProvider(fcitx::dictation::ThreadReaper &reaper) override {
        return std::make_unique<MockAsrProvider>(reaper);
    }

private:
    MockAddonConfig config_;
};

class MockAsrAddonFactory final : public fcitx::AddonFactory {
public:
    fcitx::AddonInstance *create(fcitx::AddonManager * /*manager*/) override {
        return new MockAsrAddon();
    }
};

} // namespace

FCITX_ADDON_FACTORY_V2_BACKWARDS(dictation_asr_mock, MockAsrAddonFactory)
