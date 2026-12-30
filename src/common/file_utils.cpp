#include "common/file_utils.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <span>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace fcitx::dictation {

namespace {

bool writeAllFd(int fd, std::span<const char> data, std::string &error) {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t n =
            ::write(fd, data.data() + offset, data.size() - offset);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            error = std::string("write failed: ") + std::strerror(errno);
            return false;
        }
        offset += static_cast<std::size_t>(n);
    }
    return true;
}

} // namespace

std::filesystem::path xdgCacheDir() {
    if (const char *xdg = std::getenv("XDG_CACHE_HOME"); xdg && *xdg) {
        return std::filesystem::path(xdg);
    }
    if (const char *home = std::getenv("HOME"); home && *home) {
        return std::filesystem::path(home) / ".cache";
    }
    return std::filesystem::temp_directory_path();
}

bool readTextFile(const std::filesystem::path &path, std::string &out,
                  std::string &error) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        error = "Failed to open file: " + path.string();
        return false;
    }
    out.assign((std::istreambuf_iterator<char>(in)),
               std::istreambuf_iterator<char>());
    if (!in.good() && !in.eof()) {
        error = "Failed to read file: " + path.string();
        return false;
    }
    return true;
}

bool writeFileAtomic(const std::filesystem::path &path,
                     std::string_view content, mode_t mode,
                     std::string &error) {
    const auto parent = path.parent_path();
    std::error_code ec;
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            error = "Failed to create directory: " + ec.message();
            return false;
        }
    }

    std::string tmpl =
        (parent / (path.filename().string() + ".tmp.XXXXXX")).string();
    const int rawFd = ::mkstemp(tmpl.data());
    if (rawFd < 0) {
        error = std::string("mkstemp failed: ") + std::strerror(errno);
        return false;
    }
    UniqueFd fd(rawFd);
    auto unlinkGuard = makeScopeExit([&tmpl]() { ::unlink(tmpl.c_str()); });

    ::fchmod(fd.get(), mode);
    if (!writeAllFd(fd.get(), content, error)) {
        return false;
    }
    if (::fsync(fd.get()) != 0) {
        error = std::string("fsync failed: ") + std::strerror(errno);
        return false;
    }
    fd.reset();

    if (::rename(tmpl.c_str(), path.c_str()) != 0) {
        error = std::string("rename failed: ") + std::strerror(errno);
        return false;
    }
    unlinkGuard.dismiss();
    return true;
}

FileLock::~FileLock() noexcept {
    release();
}

FileLock::FileLock(FileLock &&other) noexcept : fd_(std::move(other.fd_)) {}

FileLock &FileLock::operator=(FileLock &&other) noexcept {
    if (this != &other) {
        release();
        fd_ = std::move(other.fd_);
    }
    return *this;
}

bool FileLock::acquire(const std::filesystem::path &lockPath,
                       std::chrono::milliseconds timeout, std::stop_token st,
                       std::string &error) {
    release();
    const auto parent = lockPath.parent_path();
    std::error_code ec;
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            error = "Failed to create lock directory: " + ec.message();
            return false;
        }
    }

    UniqueFd fd(::open(lockPath.c_str(), O_CREAT | O_RDWR, 0600));
    if (!fd) {
        error = std::string("Failed to open lock file: ") + std::strerror(errno);
        return false;
    }
    ::fchmod(fd.get(), 0600);

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (::flock(fd.get(), LOCK_EX | LOCK_NB) != 0) {
        if (errno != EWOULDBLOCK) {
            error = std::string("flock failed: ") + std::strerror(errno);
            return false;
        }
        if (st.stop_requested()) {
            error = "Cancelled while waiting for lock";
            return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            error = "Lock acquisition timed out";
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }

    fd_ = std::move(fd);
    return true;
}

void FileLock::release() noexcept {
    if (fd_) {
        ::flock(fd_.get(), LOCK_UN);
        fd_.reset();
    }
}

} // namespace fcitx::dictation
