//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanQueueTests.cpp
/// @brief Tests work that fences hand between Vulkan queues, on their own and on one shared VkQueue, and its lock's cost.
//----------------------------------------------------------------------------------------------------------------------

#include <rojoRHI/RHI.h>

#include "TestSeams.h"
#include "VulkanDevice.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint64_t kBytes = 64 * 1024;

    Device makeDevice()
    {
        Result<Device> created = createDevice({ .framesInFlight = 2, .pipelineCacheData = false });
        REQUIRE(created.has_value());
        return *created;
    }

    std::vector<std::byte> pattern(uint64_t size, uint32_t seed)
    {
        std::vector<std::byte> bytes(size);
        for (uint64_t i = 0; i < size; ++i)
        {
            bytes[i] = static_cast<std::byte>((i * 31 + seed) & 0xFF);
        }
        return bytes;
    }

    Fence makeFence(Device device, const char* label)
    {
        Result<Fence> fence = device.createFence(0, label);
        REQUIRE(fence.has_value());
        return *fence;
    }

    Buffer makeBuffer(Device device, Memory memory, std::span<const std::byte> initial = {})
    {
        Result<Buffer> buffer = device.createBuffer({ .size = kBytes, .memory = memory, .label = "test.queues" }, initial);
        REQUIRE(buffer.has_value());
        return *buffer;
    }

    CommandList copyList(Device device, QueueType type, Buffer source, Buffer destination)
    {
        CommandList list = device.acquireCommandList(type, "test.queues.copy");
        list.copyBuffer(source, 0, destination, 0, kBytes);
        list.end();
        return list;
    }

    // `first` copies the source into the middle buffer and signals A = 1; `second` waits for A = 1, copies the middle buffer
    // into the readback buffer and signals B = 1; the graphics queue then waits for B = 1 and signals A = 2, which the host
    // waits for. One of `first` and `second` is Graphics.
    // A wait's value is always submitted for signal before the wait (VU-rojo-queue-0007), so on one shared VkQueue every
    // signal precedes the waits on it in submission order and nothing can deadlock.
    void handOff(Device device, QueueType first, QueueType second)
    {
        const std::vector<std::byte> expected = pattern(kBytes, static_cast<uint32_t>(first) * 3 + static_cast<uint32_t>(second));
        const Buffer source = makeBuffer(device, Memory::Upload, expected);
        const Buffer middle = makeBuffer(device, Memory::Gpu);
        const Buffer readback = makeBuffer(device, Memory::Readback);
        const Fence a = makeFence(device, "test.queues.a");
        const Fence b = makeFence(device, "test.queues.b");
        device.beginFrame();
        const std::array firstLists{ copyList(device, first, source, middle) };
        const std::array secondLists{ copyList(device, second, middle, readback) };
        const std::array signalA1{ FenceValue{ a, 1 } };
        const std::array signalB1{ FenceValue{ b, 1 } };
        const std::array waitB1{ FenceValue{ b, 1 } };
        const std::array signalA2{ FenceValue{ a, 2 } };
        device.queue(first).submit(firstLists, {}, signalA1);
        device.queue(second).submit(secondLists, signalA1, signalB1);
        // The Compute or Copy lists are joined into the frame's Graphics work by this wait (VU-rojo-device-0006), and it
        // follows A = 1's submission through B = 1, as a second queue's signal of A must (VU-rojo-queue-0009).
        device.queue(QueueType::Graphics).submit({}, waitB1, signalA2);
        device.endFrame();
        REQUIRE(device.wait(FenceValue{ a, 2 }, UINT64_MAX));
        const std::byte* read = device.cpuPointer(readback);
        CHECK(std::memcmp(read, expected.data(), kBytes) == 0);
        device.destroy(a);
        device.destroy(b);
        device.destroy(source);
        device.destroy(middle);
        device.destroy(readback);
    }

    // The mean of `count` fence-only Copy submissions, each one `vkQueueSubmit2`, in nanoseconds.
    double submitNanoseconds(Device device, uint32_t count)
    {
        const Fence fence = makeFence(device, "test.queues.lock");
        Queue copy = device.queue(QueueType::Copy);
        const auto start = std::chrono::steady_clock::now();
        for (uint32_t i = 1; i <= count; ++i)
        {
            const std::array signal{ FenceValue{ fence, i } };
            copy.submit({}, {}, signal);
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        REQUIRE(device.wait(FenceValue{ fence, count }, UINT64_MAX));
        device.destroy(fence);
        return std::chrono::duration<double, std::nano>(elapsed).count() / count;
    }
} // namespace

