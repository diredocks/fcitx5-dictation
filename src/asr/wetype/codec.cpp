#include "asr/wetype/protocol.h"

#include <algorithm>
#include <array>
#include <cstdio>

#include "asr/crypto_utils.h"
#include "asr/protobuf_utils.h"

namespace fcitx::dictation::wetype {

namespace {

constexpr std::size_t kMaxSnappyOutputBytes = 16U * 1024U * 1024U;

constexpr u128 makeU128(uint64_t hi, uint64_t lo) noexcept {
    return (static_cast<u128>(hi) << 64) | static_cast<u128>(lo);
}

// secp128r1 domain parameters
constexpr u128 kP = makeU128(0xFFFFFFFDFFFFFFFFULL, 0xFFFFFFFFFFFFFFFFULL);
constexpr u128 kA = makeU128(0xFFFFFFFDFFFFFFFFULL, 0xFFFFFFFFFFFFFFFCULL);
constexpr u128 kN = makeU128(0xFFFFFFFE00000000ULL, 0x75A30D1B9038A115ULL);
constexpr u128 kGx = makeU128(0x161FF7528B899B2DULL, 0x0C28607CA52C5B86ULL);
constexpr u128 kGy = makeU128(0xCF5AC8395BAFEB13ULL, 0xC02DA292DDED7A83ULL);

struct Point {
    bool infinity = true;
    u128 x = 0;
    u128 y = 0;
};

constexpr u128 kGeneratorX = kGx;
constexpr u128 kGeneratorY = kGy;

std::pair<u128, u128> mulWide(u128 a, u128 b) noexcept {
    constexpr u128 kMask = 0xFFFFFFFFFFFFFFFFULL;
    const u128 a1 = a >> 64;
    const u128 a0 = a & kMask;
    const u128 b1 = b >> 64;
    const u128 b0 = b & kMask;
    const u128 p00 = a0 * b0;
    const u128 p01 = a0 * b1;
    const u128 p10 = a1 * b0;
    const u128 p11 = a1 * b1;
    const u128 mid = (p00 >> 64) + (p01 & kMask) + (p10 & kMask);
    const u128 lo = (p00 & kMask) | (mid << 64);
    const u128 hi = p11 + (p01 >> 64) + (p10 >> 64) + (mid >> 64);
    return {hi, lo};
}

// p = 2^128 - 2^97 - 1, so 2^128 == 2^97 + 1 (mod p).
u128 fieldMul(u128 x, u128 y) noexcept {
    auto [hi, lo] = mulWide(x, y);
    const u128 fold = (u128{1} << 97) + 1;
    while (hi != 0) {
        auto [h2, l2] = mulWide(hi, fold);
        const u128 s = lo + l2;
        const u128 carry = (s < lo) ? 1 : 0;
        lo = s;
        hi = h2 + carry;
    }
    while (lo >= kP) {
        lo -= kP;
    }
    return lo;
}

u128 fieldAdd(u128 x, u128 y) noexcept {
    const u128 s = x + y;
    const bool overflow = (s < x);
    return (overflow || s >= kP) ? (s - kP) : s;
}

u128 fieldSub(u128 x, u128 y) noexcept {
    return (x >= y) ? (x - y) : (x + (kP - y));
}

u128 fieldInv(u128 x) noexcept {
    u128 r = 1;
    u128 b = x % kP;
    u128 e = kP - 2;
    while (e > 0) {
        if ((e & 1) != 0) {
            r = fieldMul(r, b);
        }
        b = fieldMul(b, b);
        e >>= 1;
    }
    return r;
}

Point pointAdd(const Point &p1, const Point &p2) noexcept {
    if (p1.infinity) {
        return p2;
    }
    if (p2.infinity) {
        return p1;
    }
    if (p1.x == p2.x && fieldAdd(p1.y, p2.y) == 0) {
        return Point{};
    }
    u128 slope = 0;
    if (p1.x == p2.x && p1.y == p2.y) {
        const u128 num = fieldAdd(fieldMul(3, fieldMul(p1.x, p1.x)), kA);
        slope = fieldMul(num, fieldInv(fieldMul(2, p1.y)));
    } else {
        slope = fieldMul(fieldSub(p2.y, p1.y), fieldInv(fieldSub(p2.x, p1.x)));
    }
    const u128 x3 = fieldSub(fieldSub(fieldMul(slope, slope), p1.x), p2.x);
    const u128 y3 = fieldSub(fieldMul(slope, fieldSub(p1.x, x3)), p1.y);
    return Point{false, x3, y3};
}

Point pointMul(u128 k, Point point) noexcept {
    Point r;
    while (k > 0) {
        if ((k & 1) != 0) {
            r = pointAdd(r, point);
        }
        point = pointAdd(point, point);
        k >>= 1;
    }
    return r;
}

std::string u128ToHexUpper32(u128 v) {
    char buf[33];
    const auto hi = static_cast<unsigned long long>(v >> 64);
    const auto lo = static_cast<unsigned long long>(v);
    std::snprintf(buf, sizeof(buf), "%016llX%016llX", hi, lo);
    return std::string(buf);
}

bool parseHexU128(std::string_view hex, u128 &out) noexcept {
    if (hex.size() != 32) {
        return false;
    }
    u128 val = 0;
    for (char ch : hex) {
        uint8_t nibble = 0;
        if (ch >= '0' && ch <= '9') {
            nibble = static_cast<uint8_t>(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            nibble = static_cast<uint8_t>(10 + (ch - 'a'));
        } else if (ch >= 'A' && ch <= 'F') {
            nibble = static_cast<uint8_t>(10 + (ch - 'A'));
        } else {
            return false;
        }
        val = (val << 4) | nibble;
    }
    out = val;
    return true;
}

} // namespace

std::vector<uint8_t> snappyCompress(std::span<const uint8_t> data) {
    std::vector<uint8_t> out;
    pb::appendVarint(out, data.size());
    std::size_t off = 0;
    while (off < data.size()) {
        const std::size_t chunk = std::min<std::size_t>(60, data.size() - off);
        out.push_back(static_cast<uint8_t>((chunk - 1) << 2));
        out.insert(out.end(), data.begin() + static_cast<std::ptrdiff_t>(off),
                   data.begin() + static_cast<std::ptrdiff_t>(off + chunk));
        off += chunk;
    }
    return out;
}

bool snappyDecompress(std::span<const uint8_t> buf, std::vector<uint8_t> &out,
                      std::string &error) {
    out.clear();
    std::size_t i = 0;
    uint64_t len64 = 0;
    if (!pb::decodeVarint(buf, i, len64)) {
        error = "Snappy length varint truncated";
        return false;
    }
    if (len64 > kMaxSnappyOutputBytes) {
        error = "Snappy uncompressed size exceeds limit";
        return false;
    }
    const auto length = static_cast<std::size_t>(len64);
    out.reserve(length);

    auto readByte = [&](std::size_t &b) -> bool {
        if (i >= buf.size()) {
            error = "Snappy stream truncated";
            return false;
        }
        b = buf[i++];
        return true;
    };

    auto copyBack = [&](std::size_t offset, std::size_t count) -> bool {
        if (offset == 0 || offset > out.size() || out.size() + count > length) {
            error = "Snappy backreference out of bounds";
            return false;
        }
        for (std::size_t k = 0; k < count; ++k) {
            out.push_back(out[out.size() - offset]);
        }
        return true;
    };

    while (i < buf.size()) {
        std::size_t tag = 0;
        if (!readByte(tag)) {
            return false;
        }
        const std::size_t kind = tag & 0x03;
        if (kind == 0) {
            std::size_t n = tag >> 2;
            if (n >= 60) {
                const std::size_t width = n - 59;
                n = 0;
                for (std::size_t k = 0; k < width; ++k) {
                    std::size_t b = 0;
                    if (!readByte(b)) {
                        return false;
                    }
                    n |= b << (8 * k);
                }
            }
            ++n;
            if (n > buf.size() - i || n > length - out.size()) {
                error = "Snappy literal out of bounds";
                return false;
            }
            out.insert(out.end(),
                       buf.begin() + static_cast<std::ptrdiff_t>(i),
                       buf.begin() + static_cast<std::ptrdiff_t>(i + n));
            i += n;
        } else if (kind == 1) {
            std::size_t lo = 0;
            if (!readByte(lo)) {
                return false;
            }
            if (!copyBack(((tag >> 5) << 8) | lo, ((tag >> 2) & 0x07) + 4)) {
                return false;
            }
        } else if (kind == 2) {
            std::size_t b0 = 0;
            std::size_t b1 = 0;
            if (!readByte(b0) || !readByte(b1)) {
                return false;
            }
            if (!copyBack(b0 | (b1 << 8), (tag >> 2) + 1)) {
                return false;
            }
        } else {
            std::size_t off = 0;
            for (std::size_t k = 0; k < 4; ++k) {
                std::size_t b = 0;
                if (!readByte(b)) {
                    return false;
                }
                off |= b << (8 * k);
            }
            if (!copyBack(off, (tag >> 2) + 1)) {
                return false;
            }
        }
    }

    if (out.size() != length) {
        error = "Snappy decoded length mismatch";
        out.clear();
        return false;
    }
    return true;
}

Keypair secp128r1Keypair() {
    const Point g{false, kGeneratorX, kGeneratorY};
    while (true) {
        std::array<uint8_t, 16> raw{};
        crypto::randomBytes(raw);
        u128 k = 0;
        for (uint8_t b : raw) {
            k = (k << 8) | b;
        }
        k = (k % (kN - 1)) + 1;
        const Point pub = pointMul(k, g);
        if (!pub.infinity) {
            return Keypair{k, "04" + u128ToHexUpper32(pub.x) +
                                  u128ToHexUpper32(pub.y)};
        }
    }
}

bool secp128r1SharedX(u128 priv, std::string_view serverPubHex,
                      std::string &outHex32, std::string &error) {
    outHex32.clear();
    if (serverPubHex.size() != 66 || serverPubHex.substr(0, 2) != "04") {
        error = "WeType server public key invalid";
        return false;
    }
    u128 x = 0;
    u128 y = 0;
    if (!parseHexU128(serverPubHex.substr(2, 32), x) ||
        !parseHexU128(serverPubHex.substr(34, 32), y)) {
        error = "WeType server public key invalid hex";
        return false;
    }
    const Point shared = pointMul(priv, Point{false, x, y});
    if (shared.infinity) {
        error = "WeType ECDH produced point at infinity";
        return false;
    }
    outHex32 = u128ToHexUpper32(shared.x);
    return true;
}

std::vector<uint8_t>
frameWeTypeOpusBatch(std::span<const std::vector<uint8_t>> batch,
                     bool isFirstBatch) {
    std::vector<uint8_t> framed;
    if (isFirstBatch) {
        static constexpr std::string_view kMagic = "#!OPUS_RAW_V1";
        framed.insert(framed.end(), kMagic.begin(), kMagic.end());
        framed.push_back(2);
        framed.push_back(1);
        framed.push_back(0);
    }
    for (const auto &p : batch) {
        framed.push_back(static_cast<uint8_t>(p.size() & 0xFF));
        framed.push_back(static_cast<uint8_t>((p.size() >> 8) & 0xFF));
        framed.insert(framed.end(), p.begin(), p.end());
    }
    return framed;
}

std::vector<uint8_t>
buildHttpWsFrame(std::string_view path, std::span<const uint8_t> body,
                 uint64_t cmd, std::string_view compress,
                 std::string_view token, std::string_view uin, uint64_t taskId,
                 std::string_view sessionKey, std::string_view hostHeader,
                 std::string_view timestampMs, std::string_view traceId) {
    const bool isDh = (cmd == kCmdDh);
    const bool isGenUin = (cmd == kCmdUin);
    const std::string cmdStr = std::to_string(cmd);
    const std::string taskStr = std::to_string(taskId);
    const std::string bodyMd5 = crypto::hexEncode(crypto::md5(body), true);

    std::string signInput;
    if (isDh) {
        signInput.append(kOsType)
            .append(kVersion)
            .append(kPlatform)
            .append(timestampMs)
            .append(bodyMd5)
            .append(traceId)
            .append(cmdStr);
    } else if (isGenUin) {
        signInput.append(kOsType)
            .append(kVersion)
            .append(kPlatform)
            .append(timestampMs)
            .append(bodyMd5)
            .append(token)
            .append(traceId)
            .append(cmdStr);
    } else {
        signInput.append(kOsType)
            .append(kVersion)
            .append(kPlatform)
            .append(cmdStr)
            .append("0")
            .append(timestampMs)
            .append(bodyMd5)
            .append(uin)
            .append(traceId)
            .append(taskStr);
    }
    signInput.append(kSignKey);
    const auto signDigest = crypto::sha256(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t *>(signInput.data()), signInput.size()));
    const std::string sign = crypto::hexEncode(signDigest, true);

