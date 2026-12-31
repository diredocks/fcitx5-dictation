#pragma once

#include <arpa/inet.h>
#include <array>
#include <cctype>
#include <cstdint>
#include <map>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <poll.h>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

#include "common/fd.h"

namespace fcitx::dictation::test {

inline std::string toLowerAscii(std::string_view sv) {
    std::string out(sv);
    for (char &c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

inline std::string base64Encode(std::span<const uint8_t> data) {
    std::string out(((data.size() + 2) / 3) * 4, '\0');
    const int n = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out.data()),
                                  data.data(), static_cast<int>(data.size()));
    if (n < 0) {
        throw std::runtime_error("EVP_EncodeBlock failed");
    }
    out.resize(static_cast<std::size_t>(n));
    return out;
}

inline std::array<uint8_t, 20> sha1(std::string_view data) {
    std::array<uint8_t, 20> digest{};
    unsigned int len = 0;
    if (EVP_Digest(data.data(), data.size(), digest.data(), &len, EVP_sha1(),
                   nullptr) != 1 ||
        len != 20) {
        throw std::runtime_error("EVP_sha1 failed");
    }
    return digest;
}

class LoopbackListener {
public:
    LoopbackListener() {
        fd_.reset(::socket(AF_INET, SOCK_STREAM, 0));
        if (!fd_.valid()) {
            throw std::runtime_error("socket() failed");
        }
        int one = 1;
        ::setsockopt(fd_.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(fd_.get(), reinterpret_cast<sockaddr *>(&addr),
                   sizeof(addr)) != 0) {
            throw std::runtime_error("bind() failed");
        }
        if (::listen(fd_.get(), 8) != 0) {
            throw std::runtime_error("listen() failed");
        }

        socklen_t len = sizeof(addr);
        if (::getsockname(fd_.get(), reinterpret_cast<sockaddr *>(&addr),
                          &len) != 0) {
            throw std::runtime_error("getsockname() failed");
        }
        port_ = ntohs(addr.sin_port);
    }

    int acceptOne(int timeoutMs = 5000) const {
        struct pollfd pfd{};
        pfd.fd = fd_.get();
        pfd.events = POLLIN;
        if (::poll(&pfd, 1, timeoutMs) <= 0) {
            return -1;
        }
        return ::accept(fd_.get(), nullptr, nullptr);
    }

    uint16_t port() const noexcept { return port_; }

private:
    UniqueFd fd_;
    uint16_t port_ = 0;
};

inline bool readExact(int fd, uint8_t *dst, std::size_t count) {
    std::size_t off = 0;
    while (off < count) {
        const ssize_t n = ::recv(fd, dst + off, count - off, 0);
        if (n <= 0) {
            return false;
        }
        off += static_cast<std::size_t>(n);
    }
    return true;
}

inline bool sendAll(int fd, const void *src, std::size_t count) {
    const auto *p = static_cast<const uint8_t *>(src);
    std::size_t off = 0;
    while (off < count) {
        const ssize_t n = ::send(fd, p + off, count - off, MSG_NOSIGNAL);
        if (n <= 0) {
            return false;
        }
        off += static_cast<std::size_t>(n);
    }
    return true;
}

struct HttpRequestData {
    std::string method;
    std::string target;
    std::map<std::string, std::string> headers;
    std::vector<uint8_t> body;
};

inline bool readHttpRequestHeaders(int fd, HttpRequestData &out,
                                   std::string &remainderOut) {
    std::string buf;
    char tmp[1024];
    std::size_t headerEnd = std::string::npos;
    while ((headerEnd = buf.find("\r\n\r\n")) == std::string::npos) {
        const ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) {
            return false;
        }
        buf.append(tmp, static_cast<std::size_t>(n));
    }

    const std::string headerPart = buf.substr(0, headerEnd);
    std::size_t lineStart = 0;
    std::size_t lineEnd = headerPart.find("\r\n");
    const std::string reqLine =
        headerPart.substr(0, lineEnd == std::string::npos ? headerPart.size()
                                                          : lineEnd);
    const auto sp1 = reqLine.find(' ');
    const auto sp2 = reqLine.find(' ', sp1 == std::string::npos ? 0 : sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) {
        return false;
    }
    out.method = reqLine.substr(0, sp1);
    out.target = reqLine.substr(sp1 + 1, sp2 - sp1 - 1);

    if (lineEnd != std::string::npos) {
        lineStart = lineEnd + 2;
        while (lineStart < headerPart.size()) {
            lineEnd = headerPart.find("\r\n", lineStart);
            const std::string line = headerPart.substr(
                lineStart, lineEnd == std::string::npos
                               ? headerPart.size() - lineStart
                               : lineEnd - lineStart);
            const auto colon = line.find(':');
            if (colon != std::string::npos) {
                std::string k = toLowerAscii(line.substr(0, colon));
                std::string v = line.substr(colon + 1);
                while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) {
                    v.erase(v.begin());
                }
                out.headers[std::move(k)] = std::move(v);
            }
            if (lineEnd == std::string::npos) {
                break;
            }
            lineStart = lineEnd + 2;
        }
    }

    remainderOut = buf.substr(headerEnd + 4);
    return true;
}

inline bool readHttpRequest(int fd, HttpRequestData &out) {
    std::string remainder;
    if (!readHttpRequestHeaders(fd, out, remainder)) {
        return false;
    }

    std::size_t contentLength = 0;
    if (auto it = out.headers.find("content-length");
        it != out.headers.end()) {
        contentLength = static_cast<std::size_t>(std::stoul(it->second));
    }

    out.body.assign(remainder.begin(), remainder.end());
    char tmp[1024];
    while (out.body.size() < contentLength) {
        const ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) {
            return false;
        }
        out.body.insert(out.body.end(),
                        reinterpret_cast<const uint8_t *>(tmp),
                        reinterpret_cast<const uint8_t *>(tmp) + n);
    }
    out.body.resize(contentLength);
    return true;
}

