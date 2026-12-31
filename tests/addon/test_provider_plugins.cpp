#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include <fcitx-config/rawconfig.h>
#include <fcitx/addoninfo.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonmanager.h>
#include <fcitx/instance.h>

#include <fcitx5-dictation/asr_addon.h>
#include <fcitx5-dictation/ring_buffer.h>
#include <fcitx5-dictation/fd.h>

namespace {

void writeAddonDescriptor(const std::filesystem::path &path,
                          const std::string &name, const std::string &libPath,
                          bool onDemand, const std::string &dependency = {}) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path);
    REQUIRE(out.is_open());
    std::string libWithoutExt = libPath;
    if (libWithoutExt.ends_with(".so")) {
        libWithoutExt.resize(libWithoutExt.size() - 3);
    }
    out << "[Addon]\n"
        << "Name=" << name << "\n"
        << "Comment=Test addon\n"
        << "Type=SharedLibrary\n"
        << "Library=" << libWithoutExt << "\n"
        << "Category=Module\n"
        << "Version=0.1.0\n"
        << "OnDemand=" << (onDemand ? "True" : "False") << "\n"
        << "Configurable=True\n";
    if (!dependency.empty()) {
        out << "\n[Addon/Dependencies]\n0=" << dependency << "\n";
    }
}

} // namespace

TEST_CASE("ASR provider plugins load on demand, expose per-plugin privacy "
          "config, and unload safely while active",
          "[addon][plugins]") {
    const char *xdgData = std::getenv("XDG_DATA_HOME");
    const char *xdgCfg = std::getenv("XDG_CONFIG_HOME");
    REQUIRE(xdgData != nullptr);
    REQUIRE(xdgCfg != nullptr);

    const std::filesystem::path addonDir =
        std::filesystem::path(xdgData) / "fcitx5" / "addon";
    const std::filesystem::path confDir =
        std::filesystem::path(xdgCfg) / "fcitx5" / "conf";

    const auto mainConf = addonDir / "dictation.conf";
    const auto mockConf = addonDir / "dictation_asr_mock.conf";

    auto cleanup = fcitx::dictation::makeScopeExit([&] {
        std::error_code ec;
        std::filesystem::remove(mainConf, ec);
        std::filesystem::remove(mockConf, ec);
        std::filesystem::remove(confDir / "dictation_asr_mock.conf", ec);
    });

    writeAddonDescriptor(mainConf, "Dictation", DICTATION_MAIN_ADDON_PATH,
                         false);
    writeAddonDescriptor(mockConf, "Dictation: Mock ASR",
                         DICTATION_MOCK_ADDON_PATH, true, "dictation");

    char arg0[] = "test-plugins";
    char arg1[] = "--disable=all";
    char arg2[] = "--enable=dictation,dictation_asr_mock";
    char *argv[] = {arg0, arg1, arg2, nullptr};
    fcitx::Instance instance(3, argv);
    auto &mgr = instance.addonManager();
    mgr.registerDefaultLoader(nullptr);
    mgr.load({"dictation", "dictation_asr_mock"}, {"all"});

    auto *dictation = mgr.lookupAddon("dictation");
    REQUIRE(dictation != nullptr);

    // On-demand provider plugin must NOT be loaded at startup.
    CHECK(mgr.lookupAddon("dictation_asr_mock") == nullptr);

    // Dynamic config enumeration discovers enabled providers without loading.
    const auto *cfg = dictation->getConfig();
    REQUIRE(cfg != nullptr);
    fcitx::RawConfig desc;
    cfg->dumpDescription(desc);
    CHECK(mgr.lookupAddon("dictation_asr_mock") == nullptr);
    REQUIRE(desc.valueByPath("DictationConfig/Engine/IsEnum") != nullptr);
    CHECK(*desc.valueByPath("DictationConfig/Engine/IsEnum") == "True");
    REQUIRE(desc.valueByPath("DictationConfig/Engine/Enum/0") != nullptr);
    CHECK(*desc.valueByPath("DictationConfig/Engine/Enum/0") ==
          "dictation_asr_mock");
    REQUIRE(desc.valueByPath("DictationConfig/Engine/EnumI18n/0") != nullptr);
    CHECK(*desc.valueByPath("DictationConfig/Engine/EnumI18n/0") == "Mock ASR");

    // Load mock provider on demand and verify per-plugin privacy configuration.
    auto *mock = mgr.addon("dictation_asr_mock", true);
    REQUIRE(mock != nullptr);
    auto initialPrivacy = mock->call<fcitx::IAsrProviderAddon::privacyPolicy>();
    CHECK_FALSE(initialPrivacy.allow_surrounding_text);
    CHECK_FALSE(initialPrivacy.allow_client_program);

    fcitx::RawConfig mockRaw;
    mockRaw.setValueByPath("SendSurroundingText", "True");
    mockRaw.setValueByPath("SendClientProgram", "True");
    mock->setConfig(mockRaw);
    auto updatedPrivacy = mock->call<fcitx::IAsrProviderAddon::privacyPolicy>();
    CHECK(updatedPrivacy.allow_surrounding_text);
    CHECK(updatedPrivacy.allow_client_program);
    CHECK(std::filesystem::exists(confDir / "dictation_asr_mock.conf"));

    // Run a session through the cross-DSO addon interface.
    auto buf = std::make_shared<fcitx::dictation::PcmRingBuffer>();
    std::atomic<bool> sawReady{false};
    std::atomic<bool> sawFinal{false};
    fcitx::dictation::AsrSessionParams params;
    params.session_id = 42;
    REQUIRE(mock->call<fcitx::IAsrProviderAddon::startSession>(
        params, buf, [&](fcitx::dictation::AsrEvent ev) {
            if (ev.kind == fcitx::dictation::AsrEventKind::Ready) {
                sawReady.store(true);
            } else if (ev.kind == fcitx::dictation::AsrEventKind::Final) {
                sawFinal.store(true);
            }
        }));

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    mock->call<fcitx::IAsrProviderAddon::stopSession>(42);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK(sawReady.load());
    CHECK(sawFinal.load());

    // Start another session and unload immediately to test reverse teardown.
    auto activeBuf = std::make_shared<fcitx::dictation::PcmRingBuffer>();
    params.session_id = 43;
    REQUIRE(mock->call<fcitx::IAsrProviderAddon::startSession>(
        params, activeBuf, [](fcitx::dictation::AsrEvent) {}));
    mgr.unload();
}
