#include <chrono>
#include <stop_token>
#include <string>
#include <sys/stat.h>

#include <catch2/catch_test_macros.hpp>

#include "common/file_utils.h"
#include "support/scoped_temp_dir.h"

using namespace fcitx::dictation;
using namespace fcitx::dictation::test;

TEST_CASE("writeFileAtomic applies permissions and round-trips with readTextFile",
          "[common][file_utils]") {
    ScopedTempDir tmp("fcitx5_dictation_fu");
    const auto file = tmp.path() / "sub/secret.txt";
    std::string err;

    REQUIRE(writeFileAtomic(file, "hello", 0600, err));

    struct stat st{};
    REQUIRE(::stat(file.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);

    std::string readBack;
    REQUIRE(readTextFile(file, readBack, err));
    CHECK(readBack == "hello");
}

TEST_CASE("FileLock enforces exclusivity with timeout and allows re-acquire",
          "[common][file_utils]") {
    ScopedTempDir tmp("fcitx5_dictation_lock");
    const auto lockPath = tmp.path() / "test.lock";
    std::string err;
    std::stop_source ss;

    FileLock lock1;
    REQUIRE(lock1.acquire(lockPath, std::chrono::milliseconds(200),
                          ss.get_token(), err));

    FileLock lock2;
    REQUIRE_FALSE(lock2.acquire(lockPath, std::chrono::milliseconds(60),
                                ss.get_token(), err));

    lock1.release();
    REQUIRE(lock2.acquire(lockPath, std::chrono::milliseconds(200),
                          ss.get_token(), err));
}
