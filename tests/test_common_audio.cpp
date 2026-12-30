#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <vector>

#include "asr/asr_provider.h"
#include "audio/pulse_capture.h"
#include "audio/rms.h"
#include "common/async_worker.h"
#include "common/capsule_protocol.h"
#include "common/fd.h"
#include "common/file_utils.h"
#include "common/ring_buffer.h"
#include "common/utf8_utils.h"
#include "processor/text_processor.h"

namespace {

using namespace fcitx::dictation;

void expect(bool cond, const char *msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

class FakeAudioBackend final : public AudioCaptureBackend {
public:
    explicit FakeAudioBackend(std::vector<int16_t> amplitudeSchedule)
        : schedule_(std::move(amplitudeSchedule)) {}

    bool readFrame(std::span<int16_t> frame, std::string &) override {
        const int16_t amp =
            idx_ < schedule_.size() ? schedule_[idx_++] : int16_t{0};
        for (std::size_t i = 0; i < frame.size(); ++i) {
            frame[i] = (i % 2 == 0) ? amp : static_cast<int16_t>(-amp);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return true;
    }

private:
    std::vector<int16_t> schedule_;
    std::size_t idx_ = 0;
};

void testFdAndScopeExit() {
    bool ran = false;
    {
        auto guard = makeScopeExit([&]() { ran = true; });
        (void)guard;
    }
    expect(ran, "ScopeExit must invoke callback on scope exit");

    bool dismissedRan = false;
    {
        auto guard = makeScopeExit([&]() { dismissedRan = true; });
        guard.dismiss();
    }
    expect(!dismissedRan, "dismissed ScopeExit must not invoke callback");

    UniqueFd parent;
    UniqueFd child;
    expect(createDatagramSocketPair(parent, child),
           "createDatagramSocketPair must succeed");
    expect(parent.valid() && child.valid(), "socketpair fds must be valid");
    std::cout << "[PASS] testFdAndScopeExit\n";
}

void testFileUtils() {
    const auto dir =
        std::filesystem::temp_directory_path() /
        ("fcitx5_dictation_fu_" +
         std::to_string(std::chrono::steady_clock::now()
                            .time_since_epoch()
                            .count()));
    auto cleanup = makeScopeExit([&dir]() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    });

    const auto file = dir / "sub/secret.txt";
    std::string err;
    expect(writeFileAtomic(file, "hello", 0600, err),
           "writeFileAtomic must succeed");
    struct stat st{};
    expect(::stat(file.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600,
           "writeFileAtomic must apply requested mode");
    std::string readBack;
    expect(readTextFile(file, readBack, err) && readBack == "hello",
           "readTextFile roundtrip mismatch");

    FileLock lock1;
    std::stop_source ss;
    expect(lock1.acquire(dir / "test.lock", std::chrono::milliseconds(200),
                         ss.get_token(), err),
           "FileLock acquire must succeed");
    FileLock lock2;
    expect(!lock2.acquire(dir / "test.lock", std::chrono::milliseconds(60),
                          ss.get_token(), err),
           "contended FileLock must time out");
    lock1.release();
    expect(lock2.acquire(dir / "test.lock", std::chrono::milliseconds(200),
                         ss.get_token(), err),
           "FileLock must succeed after release");
    std::cout << "[PASS] testFileUtils\n";
}

void testUtf8Utils() {
    expect(isValidUtf8("hello 你好 \xF0\x9F\x98\x80"),
           "valid ASCII/CJK/emoji UTF-8 must pass");
    expect(!isValidUtf8(std::string("bad\xFF", 4)),
           "0xFF byte must fail validation");
    expect(!isValidUtf8("\xC0\xAF"), "overlong encoding must fail");
    expect(!isValidUtf8("\xED\xA0\x80"), "UTF-16 surrogate must fail");
    expect(!isValidUtf8("\xE4\xBD"), "truncated 3-byte sequence must fail");

    expect(sanitizeUtf8(std::string("a\xFF" "中\xED\xA0\x80!", 9)) == "a中!",
           "sanitizeUtf8 must drop invalid bytes and keep valid codepoints");
    expect(clampUtf8Boundary("你好", 4) == 3,
           "clampUtf8Boundary must snap back to codepoint start");

    std::string longCjk;
    for (int i = 0; i < 10; ++i) {
        longCjk += "中";
    }
    expect(truncateUtf8Tail(longCjk, 10) == longCjk,
           "truncateUtf8Tail must preserve exact-limit text");
    expect(truncateUtf8Tail(longCjk, 4) == "...中中中中",
           "truncateUtf8Tail must keep trailing codepoints with ellipsis");
    char32_t cp = 0;
    expect(decodeUtf8("中", 0, cp) == 3 && cp == U'\u4E2D',
           "decodeUtf8 must decode 3-byte CJK codepoint");
    expect(decodeUtf8("\xF0\x9F\x98\x80", 0, cp) == 4 && cp == U'\U0001F600',
           "decodeUtf8 must decode 4-byte emoji codepoint");
    expect(decodeUtf8(std::string("\xFF", 1), 0, cp) == 0,
           "decodeUtf8 must reject invalid byte");
    std::cout << "[PASS] testUtf8Utils\n";
}

void testTextProcessor() {
    auto check = [](PunctuationMode mode, std::string_view input,
                    std::string_view expected, const char *msg) {
        const std::string actual = processPunctuation(input, mode);
        expect(actual == expected, msg);
        expect(processPunctuation(actual, mode) == actual,
               "processPunctuation must be idempotent");
    };

    // Smart keeps text unchanged
    check(PunctuationMode::Smart, "天啊！他是谁？", "天啊！他是谁？",
          "Smart must keep punctuation");

    // StripTrailing removes only trailing sentence/pause punctuation
    check(PunctuationMode::StripTrailing, "你好。", "你好",
          "StripTrailing must omit trailing period");
    check(PunctuationMode::StripTrailing, "明天去那里玩？", "明天去那里玩",
          "StripTrailing must omit trailing question mark");
    check(PunctuationMode::StripTrailing, "天啊！他是谁？", "天啊！他是谁",
          "StripTrailing must keep inner punctuation");
    check(PunctuationMode::StripTrailing, "等等……", "等等",
          "StripTrailing must omit trailing ellipsis");
    check(PunctuationMode::StripTrailing, "你好。  ", "你好",
          "StripTrailing must handle trailing whitespace");
    check(PunctuationMode::StripTrailing, "《三体》。", "《三体》",
          "StripTrailing must preserve closing book mark");
    check(PunctuationMode::StripTrailing, "3.14", "3.14",
          "StripTrailing must preserve decimal number");
    check(PunctuationMode::StripTrailing, "C++", "C++",
          "StripTrailing must preserve symbols");
    check(PunctuationMode::StripTrailing, "。？！", "",
          "StripTrailing on punctuation-only string must be empty");

    // StripAll removes punctuation while keeping decimals, times, contractions, and word spacing
    check(PunctuationMode::StripAll, "天啊！他是谁？", "天啊他是谁",
          "StripAll must remove CJK punctuation");
    check(PunctuationMode::StripAll, "你好，世界。", "你好世界",
          "StripAll must remove comma and period");
    check(PunctuationMode::StripAll, "Hello, world!", "Hello world",
          "StripAll must preserve single word space");
    check(PunctuationMode::StripAll, "a , b", "a b",
          "StripAll must avoid double spaces around punctuation");
    check(PunctuationMode::StripAll, "他说：“你好！”", "他说你好",
          "StripAll must remove quotes and punctuation");
    check(PunctuationMode::StripAll, "圆周率是3.14，时间是10:30！",
          "圆周率是3.14时间是10:30",
          "StripAll must preserve decimals and times");
    check(PunctuationMode::StripAll, "don't stop!", "don't stop",
          "StripAll must preserve contractions");
    check(PunctuationMode::StripAll, "C++ 50% Wi-Fi", "C++ 50% Wi-Fi",
          "StripAll must preserve technical symbols");
    check(PunctuationMode::StripAll, "？！。", "",
          "StripAll on punctuation-only string must be empty");

    // ReplaceWithSpace replaces punctuation with single collapsed/trimmed spaces
    check(PunctuationMode::ReplaceWithSpace, "天啊！他是谁？", "天啊 他是谁",
          "ReplaceWithSpace must replace punctuation with space");
    check(PunctuationMode::ReplaceWithSpace, "你好。", "你好",
          "ReplaceWithSpace must trim trailing space");
    check(PunctuationMode::ReplaceWithSpace, "天啊！！他是谁？！",
          "天啊 他是谁",
          "ReplaceWithSpace must collapse consecutive punctuation");
    check(PunctuationMode::ReplaceWithSpace, "Hello, world!", "Hello world",
          "ReplaceWithSpace must collapse punctuation and space");
    check(PunctuationMode::ReplaceWithSpace, "“你好”，他说。", "你好 他说",
          "ReplaceWithSpace must trim leading/trailing quotes");
    check(PunctuationMode::ReplaceWithSpace, "圆周率是3.14，时间是10:30！",
          "圆周率是3.14 时间是10:30",
          "ReplaceWithSpace must preserve decimals and times");
    check(PunctuationMode::ReplaceWithSpace, "don't stop!", "don't stop",
          "ReplaceWithSpace must preserve contractions");
    check(PunctuationMode::ReplaceWithSpace, "？！。", "",
          "ReplaceWithSpace on punctuation-only string must be empty");

    // processText chains UTF-8 sanitization -> punctuation processing
    static constexpr char kRawInvalid[] = "天啊！\xFF" "他是谁？";
    const std::string rawInvalid(kRawInvalid, sizeof(kRawInvalid) - 1);
    expect(processText(rawInvalid, ProcessOptions{PunctuationMode::Smart}) ==
               "天啊！他是谁？",
           "processText(Smart) must still sanitize invalid UTF-8");
    expect(processText(rawInvalid,
                       ProcessOptions{PunctuationMode::ReplaceWithSpace}) ==
               "天啊 他是谁",
           "processText must chain UTF-8 sanitization and punctuation");

    std::cout << "[PASS] testTextProcessor\n";
}

void testCapsuleProtocol() {
    UniqueFd parent;
    UniqueFd child;
    expect(createDatagramSocketPair(parent, child),
           "createDatagramSocketPair must succeed");

    // Round-trip command with UTF-8 text and RMS clamping
    CapsuleCommand cmd{CapsuleCommandKind::Listening, 1.5f, "正在聆听你好"};
    expect(sendCapsuleCommand(parent.get(), cmd),
           "sendCapsuleCommand must succeed");
    const auto received = recvCapsuleCommand(child.get());
    expect(received.has_value(), "recvCapsuleCommand must decode packet");
    expect(received->kind == CapsuleCommandKind::Listening,
           "command kind mismatch");
    expect(received->rms == 1.0f, "RMS must be clamped to 1.0f");
    expect(received->text == "正在聆听你好", "command UTF-8 text mismatch");

    // Truncation respects UTF-8 codepoint boundaries
    std::string longUtf8;
    while (longUtf8.size() < kMaxCapsuleTextBytes + 30) {
        longUtf8 += "中"; // 3 bytes each
    }
    const auto encoded =
        encodeCapsuleCommand({CapsuleCommandKind::Finalizing, 0.25f, longUtf8});
    const auto decoded = decodeCapsuleCommand(encoded);
    expect(decoded.has_value(), "truncated packet must decode");
    expect(decoded->text.size() <= kMaxCapsuleTextBytes,
           "decoded text must not exceed max bytes");
    expect(decoded->text.size() % 3 == 0,
           "truncation must end cleanly on a 3-byte UTF-8 boundary");

    // Reverse event channel
    expect(sendCapsuleEvent(child.get(), {CapsuleEventKind::RequestStop}),
           "sendCapsuleEvent must succeed");
    const auto ev = recvCapsuleEvent(parent.get());
    expect(ev.has_value() && ev->kind == CapsuleEventKind::RequestStop,
           "recvCapsuleEvent mismatch");

    std::cout << "[PASS] testCapsuleProtocol\n";
}

void testAsyncWorker() {
    ThreadReaper reaper;
    AsyncWorker worker(reaper);
    std::atomic<bool> gotError{false};
    std::string message;

    worker.start(
        [](std::stop_token) { throw std::runtime_error("boom"); },
        [&](std::string err) {
            message = std::move(err);
            gotError.store(true);
        });
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    worker.stop();

    expect(gotError.load() && message == "boom",
           "AsyncWorker must catch and report exceptions");
    std::cout << "[PASS] testAsyncWorker\n";
}

void testRmsAndSilence() {
    std::vector<int16_t> silence(160, 0);
    expect(computeRms(silence) == 0.0f, "RMS of silence must be 0");

    std::vector<int16_t> sine(1600);
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = static_cast<int16_t>(
            16384.0 * std::sin(2.0 * 3.14159265358979 * i / 160.0));
    }
    const float sineRms = computeRms(sine);
    expect(sineRms > 0.34f && sineRms < 0.37f,
           "RMS of half-scale sine wave must be ~0.3535");

    SilenceTracker tracker;
    tracker.configure(true, 30, 0.025f, 0.015f);
    expect(!tracker.observe(0.0f, 100), "silence before speech must not fire");
    expect(!tracker.observe(0.1f, 10), "speech frame must not fire");
    expect(!tracker.observe(0.0f, 20), "partial silence must not fire");
    expect(tracker.observe(0.0f, 10), "reaching silence duration must fire");
    expect(!tracker.observe(0.0f, 100), "silence timeout must fire only once");
    std::cout << "[PASS] testRmsAndSilence\n";
}

void testRingBuffer() {
    PcmRingBuffer buf(10);
    std::vector<int16_t> first = {1, 2, 3, 4, 5, 6};
    buf.write(first);
    expect(buf.available() == 6, "available should be 6");

    std::vector<int16_t> drain;
    std::stop_source ss;
    expect(buf.read(drain, 4, ss.get_token()) == PcmRingBuffer::ReadStatus::Ok,
           "read 4 should succeed");
    expect(drain.size() == 4 && drain[0] == 1 && drain[3] == 4,
           "first read contents mismatch");

    std::vector<int16_t> second = {7, 8, 9, 10, 11, 12, 13, 14};
    buf.write(second);
    expect(buf.available() == 10 && buf.droppedSamples() == 0,
           "exact wrap-around should not drop samples");

    std::vector<int16_t> third = {15, 16, 17};
    buf.write(third);
    expect(buf.available() == 10 && buf.droppedSamples() == 3,
           "overflow must drop 3 oldest samples");

    const auto all = buf.drainAll();
    expect(all.size() == 10 && all.front() == 8 && all.back() == 17,
           "overflow must preserve newest samples");

    std::vector<int16_t> frameData = {10, 20, 30, 40, 50};
    buf.write(frameData);
    buf.markEof();
    std::array<int16_t, 4> frame{};
    std::size_t n = 0;
    expect(buf.readFrame(frame, n, ss.get_token()) ==
               PcmRingBuffer::ReadStatus::Ok &&
               n == 4 && frame[0] == 10 && frame[3] == 40,
           "first readFrame mismatch");
    expect(buf.readFrame(frame, n, ss.get_token()) ==
               PcmRingBuffer::ReadStatus::Ok &&
               n == 1 && frame[0] == 50,
           "trailing partial frame mismatch");
    expect(buf.readFrame(frame, n, ss.get_token()) ==
               PcmRingBuffer::ReadStatus::Eof,
           "subsequent readFrame must return Eof");

    PcmRingBuffer abortedBuf(10);
    abortedBuf.abort();
    expect(abortedBuf.read(drain, 4, ss.get_token()) ==
               PcmRingBuffer::ReadStatus::Aborted,
           "aborted buffer must return Aborted");
    std::cout << "[PASS] testRingBuffer\n";
}

void testPulseCaptureAndAsrSkeletons() {
    ThreadReaper reaper;
    std::vector<int16_t> schedule;
    for (int i = 0; i < 6; ++i) {
        schedule.push_back(4000);
    }
    for (int i = 0; i < 15; ++i) {
        schedule.push_back(0);
    }

    auto buffer = std::make_shared<PcmRingBuffer>();
    std::atomic<int> levels{0};
    std::atomic<int> timeouts{0};
    std::atomic<int> errors{0};

    PulseCapture capture(reaper, [schedule](std::string &) {
        return std::make_unique<FakeAudioBackend>(schedule);
    });
    CaptureOptions opts;
    opts.silenceAutoStop = true;
    opts.silenceDurationMs = 80;
    CaptureCallbacks cbs;
    cbs.onLevel = [&](uint64_t, float) { levels.fetch_add(1); };
    cbs.onSilenceTimeout = [&](uint64_t) { timeouts.fetch_add(1); };
    cbs.onError = [&](uint64_t, std::string) { errors.fetch_add(1); };

    capture.start(42, buffer, opts, std::move(cbs));
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    capture.stop();

    expect(levels.load() > 0, "PulseCapture must emit RMS level updates");
    expect(timeouts.load() == 1,
           "PulseCapture must emit one silence timeout");
    expect(errors.load() == 0, "unexpected capture error");

    // Verify tail draining writes requested 10ms frames, marks EOF, and fires onStopped.
    {
        auto tailBuf = std::make_shared<PcmRingBuffer>();
        std::atomic<int> stopped{0};
        PulseCapture tailCapture(reaper, [](std::string &) {
            return std::make_unique<FakeAudioBackend>(
                std::vector<int16_t>(20, 1000));
        });
        CaptureCallbacks tailCbs;
        tailCbs.onStopped = [&](uint64_t) { stopped.fetch_add(1); };
        tailCapture.start(9, tailBuf, CaptureOptions{}, std::move(tailCbs));
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const std::size_t before = tailBuf->available();
        tailCapture.stop(50); // 5 frames = 800 samples
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (stopped.load() == 0 &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        expect(stopped.load() == 1,
               "PulseCapture::stop(tailMs) must fire onStopped once");
        expect(tailBuf->available() >= before + 5 * PcmRingBuffer::kFrameSamples10ms,
               "PulseCapture::stop(tailMs) must drain requested tail frames");
        tailBuf->drainAll();
        std::vector<int16_t> probe;
        std::stop_source ss;
        expect(tailBuf->read(probe, 1, ss.get_token()) ==
                   PcmRingBuffer::ReadStatus::Eof,
               "PulseCapture tail drain must mark buffer EOF");
    }

    // Verify AgyCli skeleton shares StreamingAsrBase lifecycle offline, and
    // DoubaoIme factory returns a live provider instance.
    {
        auto doubao = createAsrProvider(AsrEngine::DoubaoIme, reaper);
        expect(doubao != nullptr,
               "createAsrProvider(DoubaoIme) must return non-null");
    }
    {
        auto asrBuf = std::make_shared<PcmRingBuffer>();
        std::atomic<bool> sawReady{false};
        std::atomic<bool> sawFinal{false};
        auto provider = createAsrProvider(AsrEngine::AgyCli, reaper);
        AsrSessionParams params;
        params.session_id = 7;
        provider->start(params, asrBuf, [&](AsrEvent ev) {
            if (ev.kind == AsrEventKind::Ready) {
                sawReady.store(true);
            } else if (ev.kind == AsrEventKind::Final) {
                sawFinal.store(true);
            }
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        provider->stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        expect(sawReady.load() && sawFinal.load(),
               "skeleton AgyCli provider must emit Ready and Final");
    }

    std::cout << "[PASS] testPulseCaptureAndAsrSkeletons\n";
}

} // namespace

int main() {
    try {
        testFdAndScopeExit();
        testFileUtils();
        testUtf8Utils();
        testTextProcessor();
        testCapsuleProtocol();
        testAsyncWorker();
        testRmsAndSilence();
        testRingBuffer();
        testPulseCaptureAndAsrSkeletons();
        std::cout << "ALL COMMON/AUDIO/ASR TESTS PASSED\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "TEST FAILED: " << e.what() << "\n";
        return 1;
    }
}
