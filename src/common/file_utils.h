#pragma once

#include <chrono>
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>
#include <sys/types.h>

#include "common/fd.h"

namespace fcitx::dictation {

/// Returns $XDG_CACHE_HOME, falling back to $HOME/.cache or temp directory.
std::filesystem::path xdgCacheDir();

/// Reads an entire file into out as binary/text bytes.
bool readTextFile(const std::filesystem::path &path, std::string &out,
                  std::string &error);

/// Atomically writes content to path via mkstemp + fchmod + fsync + rename.
bool writeFileAtomic(const std::filesystem::path &path,
                     std::string_view content, mode_t mode, std::string &error);

/// Move-only RAII exclusive advisory lock backed by flock(2).
class FileLock {
public:
    FileLock() noexcept = default;
    ~FileLock() noexcept;

    FileLock(const FileLock &) = delete;
    FileLock &operator=(const FileLock &) = delete;
    FileLock(FileLock &&other) noexcept;
    FileLock &operator=(FileLock &&other) noexcept;

    bool acquire(const std::filesystem::path &lockPath,
                 std::chrono::milliseconds timeout, std::stop_token st,
                 std::string &error);
    void release() noexcept;

private:
    UniqueFd fd_;
};

} // namespace fcitx::dictation
