#include "common/capsule_protocol.h"
#include <fcitx5-dictation/utf8_utils.h>

#include <fcntl.h>
#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <utility>

namespace fcitx::dictation {

namespace {

constexpr uint8_t kMagic0 = 'V';
constexpr uint8_t kMagic1 = 'C';
constexpr uint8_t kProtocolVersion = 1;
constexpr std::size_t kEventPacketSize = 4;

bool isValidCommandKind(uint8_t raw) noexcept {
    return raw <= static_cast<uint8_t>(CapsuleCommandKind::Shutdown);
}

bool isValidEventKind(uint8_t raw) noexcept {
    return raw <= static_cast<uint8_t>(CapsuleEventKind::RequestCancel);
}

float sanitizeRms(float rms) noexcept {
    return std::isfinite(rms) ? std::clamp(rms, 0.0f, 1.0f) : 0.0f;
}

} // namespace

bool setFdNonBlocking(int fd, bool nonBlocking) noexcept {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    const auto uflags = static_cast<unsigned int>(flags);
    const auto mask = static_cast<unsigned int>(O_NONBLOCK);
    const auto next = nonBlocking ? (uflags | mask) : (uflags & ~mask);
    return ::fcntl(fd, F_SETFL, static_cast<int>(next)) == 0;
}

bool setFdCloexec(int fd, bool cloexec) noexcept {
    const int flags = ::fcntl(fd, F_GETFD, 0);
    if (flags < 0) {
        return false;
    }
    const auto uflags = static_cast<unsigned int>(flags);
    const auto mask = static_cast<unsigned int>(FD_CLOEXEC);
    const auto next = cloexec ? (uflags | mask) : (uflags & ~mask);
    return ::fcntl(fd, F_SETFD, static_cast<int>(next)) == 0;
}

bool createDatagramSocketPair(UniqueFd &parentFd, UniqueFd &childFd) noexcept {
    std::array<int, 2> fds{-1, -1};
    if (::socketpair(AF_UNIX, SOCK_DGRAM, 0, fds.data()) != 0) {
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

    const auto rmsBits = std::bit_cast<uint32_t>(sanitizeRms(cmd.rms));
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
    cmd.rms = sanitizeRms(std::bit_cast<float>(rmsBits));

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
        return std::cmp_equal(sent, packet.size());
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
    return std::cmp_equal(sent, packet.size());
}

std::optional<CapsuleEvent> recvCapsuleEvent(int fd) noexcept {
    if (fd < 0) {
        return std::nullopt;
    }
    std::array<uint8_t, kEventPacketSize> packet{};
    const ssize_t n = ::recv(fd, packet.data(), packet.size(), MSG_DONTWAIT);
    if (!std::cmp_equal(n, kEventPacketSize)) {
        return std::nullopt;
    }
    if (packet[0] != kMagic0 || packet[1] != kMagic1 ||
        packet[2] != kProtocolVersion || !isValidEventKind(packet[3])) {
        return std::nullopt;
    }
    return CapsuleEvent{static_cast<CapsuleEventKind>(packet[3])};
}

} // namespace fcitx::dictation
