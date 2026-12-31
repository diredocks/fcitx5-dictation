#include <array>
#include <cstddef>
#include <cstdint>
#include <stop_token>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <fcitx5-dictation/ring_buffer.h>

using namespace fcitx::dictation;

TEST_CASE("PcmRingBuffer handles wrap-around and overflow by dropping oldest",
          "[common][ring_buffer]") {
    PcmRingBuffer buf(10);
    std::vector<int16_t> first = {1, 2, 3, 4, 5, 6};
    buf.write(first);
    REQUIRE(buf.available() == 6);

    std::vector<int16_t> drain;
    std::stop_source ss;
    REQUIRE(buf.read(drain, 4, ss.get_token()) ==
            PcmRingBuffer::ReadStatus::Ok);
    REQUIRE(drain.size() == 4);
    CHECK(drain[0] == 1);
    CHECK(drain[3] == 4);

    std::vector<int16_t> second = {7, 8, 9, 10, 11, 12, 13, 14};
    buf.write(second);
    CHECK(buf.available() == 10);
    CHECK(buf.droppedSamples() == 0);

    std::vector<int16_t> third = {15, 16, 17};
    buf.write(third);
    CHECK(buf.available() == 10);
    CHECK(buf.droppedSamples() == 3);

    const auto all = buf.drainAll();
    REQUIRE(all.size() == 10);
    CHECK(all.front() == 8);
    CHECK(all.back() == 17);
}

TEST_CASE("PcmRingBuffer readFrame returns partial trailing frame then Eof",
          "[common][ring_buffer]") {
    PcmRingBuffer buf(10);
    std::stop_source ss;
    std::vector<int16_t> frameData = {10, 20, 30, 40, 50};
    buf.write(frameData);
    buf.markEof();

    std::array<int16_t, 4> frame{};
    std::size_t n = 0;

    REQUIRE(buf.readFrame(frame, n, ss.get_token()) ==
            PcmRingBuffer::ReadStatus::Ok);
    REQUIRE(n == 4);
    CHECK(frame[0] == 10);
    CHECK(frame[3] == 40);

    REQUIRE(buf.readFrame(frame, n, ss.get_token()) ==
            PcmRingBuffer::ReadStatus::Ok);
    REQUIRE(n == 1);
    CHECK(frame[0] == 50);

    REQUIRE(buf.readFrame(frame, n, ss.get_token()) ==
            PcmRingBuffer::ReadStatus::Eof);
}

TEST_CASE("PcmRingBuffer read returns Aborted after abort()",
          "[common][ring_buffer]") {
    PcmRingBuffer abortedBuf(10);
    abortedBuf.abort();

    std::vector<int16_t> drain;
    std::stop_source ss;
    REQUIRE(abortedBuf.read(drain, 4, ss.get_token()) ==
            PcmRingBuffer::ReadStatus::Aborted);
}
