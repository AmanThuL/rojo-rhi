//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanTimestampTests.cpp
/// @brief Tests how timestamp ticks become a scope's duration and begin, across clock widths and wraps, with no device.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "VulkanTimestamps.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>

using namespace rojoRHI;
using namespace rojoRHI::vulkan;

namespace {
    constexpr uint64_t kRange36 = uint64_t{ 1 } << 36;
} // namespace

TEST_CASE("a timestamp pair in order gives its duration on every clock width", "[vulkan]")
{
    for (const uint32_t bits : { 36u, 48u, 64u })
    {
        CHECK(scopeDuration(1000, 1250, bits) == 250);
        CHECK(scopeDuration(0, 1250, bits) == 1250);
    }
}

TEST_CASE("a timestamp pair that a clock narrower than 64 bits wrapped between keeps the duration modulo its width", "[vulkan]")
{
    CHECK(scopeDuration(kRange36 - 100, 150, 36) == 250);
    // A written end of zero is the tick at the wrap, not a missing one.
    CHECK(scopeDuration(kRange36 - 100, 0, 36) == 100);
}

TEST_CASE("a timestamp pair whose end precedes its begin on a 64-bit clock has no duration", "[vulkan]")
{
    CHECK_FALSE(scopeDuration(1250, 1000, 64));
}

TEST_CASE("ticks of a 64-bit clock are carried one above themselves, so none is zero", "[vulkan]")
{
    TickUnwrap unwrap(64);
    CHECK(unwrap.extend(0) == 1);
    CHECK(unwrap.extend(5000) == 5001);
    CHECK(unwrap.extend(100) == 101);
}

TEST_CASE("ticks of a 36-bit clock keep growing past each wrap, and a late tick from before a wrap stays below it", "[vulkan]")
{
    TickUnwrap unwrap(36);
    const uint64_t before = unwrap.extend(kRange36 - 100);
    CHECK(before == kRange36 - 99);
    // Past the wrap: placed one range higher, above the tick before it.
    const uint64_t after = unwrap.extend(150);
    CHECK(after == kRange36 + 151);
    // A tick written before the wrap but read after a later one is placed before the wrap, not a range further on.
    CHECK(unwrap.extend(kRange36 - 50) == kRange36 - 49);
    // A second wrap, reached in steps each under half the range.
    CHECK(unwrap.extend(kRange36 / 2) == kRange36 + kRange36 / 2 + 1);
    CHECK(unwrap.extend(kRange36 - 1000) == 2 * kRange36 - 999);
    CHECK(unwrap.extend(10) == 2 * kRange36 + 11);
}
