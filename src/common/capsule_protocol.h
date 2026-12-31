#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <fcitx5-dictation/fd.h>

namespace fcitx::dictation {

/// Shared anonymous AF_UNIX SOCK_DGRAM protocol between the Fcitx5 addon
/// (CapsuleProxy) and the Qt6 helper process (fcitx5-dictation-capsule).
inline constexpr std::size_t kCapsuleHeaderSize = 8;
inline constexpr std::size_t kMaxCapsuleTextBytes = 2048;

enum class CapsuleCommandKind : uint8_t {
    Hide = 0,
    Listening = 1,
    Finalizing = 2,
    Error = 3,
    Shutdown = 4,
};

struct CapsuleCommand {
    CapsuleCommandKind kind = CapsuleCommandKind::Hide;
    float rms = 0.0f;
    std::string text;
};

enum class CapsuleEventKind : uint8_t {
    Ready = 0,
    Unsupported = 1,
    RequestStop = 2,
    RequestCancel = 3,
};

struct CapsuleEvent {
    CapsuleEventKind kind = CapsuleEventKind::Ready;
};

bool createDatagramSocketPair(UniqueFd &parentFd, UniqueFd &childFd) noexcept;
bool setFdNonBlocking(int fd, bool nonBlocking) noexcept;
bool setFdCloexec(int fd, bool cloexec) noexcept;

std::vector<uint8_t> encodeCapsuleCommand(const CapsuleCommand &cmd);
std::optional<CapsuleCommand> decodeCapsuleCommand(
    std::span<const uint8_t> packet);

bool sendCapsuleCommand(int fd, const CapsuleCommand &cmd) noexcept;
std::optional<CapsuleCommand> recvCapsuleCommand(int fd);

bool sendCapsuleEvent(int fd, CapsuleEvent ev) noexcept;
std::optional<CapsuleEvent> recvCapsuleEvent(int fd) noexcept;

} // namespace fcitx::dictation
