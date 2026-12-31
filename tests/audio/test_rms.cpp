#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "audio/rms.h"

using namespace fcitx::dictation;

TEST_CASE("computeRms returns zero for silence and expected level for sine",
          "[audio][rms]") {
    std::vector<int16_t> silence(160, 0);
    REQUIRE(computeRms(silence) == 0.0f);

    std::vector<int16_t> sine(1600);
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = static_cast<int16_t>(
            16384.0 * std::sin(2.0 * 3.14159265358979 * i / 160.0));
    }
    const float sineRms = computeRms(sine);
    REQUIRE_THAT(sineRms, Catch::Matchers::WithinAbs(0.35355f, 0.015f));
}

TEST_CASE("SilenceTracker fires once after configured silence following speech",
          "[audio][rms]") {
    SilenceTracker tracker;
    tracker.configure(true, 30, 0.025f, 0.015f);

    CHECK_FALSE(tracker.observe(0.0f, 100)); // silence before speech
    CHECK_FALSE(tracker.observe(0.1f, 10));  // speech frame
    CHECK_FALSE(tracker.observe(0.0f, 20));  // partial silence
    CHECK(tracker.observe(0.0f, 10));        // reaches silence duration
    CHECK_FALSE(tracker.observe(0.0f, 100)); // fires only once
}