TEST_CASE("Graphics handoffs with Copy and Compute complete on distinct and shared Vulkan queues", "[vulkan]")
{
    std::optional<vulkan::ForceSharedQueues> shared;
    std::optional<vulkan::ForceGraphicsQueueCount> limit;
    SECTION("the device's queue allocation")
    {
    }
    SECTION("one shared VkQueue")
    {
        shared.emplace();
    }
    SECTION("two graphics-family queues with a spare")
    {
        limit.emplace(2);
    }
    Device device = makeDevice();
    const DeviceImpl& impl = DeviceImpl::of(device);
    const QueueImpl& graphics = impl.queues[static_cast<size_t>(QueueType::Graphics)];
    const QueueImpl& copy = impl.queues[static_cast<size_t>(QueueType::Copy)];
    const auto& spare = impl.queueChoice.spare;
    const uint32_t count = impl.queueChoice.count(graphics.slot.family);
    if (limit)
    {
        if (!spare)
        {
            destroyDevice(device);
            SKIP("the device has no spare graphics queue");
        }
        CHECK(count == 2);
    }
    CHECK((copy.native == graphics.native) == (shared.has_value() || (!spare && count < 3)));
    if (spare && count < 4)
    {
        VkQueue nativeSpare = VK_NULL_HANDLE;
        impl.vkd.vkGetDeviceQueue(impl.device, spare->family, spare->index, &nativeSpare);
        CHECK(copy.native == nativeSpare);
        if (count == 2)
        {
            CHECK(impl.queues[static_cast<size_t>(QueueType::Compute)].native == nativeSpare);
        }
    }
    handOff(device, QueueType::Graphics, QueueType::Copy);
    handOff(device, QueueType::Copy, QueueType::Graphics);
    handOff(device, QueueType::Graphics, QueueType::Compute);
    handOff(device, QueueType::Compute, QueueType::Graphics);
    destroyDevice(device);
}

TEST_CASE("Vulkan accepts an empty tile mapping batch without a native queue call", "[vulkan]")
{
    Device device = makeDevice();
    const uint64_t submitsBefore = device.counters().nativeSubmitCalls;
    device.queue(QueueType::Graphics).mapTiles({});
    CHECK(device.counters().nativeSubmitCalls == submitsBefore);
    destroyDevice(device);
}

// Hidden: an informal reading of the lock, run as "[lock]" in a drained Release run, never a budget row. Each submission on a
// shared VkQueue takes one uncontended std::mutex; the difference between the two means is that lock's cost plus noise. It
// carries no [vulkan] tag, since a tag filter selects hidden cases and the contract entry would time it under validation.
TEST_CASE("a fence-only Copy submission's mean CPU time, on its own queue and on one shared VkQueue", "[.][lock]")
{
    constexpr uint32_t kCount = 20'000;
    std::array<double, 2> means = {};
    for (size_t round = 0; round < 3; ++round)
    {
        for (const bool shared : { false, true })
        {
            std::optional<vulkan::ForceSharedQueues> seam;
            if (shared)
            {
                seam.emplace();
            }
            Device device = makeDevice();
            static_cast<void>(submitNanoseconds(device, 1'000));
            const double mean = submitNanoseconds(device, kCount);
            means[shared ? 1 : 0] = round == 0 ? mean : std::min(means[shared ? 1 : 0], mean);
            destroyDevice(device);
        }
    }
    WARN("fence-only Copy submission, best mean of 3 rounds of " << kCount << ": own queue " << means[0] << " ns, shared VkQueue " << means[1] << " ns");
    CHECK(means[0] > 0.0);
    CHECK(means[1] > 0.0);
}
