#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <unistd.h>

namespace fcitx::dictation::test {

class ScopedTempDir {
public:
    explicit ScopedTempDir(std::string_view prefix) {
        static std::atomic<uint64_t> counter{0};
        const auto id = counter.fetch_add(1, std::memory_order_relaxed);
        const auto ns = std::chrono::steady_clock::now()
                            .time_since_epoch()
                            .count();
        std::string name(prefix);
        name += "_";
        name += std::to_string(::getpid());
        name += "_";
        name += std::to_string(id);
        name += "_";
        name += std::to_string(ns);
        path_ = std::filesystem::temp_directory_path() / name;
        std::filesystem::create_directories(path_);
    }

    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    ScopedTempDir(const ScopedTempDir &) = delete;
    ScopedTempDir &operator=(const ScopedTempDir &) = delete;
    ScopedTempDir(ScopedTempDir &&) = delete;
    ScopedTempDir &operator=(ScopedTempDir &&) = delete;

    const std::filesystem::path &path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

class ScopedEnvDir {
public:
    explicit ScopedEnvDir(const char *envName, std::string_view prefix)
        : envName_(envName), dir_(prefix) {
        if (const char *old = std::getenv(envName_)) {
            hadOld_ = true;
            oldValue_ = old;
        }
        ::setenv(envName_, dir_.path().c_str(), 1);
    }

    ~ScopedEnvDir() {
        if (hadOld_) {
            ::setenv(envName_, oldValue_.c_str(), 1);
        } else {
            ::unsetenv(envName_);
        }
    }

    ScopedEnvDir(const ScopedEnvDir &) = delete;
    ScopedEnvDir &operator=(const ScopedEnvDir &) = delete;
    ScopedEnvDir(ScopedEnvDir &&) = delete;
    ScopedEnvDir &operator=(ScopedEnvDir &&) = delete;

    const std::filesystem::path &path() const noexcept { return dir_.path(); }

private:
    const char *envName_;
    ScopedTempDir dir_;
    bool hadOld_ = false;
    std::string oldValue_;
};

} // namespace fcitx::dictation::test