    pb::Writer http;
    http.str(1, "POST").str(3, path).str(4, "");
    if (!token.empty()) {
        http.kv(5, "Kb-GenUinToken", token);
    }
    http.kv(5, "Kb-Uin", uin);
    if (isDh || isGenUin) {
        http.kv(5, "Kb-DeviceCodeRestrictionV2", "1");
    }
    if (!isDh) {
        if (sessionKey.size() >= 4) {
            http.kv(5, "Kb-SharedKeySuffix",
                    sessionKey.substr(sessionKey.size() - 4));
        }
        http.kv(5, "Kb-CmdId", cmdStr);
        http.kv(5, "Kb-SubCmdId", "0");
    }

    http.kv(5, "Kb-OsType", kOsType)
        .kv(5, "Kb-Version", kVersion)
        .kv(5, "Kb-SystemVersion", "27.0.0")
        .kv(5, "Kb-PackageType", "3")
        .kv(5, "Use_DebugNet", "0")
        .kv(5, "Kb-TimeStamp", timestampMs)
        .kv(5, "Kb-BodyMd5", bodyMd5)
        .kv(5, "Kb-TraceId", traceId)
        .kv(5, "Kb-TaskId", taskStr)
        .kv(5, "Kb-Scene", "2")
        .kv(5, "Kb-Sign", sign)
        .kv(5, "Content-Length", std::to_string(body.size()))
        .kv(5, "Kb-CompressionType", compress)
        .kv(5, "Content-Type", "application/octet-stream")
        .kv(5, "HOST", hostHeader)
        .bytes(6, body);

