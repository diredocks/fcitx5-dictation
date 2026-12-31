#include <filesystem>
#include <memory>

#include <catch2/catch_test_case_info.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include "support/scoped_temp_dir.h"

namespace fcitx::dictation::test {

class FcitxTestEnvListener : public Catch::EventListenerBase {
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting(Catch::TestRunInfo const &) override {
        cfgDir_ = std::make_unique<ScopedEnvDir>("XDG_CONFIG_HOME",
                                                 "fcitx5_dictation_addon_cfg");
        dataDir_ = std::make_unique<ScopedEnvDir>("XDG_DATA_HOME",
                                                  "fcitx5_dictation_addon_data");
    }

    void testCaseStarting(Catch::TestCaseInfo const &) override {
        if (!cfgDir_) {
            return;
        }
        std::error_code ec;
        std::filesystem::remove(
            cfgDir_->path() / "fcitx5" / "conf" / "dictation.conf", ec);
    }

    void testRunEnded(Catch::TestRunStats const &) override {
        dataDir_.reset();
        cfgDir_.reset();
    }

private:
    std::unique_ptr<ScopedEnvDir> cfgDir_;
    std::unique_ptr<ScopedEnvDir> dataDir_;
};

} // namespace fcitx::dictation::test

CATCH_REGISTER_LISTENER(fcitx::dictation::test::FcitxTestEnvListener)
