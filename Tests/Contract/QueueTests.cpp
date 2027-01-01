//----------------------------------------------------------------------------------------------------------------------
/// @file QueueTests.cpp
/// @brief Tests queues, fences, submission and waiting against chapter 10.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/FencePins.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

using namespace rojoRHI;

namespace {
    Device makeDevice()
    {
        Result<Device> created = createDevice({ .pipelineCacheData = false });
        REQUIRE(created.has_value());
        return *created;
    }

    Fence makeFence(Device device, uint64_t initial)
    {
        Result<Fence> created = device.createFence(initial, "test.fence");
        REQUIRE(created.has_value());
        return *created;
    }
} // namespace

TEST_CASE("Device::queue returns the same queue for a type on every call", "[contract]")
{
    Device device = makeDevice();
    const Queue first = device.queue(QueueType::Compute);
    const Queue second = device.queue(QueueType::Compute);
    // Handles are opaque wrappers; the same queue must accept the same submission through either copy.
    const Fence fence = makeFence(device, 0);
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
    Queue copy = first;
    copy.submit({}, {}, signal);
    CHECK(device.wait({ fence, 1 }, UINT64_MAX));
    CHECK(device.completedValue(fence) == 1);
    Queue other = second;
    const std::array<FenceValue, 1> next{ FenceValue{ fence, 2 } };
    other.submit({}, {}, next);
    CHECK(device.wait({ fence, 2 }, UINT64_MAX));
    CHECK(device.completedValue(fence) == 2);
    destroyDevice(device);
}

TEST_CASE("a new fence reports its initial value", "[contract]")
{
    Device device = makeDevice();
    const Fence zero = makeFence(device, 0);
    const Fence forty = makeFence(device, 41);
    CHECK(device.completedValue(zero) == 0);
    CHECK(device.completedValue(forty) == 41);
    destroyDevice(device);
}

TEST_CASE("createFence accepts an empty label", "[contract]")
{
    Device device = makeDevice();
    CHECK(device.createFence(0, "").has_value());
    destroyDevice(device);
}

TEST_CASE("a submission with no lists signals its fences", "[contract]")
{
    Device device = makeDevice();
    const Fence a = makeFence(device, 0);
    const Fence b = makeFence(device, 5);
    const std::array<FenceValue, 2> signal{ FenceValue{ a, 3 }, FenceValue{ b, 9 } };
    Queue queue = device.queue(QueueType::Graphics);
    queue.submit({}, {}, signal);
    CHECK(device.wait({ a, 3 }, UINT64_MAX));
    CHECK(device.wait({ b, 9 }, UINT64_MAX));
    CHECK(device.completedValue(a) == 3);
    CHECK(device.completedValue(b) == 9);
    destroyDevice(device);
}

TEST_CASE("a submission with no lists is valid with no frame open", "[contract]")
{
    Device device = makeDevice();
    for (const QueueType type : { QueueType::Graphics, QueueType::Compute, QueueType::Copy })
    {
        const Fence fence = makeFence(device, 0);
        Queue queue = device.queue(type);
        const std::array<FenceValue, 1> first{ FenceValue{ fence, 1 } };
        const std::array<FenceValue, 1> second{ FenceValue{ fence, 2 } };
        queue.submit({}, {}, first);
        CHECK(device.wait({ fence, 1 }, UINT64_MAX));
        device.beginFrame();
        device.endFrame();
        queue.submit({}, first, second);
        CHECK(device.wait({ fence, 2 }, UINT64_MAX));
        CHECK(device.completedValue(fence) == 2);
    }
    destroyDevice(device);
}

TEST_CASE("a submission may wait for a value at most the initial value", "[contract]")
{
    Device device = makeDevice();
    const Fence fence = makeFence(device, 4);
    const std::array<FenceValue, 1> wait{ FenceValue{ fence, 4 } };
    Queue queue = device.queue(QueueType::Copy);
    queue.submit({}, wait);
    CHECK(device.completedValue(fence) == 4);
    destroyDevice(device);
}

TEST_CASE("a submission may wait for a value an earlier submission signals", "[contract]")
{
    Device device = makeDevice();
    const Fence fence = makeFence(device, 0);
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 7 } };
    const std::array<FenceValue, 1> wait{ FenceValue{ fence, 7 } };
    device.queue(QueueType::Compute).submit({}, {}, signal);
    device.queue(QueueType::Graphics).submit({}, wait);
    CHECK(device.wait({ fence, 7 }, UINT64_MAX));
    CHECK(device.completedValue(fence) == 7);
    destroyDevice(device);
}

TEST_CASE("a fence value may be signalled again with a greater value", "[contract]")
{
    Device device = makeDevice();
    const Fence fence = makeFence(device, 0);
    Queue queue = device.queue(QueueType::Graphics);
    for (uint64_t value = 1; value <= 3; ++value)
    {
        const std::array<FenceValue, 1> signal{ FenceValue{ fence, value } };
        queue.submit({}, {}, signal);
        CHECK(device.wait({ fence, value }, UINT64_MAX));
        CHECK(device.completedValue(fence) == value);
    }
    destroyDevice(device);
}

