#include "common/capsule_protocol.h"

#include <fcntl.h>
#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <cstring>

namespace fcitx::voice {

namespace {

constexpr uint8_t kMagic0 = 'V';
constexpr uint8_t kMagic1 = 'C';
constexpr uint8_t kProtocolVersion = 1;
constexpr std::size_t kEventPacketSize = 4;

std::size_t clampUtf8Boundary(std::string_view text, std::size_t maxBytes) {
    if (text.size() <= maxBytes) {
        return text.size();
    }
    std::size_t end = maxBytes;
    while (end > 0 && (static_cast<uint8_t>(text[end]) & 0xC0u) == 0x80u) {
        --end;
    }
    return end;
}

bool isValidCommandKind(uint8_t raw) noexcept {
    return raw <= static_cast<uint8_t>(CapsuleCommandKind::Shutdown);
}

bool isValidEventKind(uint8_t raw) noexcept {
    return raw <= static_cast<uint8_t>(CapsuleEventKind::RequestCancel);
}

} // namespace

bool setFdNonBlocking(int fd, bool nonBlocking) noexcept {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    const int next = nonBlocking ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    return ::fcntl(fd, F_SETFL, next) == 0;
}

bool setFdCloexec(int fd, bool cloexec) noexcept {
    const int flags = ::fcntl(fd, F_GETFD, 0);
    if (flags < 0) {
        return false;
    }
    const int next = cloexec ? (flags | FD_CLOEXEC) : (flags & ~FD_CLOEXEC);
    return ::fcntl(fd, F_SETFD, next) == 0;
}

bool createDatagramSocketPair(UniqueFd &parentFd, UniqueFd &childFd) noexcept {
    int fds[2] = {-1, -1};
    if (::socketpair(AF_UNIX, SOCK_DGRAM, 0, fds) != 0) {
        return false;
    }
    UniqueFd parent(fds[0]);
    UniqueFd child(fds[1]);
    if (!setFdCloexec(parent.get(), true) ||
        !setFdNonBlocking(parent.get(), true) ||
        !setFdCloexec(child.get(), false)) {
        return false;
    }
    parentFd = std::move(parent);
    childFd = std::move(child);
    return true;
}

std::vector<uint8_t> encodeCapsuleCommand(const CapsuleCommand &cmd) {
    const std::size_t textLen = clampUtf8Boundary(cmd.text, kMaxCapsuleTextBytes);
    std::vector<uint8_t> packet(kCapsuleHeaderSize + textLen);
    packet[0] = kMagic0;
    packet[1] = kMagic1;
    packet[2] = kProtocolVersion;
    packet[3] = static_cast<uint8_t>(cmd.kind);

    const float clampedRms = std::clamp(cmd.rms, 0.0f, 1.0f);
    uint32_t rmsBits = 0;
    std::memcpy(&rmsBits, &clampedRms, sizeof(rmsBits));
    std::memcpy(packet.data() + 4, &rmsBits, sizeof(rmsBits));

    if (textLen > 0) {
        std::memcpy(packet.data() + kCapsuleHeaderSize, cmd.text.data(), textLen);
    }
    return packet;
}

std::optional<CapsuleCommand> decodeCapsuleCommand(
    std::span<const uint8_t> packet) {
    if (packet.size() < kCapsuleHeaderSize) {
        return std::nullopt;
    }
    if (packet[0] != kMagic0 || packet[1] != kMagic1 ||
        packet[2] != kProtocolVersion || !isValidCommandKind(packet[3])) {
        return std::nullopt;
    }

    CapsuleCommand cmd;
    cmd.kind = static_cast<CapsuleCommandKind>(packet[3]);
    uint32_t rmsBits = 0;
    std::memcpy(&rmsBits, packet.data() + 4, sizeof(rmsBits));
    std::memcpy(&cmd.rms, &rmsBits, sizeof(cmd.rms));
    cmd.rms = std::clamp(cmd.rms, 0.0f, 1.0f);

    const std::size_t textLen =
        std::min(packet.size() - kCapsuleHeaderSize, kMaxCapsuleTextBytes);
    if (textLen > 0) {
        cmd.text.assign(
            reinterpret_cast<const char *>(packet.data() + kCapsuleHeaderSize),
            textLen);
    }
    return cmd;
}

bool sendCapsuleCommand(int fd, const CapsuleCommand &cmd) noexcept {
    if (fd < 0) {
        return false;
    }
    try {
        const auto packet = encodeCapsuleCommand(cmd);
        const ssize_t sent =
            ::send(fd, packet.data(), packet.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
        return sent == static_cast<ssize_t>(packet.size());
    } catch (...) {
        return false;
    }
}

std::optional<CapsuleCommand> recvCapsuleCommand(int fd) {
    if (fd < 0) {
        return std::nullopt;
    }
    std::array<uint8_t, kCapsuleHeaderSize + kMaxCapsuleTextBytes> buf{};
    const ssize_t n = ::recv(fd, buf.data(), buf.size(), MSG_DONTWAIT);
    if (n <= 0) {
        return std::nullopt;
    }
    return decodeCapsuleCommand(
        std::span<const uint8_t>(buf.data(), static_cast<std::size_t>(n)));
}

bool sendCapsuleEvent(int fd, CapsuleEvent ev) noexcept {
    if (fd < 0) {
        return false;
    }
    const std::array<uint8_t, kEventPacketSize> packet = {
        kMagic0, kMagic1, kProtocolVersion, static_cast<uint8_t>(ev.kind)};
    const ssize_t sent =
        ::send(fd, packet.data(), packet.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
    return sent == static_cast<ssize_t>(packet.size());
}

std::optional<CapsuleEvent> recvCapsuleEvent(int fd) noexcept {
    if (fd < 0) {
        return std::nullopt;
    }
    std::array<uint8_t, kEventPacketSize> packet{};
    const ssize_t n = ::recv(fd, packet.data(), packet.size(), MSG_DONTWAIT);
    if (n != static_cast<ssize_t>(kEventPacketSize)) {
        return std::nullopt;
    }
    if (packet[0] != kMagic0 || packet[1] != kMagic1 ||
        packet[2] != kProtocolVersion || !isValidEventKind(packet[3])) {
        return std::nullopt;
    }
    return CapsuleEvent{static_cast<CapsuleEventKind>(packet[3])};
}

} // namespace fcitx::voice
