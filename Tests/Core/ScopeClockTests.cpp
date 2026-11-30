//----------------------------------------------------------------------------------------------------------------------
/// @file ScopeClockTests.cpp
/// @brief Tests the time base a backend counts a queue's scope begin times from.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/ScopeClock.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;
using rojoRHI::core::ScopeClock;
using rojoRHI::core::ScopeTicks;

namespace {
    // A thousand ticks a millisecond, so the expected times are exact.
    constexpr double kTicksPerSecond = 1'000'000.0;

    std::vector<std::string> g_warnings;

    void collectWarning(MessageSeverity severity, std::string_view message, void*)
    {
        if (severity == MessageSeverity::Warning)
        {
            g_warnings.emplace_back(message);
        }
    }
} // namespace

TEST_CASE("a queue's first timed frame fixes the base one tick before its earliest begin", "[core]")
{
    ScopeClock clock;
    // The frame's second scope begins earliest, as an overlapping render pass may on a tile-based GPU.
    constexpr uint64_t kEarliest = 7'000'000'000'000;
    clock.observe(kEarliest + 3'000);
    clock.observe(kEarliest);
    CHECK_FALSE(clock.fixed());

    ScopeTiming first;
    clock.convert(ScopeTicks{ .begin = kEarliest + 3'000, .end = kEarliest + 5'000 }, kTicksPerSecond, first);
    CHECK(clock.fixed());
    CHECK(first.gpuMilliseconds == 2.0);
    CHECK(first.gpuBeginMilliseconds == 3.001);

    ScopeTiming earliest;
    clock.convert(ScopeTicks{ .begin = kEarliest, .end = kEarliest + 1'000 }, kTicksPerSecond, earliest);
    CHECK(earliest.gpuBeginMilliseconds == 0.001);
    CHECK(earliest.gpuMilliseconds == 1.0);
}

TEST_CASE("a later frame is counted from the same base and an observation no longer moves it", "[core]")
{
    ScopeClock clock;
    clock.observe(1'000'000);
    ScopeTiming frame1;
    clock.convert(ScopeTicks{ .begin = 1'000'000, .end = 1'000'500 }, kTicksPerSecond, frame1);
    CHECK(frame1.gpuBeginMilliseconds == 0.001);

    clock.observe(5);
    ScopeTiming frame2;
    clock.convert(ScopeTicks{ .begin = 17'000'000, .end = 17'002'000 }, kTicksPerSecond, frame2);
    CHECK(frame2.gpuBeginMilliseconds == 16'000.001);
    CHECK(frame2.gpuMilliseconds == 2.0);
}

TEST_CASE("a begin tick of zero fixes no base and reports zero in both fields", "[core]")
{
    ScopeClock clock;
    clock.observe(0);
    ScopeTiming unwritten{ .gpuMilliseconds = -1.0, .gpuBeginMilliseconds = -1.0 };
    // An end without a begin, as a D3D12 heap could read, is no time either.
    CHECK_FALSE(clock.convert(ScopeTicks{ .begin = 0, .end = 1'000 }, kTicksPerSecond, unwritten));
    CHECK_FALSE(clock.fixed());
    CHECK(unwritten.gpuMilliseconds == 0.0);
    CHECK(unwritten.gpuBeginMilliseconds == 0.0);

    ScopeTiming timed;
    CHECK(clock.convert(ScopeTicks{ .begin = 4'000, .end = 6'000 }, kTicksPerSecond, timed));
    CHECK(clock.fixed());
    CHECK(timed.gpuBeginMilliseconds == 0.001);
    CHECK(timed.gpuMilliseconds == 2.0);
}

TEST_CASE("a begin whose pair has no time still moves the base before it", "[core]")
{
    // The queue's first timestamp is a begin whose end went unwritten; the first pair with a time begins later.
    ScopeClock clock;
    clock.observe(100);
    clock.observe(200);
    ScopeTiming later;
    CHECK(clock.convert(ScopeTicks{ .begin = 200, .end = 300 }, kTicksPerSecond, later));
    CHECK(later.gpuBeginMilliseconds == 0.101);
}

TEST_CASE("a begin at or below the base, from a clock whose origin moved, reports zero in both fields", "[core]")
{
    ScopeClock clock;
    clock.observe(10'000);
    ScopeTiming first;
    CHECK(clock.convert(ScopeTicks{ .begin = 10'000, .end = 11'000 }, kTicksPerSecond, first));
    ScopeTiming moved{ .gpuMilliseconds = -1.0, .gpuBeginMilliseconds = -1.0 };
    CHECK_FALSE(clock.convert(ScopeTicks{ .begin = 9'999, .end = 10'999 }, kTicksPerSecond, moved));
    CHECK(moved.gpuBeginMilliseconds == 0.0);
    CHECK(moved.gpuMilliseconds == 0.0);
}

TEST_CASE("ticks above 2^53 are subtracted as integers before they are converted", "[core]")
{
    // A double holds no odd integer above 2^53, so converting the ticks before subtracting would lose the single tick.
    constexpr uint64_t kHuge = (uint64_t{ 1 } << 60) + 1;
    ScopeClock clock;
    clock.observe(kHuge);
    ScopeTiming timing;
    CHECK(clock.convert(ScopeTicks{ .begin = kHuge, .end = kHuge + 1 }, kTicksPerSecond, timing));
    CHECK(timing.gpuMilliseconds == 0.001);
    CHECK(timing.gpuBeginMilliseconds == 0.001);
    ScopeTiming next;
    CHECK(clock.convert(ScopeTicks{ .begin = kHuge + 2, .end = kHuge + 5 }, kTicksPerSecond, next));
    CHECK(next.gpuBeginMilliseconds == 0.003);
    CHECK(next.gpuMilliseconds == 0.003);
}

TEST_CASE("a frame with begins at or below the base logs one warning naming the frame and the queue", "[core]")
{
    g_warnings.clear();
    setMessageCallback(collectWarning, nullptr);
    ScopeClock clock;
    clock.observe(10'000);
    ScopeTiming timing;
    CHECK(clock.convert(ScopeTicks{ .begin = 10'000, .end = 11'000 }, kTicksPerSecond, timing));
    clock.warnOutOfOrder(1, QueueType::Graphics);
    CHECK(g_warnings.empty());
    // Two scopes of frame 2 went back past the base, and one of zero, which no timestamp wrote, is not counted.
    CHECK_FALSE(clock.convert(ScopeTicks{ .begin = 9'999, .end = 10'500 }, kTicksPerSecond, timing));
    CHECK_FALSE(clock.convert(ScopeTicks{ .begin = 5, .end = 6 }, kTicksPerSecond, timing));
    CHECK_FALSE(clock.convert(ScopeTicks{ .begin = 0, .end = 0 }, kTicksPerSecond, timing));
    clock.warnOutOfOrder(2, QueueType::Compute);
    REQUIRE(g_warnings.size() == 1);
    CHECK(g_warnings[0].find("frame 2: 2 scope(s) on the compute queue") != std::string::npos);
    // The count starts again for the next frame.
    clock.warnOutOfOrder(3, QueueType::Compute);
    CHECK(g_warnings.size() == 1);
    setMessageCallback(nullptr, nullptr);
}
