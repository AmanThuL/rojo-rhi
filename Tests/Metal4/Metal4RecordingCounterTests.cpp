//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4RecordingCounterTests.cpp
/// @brief Pins the native calls per recorded operation of the Metal 4 backend, measured as the overhead note measures them.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <span>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint64_t kBytes = 256;

    constexpr uint32_t kLow = 100;
    constexpr uint32_t kHigh = 1000;
    constexpr uint32_t kSubmitLow = 10;

    struct Fixture
    {
        Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
        uint32_t measures = 0;
        Buffer source;
        Buffer target;

        Fixture()
        {
            // A constructor that throws never runs its destructor, so a failed creation destroys the device here.
            try
            {
                source = test::requireCreated(
                    device.createBuffer({ .size = kBytes * kHigh, .usage = BufferUsage::ShaderWrite, .label = "test.source" }), "source buffer"
                );
                target = test::requireCreated(
                    device.createBuffer({ .size = kBytes * kHigh, .usage = BufferUsage::ShaderWrite, .label = "test.target" }), "target buffer"
                );
            }
            catch (...)
            {
                destroyDevice(device);
                throw;
            }
        }

        ~Fixture()
        {
            destroyDevice(device);
        }

        Fixture(const Fixture&) = delete;

        Fixture& operator=(const Fixture&) = delete;

        // The counters' growth from before the list is acquired to after the wait.
        Counters measure(QueueType type, uint32_t count, const std::function<void(CommandList, uint32_t)>& record)
        {
            // Created before the frame and the list open: a failed creation unwinds into a destructor that destroys the device.
            const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
            device.beginFrame();
            const Counters before = device.counters();
            // A label new to every measure makes every acquisition set it, so the fixed calls of a low and a high count match.
            CommandList list = device.acquireCommandList(type, std::format("test.list.{}", measures++));
            for (uint32_t index = 0; index < count; ++index)
            {
                record(list, index);
            }
            list.end();
            const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
            device.queue(type).submit(std::array{ list }, {}, signal);
            REQUIRE(device.wait({ fence, 1 }, UINT64_MAX));
            const Counters after = device.counters();
            if (type != QueueType::Graphics)
            {
                // The graphics queue waits for the other queue's work before the frame ends (VU-rojo-device-0006).
                device.queue(QueueType::Graphics).submit({}, signal);
            }
            device.endFrame();
            return Counters{ .nativeRecordCalls = after.nativeRecordCalls - before.nativeRecordCalls,
                             .nativeSubmitCalls = after.nativeSubmitCalls - before.nativeSubmitCalls,
                             .nativeBarriers = after.nativeBarriers - before.nativeBarriers };
        }
    };

    uint64_t perOperation(const Counters& low, const Counters& high, uint64_t Counters::* field)
    {
        const uint64_t grown = high.*field - low.*field;
        REQUIRE(grown % (kHigh - kLow) == 0);
        return grown / (kHigh - kLow);
    }

    GlobalBarrier copyToCopy()
    {
        return GlobalBarrier{
            .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyRead | Access::CopyWrite
        };
    }
} // namespace

TEST_CASE("uploadFrameData of 256 bytes makes no native call", "[metal4]")
{
    Fixture fixture;
    const std::vector<std::byte> bytes(kBytes);
    const auto record = [&](CommandList list, uint32_t) { list.uploadFrameData(bytes); };
    const Counters low = fixture.measure(QueueType::Graphics, kLow, record);
    const Counters high = fixture.measure(QueueType::Graphics, kHigh, record);
    const uint64_t records = perOperation(low, high, &Counters::nativeRecordCalls);
    const uint64_t submits = perOperation(low, high, &Counters::nativeSubmitCalls);
    CHECK(records == 0);
    CHECK(submits == 0);
}

