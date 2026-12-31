#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <fcitx5-dictation/asr_types.h>
#include <fcitx5-dictation/ring_buffer.h>

namespace fcitx {
class AddonInstance;
class AddonManager;
}

namespace fcitx::dictation {

struct DiscoveredAsrProvider {
    std::string id;
    std::string displayName;
};

/// Removes the grouping prefix ("Dictation: " / "听写：") from an addon's
/// display name for concise dropdown labels.
std::string stripProviderDisplayPrefix(std::string_view name);

class AsrProviderHost {
public:
    virtual ~AsrProviderHost() = default;
    AsrProviderHost(const AsrProviderHost &) = delete;
    AsrProviderHost &operator=(const AsrProviderHost &) = delete;
    AsrProviderHost(AsrProviderHost &&) = delete;
    AsrProviderHost &operator=(AsrProviderHost &&) = delete;

    virtual std::vector<DiscoveredAsrProvider> listProviders() const = 0;
    virtual bool queryPrivacy(const std::string &providerId,
                              AsrProviderPrivacy &out,
                              std::string &error) = 0;
    virtual bool startSession(const std::string &providerId,
                              const AsrSessionParams &params,
                              std::shared_ptr<PcmRingBuffer> audioBuffer,
                              AsrEventCallback callback,
                              std::string &error) = 0;
    virtual void stopSession(const std::string &providerId,
                             uint64_t sessionId) = 0;
    virtual void cancelSession(const std::string &providerId,
                               uint64_t sessionId) = 0;

protected:
    AsrProviderHost() = default;
};

class FcitxAsrProviderHost final : public AsrProviderHost {
public:
    explicit FcitxAsrProviderHost(fcitx::AddonManager &addonManager);

    std::vector<DiscoveredAsrProvider> listProviders() const override;
    bool queryPrivacy(const std::string &providerId, AsrProviderPrivacy &out,
                      std::string &error) override;
    bool startSession(const std::string &providerId,
                      const AsrSessionParams &params,
                      std::shared_ptr<PcmRingBuffer> audioBuffer,
                      AsrEventCallback callback, std::string &error) override;
    void stopSession(const std::string &providerId,
                     uint64_t sessionId) override;
    void cancelSession(const std::string &providerId,
                       uint64_t sessionId) override;

private:
    fcitx::AddonInstance *loadEnabledProvider(const std::string &providerId,
                                              std::string &error);

    fcitx::AddonManager &addonManager_;
};

} // namespace fcitx::dictation