inline bool readChunkedHttpBody(int fd, std::string &buf,
                                std::vector<uint8_t> &out) {
    out.clear();
    char tmp[2048];
    auto ensureLine = [&]() -> bool {
        while (buf.find("\r\n") == std::string::npos) {
            const ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
            if (n <= 0) {
                return false;
            }
            buf.append(tmp, static_cast<std::size_t>(n));
        }
        return true;
    };
    auto ensureBytes = [&](std::size_t count) -> bool {
        while (buf.size() < count) {
            const ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
            if (n <= 0) {
                return false;
            }
            buf.append(tmp, static_cast<std::size_t>(n));
        }
        return true;
    };

    while (true) {
        if (!ensureLine()) {
            return false;
        }
        const auto crlf = buf.find("\r\n");
        std::string sizeStr = buf.substr(0, crlf);
        const auto semi = sizeStr.find(';');
        if (semi != std::string::npos) {
            sizeStr.resize(semi);
        }
        const std::size_t chunkLen = std::stoul(sizeStr, nullptr, 16);
        buf.erase(0, crlf + 2);
        if (chunkLen == 0) {
            if (!ensureBytes(2)) {
                return false;
            }
            buf.erase(0, 2);
            return true;
        }
        if (!ensureBytes(chunkLen + 2)) {
            return false;
        }
        out.insert(out.end(), buf.begin(),
                   buf.begin() + static_cast<std::ptrdiff_t>(chunkLen));
        buf.erase(0, chunkLen + 2);
    }
}

inline bool sendHttpResponse(int fd, int statusCode,
                             std::string_view statusText,
                             std::string_view contentType,
                             std::string_view body) {
    std::string resp = "HTTP/1.1 " + std::to_string(statusCode) + " " +
                       std::string(statusText) + "\r\nContent-Type: " +
                       std::string(contentType) + "\r\nContent-Length: " +
                       std::to_string(body.size()) +
                       "\r\nConnection: close\r\n\r\n";
    resp.append(body);
    return sendAll(fd, resp.data(), resp.size());
}

inline bool sendWsFrame(int fd, uint8_t opcode,
                        std::span<const uint8_t> payload) {
    std::vector<uint8_t> frame;
    frame.push_back(static_cast<uint8_t>(0x80 | (opcode & 0x0F)));
    if (payload.size() < 126) {
        frame.push_back(static_cast<uint8_t>(payload.size()));
    } else if (payload.size() < 65536) {
        frame.push_back(126);
        frame.push_back(static_cast<uint8_t>((payload.size() >> 8) & 0xFF));
        frame.push_back(static_cast<uint8_t>(payload.size() & 0xFF));
    } else {
        return false;
    }
    frame.insert(frame.end(), payload.begin(), payload.end());
    return sendAll(fd, frame.data(), frame.size());
}

inline bool sendWsBinaryFrame(int fd, std::span<const uint8_t> payload) {
    return sendWsFrame(fd, 0x2, payload);
}

inline bool sendWsTextFrame(int fd, std::string_view text) {
    return sendWsFrame(
        fd, 0x1,
        std::span<const uint8_t>(
            reinterpret_cast<const uint8_t *>(text.data()), text.size()));
}

inline bool recvWsFrame(int fd, uint8_t &opcode,
                        std::vector<uint8_t> &payload) {
    payload.clear();
    uint8_t hdr[2];
    if (!readExact(fd, hdr, 2)) {
        return false;
    }
    opcode = hdr[0] & 0x0F;
    const bool masked = (hdr[1] & 0x80) != 0;
    std::size_t len = hdr[1] & 0x7F;
    if (len == 126) {
        uint8_t ext[2];
        if (!readExact(fd, ext, 2)) {
            return false;
        }
        len = (static_cast<std::size_t>(ext[0]) << 8) | ext[1];
    } else if (len == 127) {
        uint8_t ext[8];
        if (!readExact(fd, ext, 8)) {
            return false;
        }
        len = 0;
        for (uint8_t b : ext) {
            len = (len << 8) | b;
        }
    }
    uint8_t mask[4] = {};
    if (masked && !readExact(fd, mask, 4)) {
        return false;
    }
    payload.resize(len);
    if (len > 0 && !readExact(fd, payload.data(), len)) {
        return false;
    }
    if (masked) {
        for (std::size_t i = 0; i < len; ++i) {
            payload[i] ^= mask[i % 4];
        }
    }
    return true;
}

inline UniqueFd acceptAndUpgradeWs(const LoopbackListener &server,
                                   HttpRequestData &reqOut,
                                   int timeoutMs = 5000) {
    const int cfd = server.acceptOne(timeoutMs);
    if (cfd < 0) return {};
    UniqueFd client(cfd);
    if (!readHttpRequest(client.get(), reqOut)) return {};
    const std::string accept = base64Encode(
        sha1(reqOut.headers["sec-websocket-key"] +
             "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
    std::string resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " +
        accept + "\r\n";
    if (auto it = reqOut.headers.find("sec-websocket-protocol");
        it != reqOut.headers.end() && !it->second.empty()) {
        resp += "Sec-WebSocket-Protocol: " + it->second + "\r\n";
    }
    resp += "\r\n";
    if (!sendAll(client.get(), resp.data(), resp.size())) return {};
    return client;
}

} // namespace fcitx::dictation::test