TEST_CASE("copyBuffer of 256 bytes is one native call", "[metal4]")
{
    Fixture fixture;
    const auto record = [&](CommandList list, uint32_t index) { list.copyBuffer(fixture.source, index * kBytes, fixture.target, index * kBytes, kBytes); };
    const Counters low = fixture.measure(QueueType::Graphics, kLow, record);
    const Counters high = fixture.measure(QueueType::Graphics, kHigh, record);
    const uint64_t records = perOperation(low, high, &Counters::nativeRecordCalls);
    CHECK(records == 1);
}

TEST_CASE("an equal-byte fill is one native call and an unequal one five once the encoder holds the kernel pipeline", "[metal4]")
{
    Fixture fixture;
    const auto equal = [&](CommandList list, uint32_t index) { list.fillBuffer(fixture.target, index * kBytes, kBytes, 0x5A5A5A5Au); };
    const auto unequal = [&](CommandList list, uint32_t index) { list.fillBuffer(fixture.target, index * kBytes, kBytes, 0x01020304u); };
    const Counters equalLow = fixture.measure(QueueType::Graphics, kLow, equal);
    const Counters equalHigh = fixture.measure(QueueType::Graphics, kHigh, equal);
    const uint64_t equalCalls = perOperation(equalLow, equalHigh, &Counters::nativeRecordCalls);
    CHECK(equalCalls == 1);
    const Counters unequalLow = fixture.measure(QueueType::Graphics, kLow, unequal);
    const Counters unequalHigh = fixture.measure(QueueType::Graphics, kHigh, unequal);
    const uint64_t unequalCalls = perOperation(unequalLow, unequalHigh, &Counters::nativeRecordCalls);
    CHECK(unequalCalls == 5);
}

TEST_CASE("a copy and a Copy-to-Copy global barrier are two native calls and one native barrier, on a Graphics and on a Compute list", "[metal4]")
{
    Fixture fixture;
    const auto record = [&](CommandList list, uint32_t index) {
        list.copyBuffer(fixture.source, index * kBytes, fixture.target, index * kBytes, kBytes);
        list.barrier(std::array{ copyToCopy() });
    };
    for (const QueueType type : { QueueType::Graphics, QueueType::Compute })
    {
        const Counters low = fixture.measure(type, kLow, record);
        const Counters high = fixture.measure(type, kHigh, record);
        const uint64_t records = perOperation(low, high, &Counters::nativeRecordCalls);
        const uint64_t barriers = perOperation(low, high, &Counters::nativeBarriers);
        CHECK(records == 2);
        CHECK(barriers == 1);
    }
}

TEST_CASE("a submission of one list signalling one fence is two native submit calls", "[metal4]")
{
    Fixture fixture;
    // K lists of one copy each are recorded first; the submissions alone are counted.
    const auto submitCount = [&](uint32_t count) {
        // Created before the frame and the lists open, for the same reason as in measure.
        const Fence fence = test::requireCreated(fixture.device.createFence(0, "test.done"), "fence");
        fixture.device.beginFrame();
        std::vector<CommandList> lists;
        for (uint32_t index = 0; index < count; ++index)
        {
            CommandList list = fixture.device.acquireCommandList(QueueType::Graphics, "test.list");
            list.copyBuffer(fixture.source, index * kBytes, fixture.target, index * kBytes, kBytes);
            list.end();
            lists.push_back(list);
        }
        const uint64_t before = fixture.device.counters().nativeSubmitCalls;
        for (uint32_t index = 0; index < count; ++index)
        {
            const std::array<FenceValue, 1> signal{ FenceValue{ fence, index + 1 } };
            fixture.device.queue(QueueType::Graphics).submit(std::span(&lists[index], 1), {}, signal);
        }
        const uint64_t after = fixture.device.counters().nativeSubmitCalls;
        REQUIRE(fixture.device.wait({ fence, count }, UINT64_MAX));
        fixture.device.endFrame();
        return after - before;
    };
    const uint64_t low = submitCount(kSubmitLow);
    const uint64_t high = submitCount(kLow);
    REQUIRE((high - low) % (kLow - kSubmitLow) == 0);
    // The commit and the fence signal; a submission with lists signals no queue progress.
    CHECK((high - low) / (kLow - kSubmitLow) == 2);
}
