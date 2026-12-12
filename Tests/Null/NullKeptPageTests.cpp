//----------------------------------------------------------------------------------------------------------------------
/// @file NullKeptPageTests.cpp
/// @brief Tests that a pooled list keeps one arena page in its frame slot: which page it reuses, and how far the arena grows.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr std::array<std::byte, 16> kBytes = {};

    // Records one frame of `lists` lists: acquires them in order, passes them all to `uploads`, which records into them in
    // the order it chooses, then submits them and ends the frame.
    template<typename Uploads> void recordFrame(Device device, uint32_t lists, Uploads&& uploads)
    {
        device.beginFrame();
        std::vector<CommandList> acquired;
        for (uint32_t index = 0; index < lists; ++index)
        {
            acquired.push_back(device.acquireCommandList(QueueType::Graphics, "null.kept"));
        }
        uploads(std::span<CommandList>(acquired));
        for (CommandList list : acquired)
        {
            list.end();
        }
        device.queue(QueueType::Graphics).submit(acquired);
        device.endFrame();
    }

    uint64_t growths(Device device)
    {
        return core::coreOf(device).arena().growths();
    }
} // namespace

TEST_CASE("a list acquired again in its slot uploads into the page it kept, whichever list uploads first", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const uint32_t frames = core::coreOf(device).framesInFlight();
    std::array<Addr, 2> first = {};
    recordFrame(device, 2, [&](std::span<CommandList> lists) {
        first[0] = lists[0].uploadFrameData(kBytes);
        first[1] = lists[1].uploadFrameData(kBytes);
    });
    REQUIRE(first[0].lo != first[1].lo);
    for (uint32_t frame = 1; frame < frames; ++frame)
    {
        recordFrame(device, 2, [](std::span<CommandList> lists) {
            (void)lists[0].uploadFrameData(kBytes);
            (void)lists[1].uploadFrameData(kBytes);
        });
    }
    const uint64_t grown = growths(device);
    // The slot is reused. The second list uploads first and still lands on its own page, which a claim would not give it.
    recordFrame(device, 2, [&](std::span<CommandList> lists) {
        const Addr second = lists[1].uploadFrameData(kBytes);
        const Addr again = lists[0].uploadFrameData(kBytes);
        CHECK(second.lo == first[1].lo);
        CHECK(second.hi == 0);
        CHECK(again.lo == first[0].lo);
        CHECK(again.hi == 0);
    });
    CHECK(growths(device) == grown);
    destroyDevice(device);
}

TEST_CASE("lists that upload every frame stop growing the arena after each slot's first frame", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const uint32_t frames = core::coreOf(device).framesInFlight();
    constexpr uint32_t kLists = 8;
    const auto uploadEach = [](std::span<CommandList> lists) {
        for (CommandList list : lists)
        {
            (void)list.uploadFrameData(kBytes);
        }
    };
    for (uint32_t frame = 0; frame < frames; ++frame)
    {
        recordFrame(device, kLists, uploadEach);
    }
    CHECK(growths(device) == uint64_t{ kLists } * frames);
    for (uint32_t frame = 0; frame < 3 * frames; ++frame)
    {
        recordFrame(device, kLists, uploadEach);
    }
    CHECK(growths(device) == uint64_t{ kLists } * frames);
    destroyDevice(device);
}

TEST_CASE("frames that alternate many small lists and one large one grow the arena once and stay within the bound", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const uint32_t frames = core::coreOf(device).framesInFlight();
    constexpr uint32_t kLists = 8;
    constexpr uint32_t kLargeUploads = 5;
    // More than half a standard page, so each of the large list's uploads after its first needs a page of its own.
    const std::vector<std::byte> large(core::kFrameArenaPageBytes / 2 + 4096);
    const auto smallFrame = [](std::span<CommandList> lists) {
        for (CommandList list : lists)
        {
            (void)list.uploadFrameData(kBytes);
        }
    };
    const auto largeFrame = [&](std::span<CommandList> lists) {
        for (uint32_t upload = 0; upload < kLargeUploads; ++upload)
        {
            (void)lists[0].uploadFrameData(large);
        }
    };
    uint64_t grown = 0;
    for (uint32_t round = 0; round < 6; ++round)
    {
        for (uint32_t frame = 0; frame < frames; ++frame)
        {
            if (round % 2 == 0)
            {
                recordFrame(device, kLists, smallFrame);
            }
            else
            {
                recordFrame(device, 1, largeFrame);
            }
        }
        if (round == 1)
        {
            grown = growths(device);
        }
    }
    // Each slot holds the eight kept pages and the large list's four pages beyond its own: 12, where eight hold both
    // frames with no page kept, and within one kept page per pooled list more. Every round after the first two grows
    // nothing.
    CHECK(grown == uint64_t{ kLists + kLargeUploads - 1 } * frames);
    CHECK(growths(device) == grown);
    CHECK(core::coreOf(device).arena().pageBuffers().size() == (kLists + kLargeUploads - 1) * frames);
    destroyDevice(device);
}

TEST_CASE("a slot holds at most one kept page more per pooled list than its frames need with none kept", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const uint32_t frames = core::coreOf(device).framesInFlight();
    constexpr uint32_t kLists = 8;
    // One list of eight writes each frame, a different one on each visit to the slot: with no page kept one page per slot
    // would serve every frame, and each writer now keeps the page it claimed.
    for (uint32_t visit = 0; visit < 2 * kLists; ++visit)
    {
        for (uint32_t frame = 0; frame < frames; ++frame)
        {
            recordFrame(device, kLists, [&](std::span<CommandList> lists) { (void)lists[visit % kLists].uploadFrameData(kBytes); });
        }
    }
    CHECK(growths(device) == uint64_t{ kLists } * frames);
    CHECK(core::coreOf(device).arena().pageBuffers().size() <= (1 + kLists) * frames);
    destroyDevice(device);
}
