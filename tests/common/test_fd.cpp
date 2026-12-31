#include <catch2/catch_test_macros.hpp>

#include "common/capsule_protocol.h"
#include "common/fd.h"

using namespace fcitx::dictation;

TEST_CASE("ScopeExit invokes callback unless dismissed", "[common][fd]") {
    SECTION("runs callback on scope exit") {
        bool ran = false;
        {
            auto guard = makeScopeExit([&]() { ran = true; });
            (void)guard;
        }
        REQUIRE(ran);
    }

    SECTION("does not run callback when dismissed") {
        bool dismissedRan = false;
        {
            auto guard = makeScopeExit([&]() { dismissedRan = true; });
            guard.dismiss();
        }
        REQUIRE_FALSE(dismissedRan);
    }
}

TEST_CASE("createDatagramSocketPair returns valid descriptors",
          "[common][fd]") {
    UniqueFd parent;
    UniqueFd child;
    REQUIRE(createDatagramSocketPair(parent, child));
    REQUIRE(parent.valid());
    REQUIRE(child.valid());
}