TEST_CASE("Device::wait polls with a zero timeout", "[contract]")
{
    Device device = makeDevice();
    const Fence fence = makeFence(device, 2);
    CHECK(device.wait({ fence, 2 }, 0));
    CHECK_FALSE(device.wait({ fence, 3 }, 0));
    destroyDevice(device);
}

TEST_CASE("Device::wait returns true for a value that was signalled", "[contract]")
{
    Device device = makeDevice();
    const Fence fence = makeFence(device, 0);
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 6 } };
    device.queue(QueueType::Graphics).submit({}, {}, signal);
    CHECK(device.wait({ fence, 6 }, UINT64_MAX));
    CHECK(device.wait({ fence, 1 }, UINT64_MAX));
    destroyDevice(device);
}

TEST_CASE("Device::wait times out on a value that is never signalled", "[contract]")
{
    Device device = makeDevice();
    const Fence fence = makeFence(device, 0);
    CHECK_FALSE(device.wait({ fence, 10 }, 1'000));
    destroyDevice(device);
}

TEST_CASE("a destroyed fence's handle is released like any resource", "[contract]")
{
    Device device = makeDevice();
    const Fence fence = makeFence(device, 0);
    device.destroy(fence);
    device.beginFrame();
    device.endFrame();
    destroyDevice(device);
}

// Chapter 01 lets a free-threaded destroy run beside a free-threaded wait, and chapter 02 defers the release: the wait
// holds the fence's native payload, so the frames that retire the destroy release nothing under it.
TEST_CASE("a fence destroyed while another thread waits on it releases nothing under the wait", "[contract]")
{
#ifdef NDEBUG
    const std::vector<bool> validations{ false };
#else
    const std::vector<bool> validations{ false, true };
#endif
    constexpr std::array<uint64_t, 3> kTimeoutsNs{ 1'000'000'000, 4'000'000'000, 16'000'000'000 };
    size_t firstTimeout = 0;
    for (const bool validation : validations)
    {
        INFO("validation " << validation);
        bool conclusive = false;
        bool pinned = false;
        uint32_t pins = 0;
        std::chrono::nanoseconds elapsed{};
        for (size_t i = firstTimeout; i < kTimeoutsNs.size(); ++i)
        {
            const uint64_t timeoutNs = kTimeoutsNs[i];
            const auto half = std::chrono::nanoseconds(timeoutNs / 2);
            INFO("timeoutNs " << timeoutNs);
            Device device = test::requireCreated(createDevice({ .validation = validation, .framesInFlight = 2, .pipelineCacheData = false }), "device");
            const Fence fence = makeFence(device, 0);
            std::atomic<bool> done{ false };
            bool reached = true;
            // Take the time before spawning the waiter: a wait of timeoutNs should not expire much before start + timeoutNs, so
            // less than half elapsed means it must still hold the pin.
            const auto start = std::chrono::steady_clock::now();
            // No submission signals value 1, and a finite wait may name it (VU-rojo-queue-0008 is for an unlimited one).
            std::thread waiter([&] {
                reached = device.wait({ fence, 1 }, timeoutNs);
                done.store(true, std::memory_order_release);
            });
            // The destroy comes once the wait is past its handle check: a destroy before it would make the wait a use of a
            // destroyed fence. Null's wait never blocks, so there it may end first.
            pinned = false;
            while (!done.load(std::memory_order_acquire))
            {
                if (test::fencePinCount(device, fence) == 1)
                {
                    pinned = true;
                    break;
                }
                std::this_thread::yield();
            }
            device.destroy(fence);
            for (uint32_t frame = 0; frame < 3; ++frame)
            {
                device.beginFrame();
                device.queue(QueueType::Graphics).submit({});
                device.endFrame();
            }
            // The third beginFrame retired the destroy. Read the pins before the clock: a stall between the two then makes the
            // attempt inconclusive, not a false release.
            pins = test::fencePinCount(device, fence);
            elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start);
            conclusive = !test::hostWaitsBlock() || elapsed < half;
            waiter.join();
            CHECK_FALSE(reached);
            if (test::hostWaitsBlock() && conclusive)
            {
                CHECK(pinned);
                CHECK(pins == 1);
            }
            CHECK(test::fencePinCount(device, fence) == 0);
            device.beginFrame();
            device.endFrame();
            destroyDevice(device);
            if (conclusive)
            {
                firstTimeout = i;
                break;
            }
            WARN("inconclusive: timeout " << timeoutNs << " ns, elapsed " << elapsed.count() << " ns, pinned " << pinned << ", pins " << pins);
        }
        if (!conclusive)
        {
            FAIL(
                "no conclusive attempt (elapsed " << elapsed.count() << " ns, pinned " << pinned << ", pins " << pins
                                                  << "): the wait took no pin, a destroy or frame blocked behind the wait, or the machine was too slow"
            );
        }
    }
}