    pb::Writer frame;
    frame.varint(1, 0).varint(2, 0).varint(3, taskId).msg(5, http);
    return std::move(frame).take();
}

bool parseHttpWsReply(std::span<const uint8_t> raw, Reply &out,
                      std::string &error) {
    out = Reply{};
    pb::Message outer;
    if (!pb::Message::parse(raw, outer, error)) {
        return false;
    }
    const auto innerBytes = outer.bytes(4);
    if (!innerBytes) {
        return true;
    }
    pb::Message inner;
    if (!pb::Message::parse(*innerBytes, inner, error)) {
        return false;
    }
    out.status = inner.varint(2).value_or(0);
    if (auto body = inner.bytes(5)) {
        out.body.assign(body->begin(), body->end());
    }
    for (const auto &f : inner.fields()) {
        if (f.number == 5 || f.wire != pb::Field::WireType::Bytes) {
            continue;
        }
        pb::Message kv;
        std::string kvErr;
        if (!pb::Message::parse(f.bytesVal, kv, kvErr)) {
            continue;
        }
        const auto &kvs = kv.fields();
        if (kvs.size() >= 2 && kvs[0].wire == pb::Field::WireType::Bytes &&
            kvs[1].wire == pb::Field::WireType::Bytes) {
            std::string k(reinterpret_cast<const char *>(kvs[0].bytesVal.data()),
                          kvs[0].bytesVal.size());
            std::string v(reinterpret_cast<const char *>(kvs[1].bytesVal.data()),
                          kvs[1].bytesVal.size());
            out.headers[std::move(k)] = std::move(v);
        }
    }
    return true;
}

bool needsPoll(bool waitForFinal, int polls, bool recognized,
               std::string_view polished) noexcept {
    return !recognized || (waitForFinal && polls < 8 && polished.empty());
}

} // namespace fcitx::dictation::wetype
