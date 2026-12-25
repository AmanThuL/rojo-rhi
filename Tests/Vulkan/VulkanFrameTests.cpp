//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanFrameTests.cpp
/// @brief Tests Vulkan frame pacing, queue progress and the semaphores of destroyed fences, and the shared-queue locks.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "VulkanDevice.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>

using namespace rojoRHI;

namespace {
    Device makeDevice(uint32_t framesInFlight = 2)
    {
        Result<Device> created = createDevice({ .framesInFlight = framesInFlight, .pipelineCacheData = false });
        REQUIRE(created.has_value());
        return *created;
    }

    uint64_t counterValue(const DeviceImpl& impl, VkSemaphore semaphore)
    {
        uint64_t value = 0;
        REQUIRE(impl.vkd.vkGetSemaphoreCounterValue(impl.device, semaphore, &value) == VK_SUCCESS);
        return value;
    }

    Fence makeFence(Device device, uint64_t initial)
    {
        Result<Fence> created = device.createFence(initial, "test.fence");
        REQUIRE(created.has_value());
        return *created;
    }
} // namespace

TEST_CASE("each Vulkan frame's end signals the frame semaphore with its number, and a reused slot waits for it", "[vulkan]")
{
    Device device = makeDevice(2);
    DeviceImpl& impl = DeviceImpl::of(device);
    for (int frame = 1; frame <= 5; ++frame)
    {
        device.beginFrame();
        device.endFrame();
    }
    // The fifth frame began after waiting for the third, the one framesInFlight before it reused the slot of.
    CHECK(counterValue(impl, impl.frames.semaphore()) >= 3);
    destroyDevice(device);
}

TEST_CASE("Vulkan Compute and Copy signal queue progress for fence-only submissions", "[vulkan]")
{
    Device device = makeDevice();
    DeviceImpl& impl = DeviceImpl::of(device);
    const Fence fence = makeFence(device, 0);
    uint64_t value = 0;
    for (const QueueType type : { QueueType::Graphics, QueueType::Compute, QueueType::Copy })
    {
        const std::array<FenceValue, 1> signal{ FenceValue{ fence, ++value } };
        device.queue(type).submit({}, {}, signal);
        CHECK(device.wait({ fence, value }, UINT64_MAX));
    }
    const QueueImpl& graphics = impl.queues[static_cast<size_t>(QueueType::Graphics)];
    const QueueImpl& compute = impl.queues[static_cast<size_t>(QueueType::Compute)];
    const QueueImpl& copy = impl.queues[static_cast<size_t>(QueueType::Copy)];
    CHECK(graphics.progress.value.load() == 0);
    CHECK(counterValue(impl, graphics.progress.semaphore) == 0);
    CHECK(compute.progress.value.load() == 1);
    CHECK(copy.progress.value.load() == 1);
    // The progress signal is a later batch than the fence's, so reaching the fence does not prove it; wait for it.
    CHECK(vulkan::waitSemaphore(impl, compute.progress.semaphore, 1, UINT64_MAX, "the test"));
    CHECK(vulkan::waitSemaphore(impl, copy.progress.semaphore, 1, UINT64_MAX, "the test"));
    CHECK(counterValue(impl, compute.progress.semaphore) == 1);
    CHECK(counterValue(impl, copy.progress.semaphore) == 1);

    // A submission with nothing to wait for or signal reaches no queue.
    device.queue(QueueType::Graphics).submit({}, {}, {});
    device.queue(QueueType::Compute).submit({}, {}, {});
    CHECK(graphics.progress.value.load() == 0);
    CHECK(compute.progress.value.load() == 1);
    destroyDevice(device);
}

#if defined(ROJORHI_VULKAN_PRESENTS)
TEST_CASE("Vulkan graphics submits on a device that never presents signal no queue progress", "[vulkan]")
{
    constexpr uint32_t framesInFlight = 2;
    constexpr uint64_t waitNs = 2'000'000'000;
    Device device = makeDevice(framesInFlight);
    DeviceImpl& impl = DeviceImpl::of(device);
    if (impl.presentation.spareQueue == VK_NULL_HANDLE)
    {
        destroyDevice(device);
        SKIP("the device has no spare graphics queue");
    }
    Queue graphics = device.queue(QueueType::Graphics);
    const auto& progress = QueueImpl::of(graphics).progress;
    const Fence fence = makeFence(device, 0);
    for (uint64_t frame = 1; frame <= 6; ++frame)
    {
        const uint64_t retired = frame > framesInFlight ? frame - framesInFlight : 0;
        if (retired != 0)
        {
            REQUIRE(vulkan::waitSemaphore(impl, impl.frames.semaphore(), retired, waitNs, "the test"));
        }
        device.beginFrame();
        CHECK(device.completedValue(fence) >= retired);
        graphics.submit({});
        const FenceValue signal{ fence, frame };
        if (frame % 2 == 0)
        {
            CommandList list = device.acquireCommandList(QueueType::Graphics, "test.graphicsProgress");
            const GlobalBarrier barrier{ .srcStage = Stage::Copy, .dstStage = Stage::Copy };
            list.barrier({ &barrier, 1 });
            list.end();
            graphics.submit({ &list, 1 }, {}, { &signal, 1 });
        }
        else
        {
            graphics.submit({}, {}, { &signal, 1 });
        }
        device.endFrame();
        CHECK(progress.value.load() == 0);
        CHECK(counterValue(impl, progress.semaphore) == 0);
    }
    REQUIRE(vulkan::waitSemaphore(impl, impl.frames.semaphore(), 6, waitNs, "the test"));
    CHECK(device.completedValue(fence) == 6);
    CHECK(counterValue(impl, progress.semaphore) == 0);
    device.destroy(fence);
    destroyDevice(device);
}
#endif

TEST_CASE("a destroyed fence's semaphore is released once its frame retires and its queues have passed it", "[vulkan]")
{
    Device device = makeDevice(2);
    DeviceImpl& impl = DeviceImpl::of(device);
    const Fence fence = makeFence(device, 0);
    // Submitted between frames, so it belongs to no frame and needs no join into one (VU-rojo-device-0006); it signals
    // the compute queue's progress.
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
    device.queue(QueueType::Compute).submit({}, {}, signal);
    REQUIRE(device.wait({ fence, 1 }, UINT64_MAX));
    device.beginFrame();
    device.destroy(fence);
    device.endFrame();
    // The frame that destroyed it retires when its slot is reused, two frames later. The compute queue has passed the
    // signal by then, so the retirement keeps the semaphore and releases it in the same call. A queue that has not passed
    // it cannot be arranged: the core refuses a wait for a value no submission signals, and there is no CPU signal.
    for (int frame = 0; frame < 2; ++frame)
    {
        device.beginFrame();
        device.endFrame();
    }
    CHECK(impl.frames.keptCount() == 0);
    // Teardown destroys whatever is still kept; the validation layer reports a semaphore left alive.
    const Fence later = makeFence(device, 0);
    device.destroy(later);
    destroyDevice(device);
}

TEST_CASE("VkQueue aliases share a submit lock and the spare has one even when distinct", "[vulkan]")
{
    DeviceImpl impl(DeviceDesc{});
    // Distinct work queues need no lock. Compute acquire handoffs use the spare's lock.
    impl.queues[0].native = reinterpret_cast<VkQueue>(uintptr_t{ 0x10 });
    impl.queues[1].native = reinterpret_cast<VkQueue>(uintptr_t{ 0x20 });
    impl.queues[2].native = reinterpret_cast<VkQueue>(uintptr_t{ 0x30 });
#if defined(ROJORHI_VULKAN_PRESENTS)
    impl.presentation.spareQueue = reinterpret_cast<VkQueue>(uintptr_t{ 0x40 });
#endif
    vulkan::assignSubmitLocks(impl);
    CHECK(impl.queues[0].submitLock == nullptr);
    CHECK(impl.queues[1].submitLock == nullptr);
    CHECK(impl.queues[2].submitLock == nullptr);
#if defined(ROJORHI_VULKAN_PRESENTS)
    CHECK(impl.presentation.spareSubmitLock == &impl.submitLocks[4]);
#endif

    // Compute, Copy and the spare share the Compute lock.
    impl.queues[2].native = impl.queues[1].native;
#if defined(ROJORHI_VULKAN_PRESENTS)
    impl.presentation.spareQueue = impl.queues[1].native;
#endif
    vulkan::assignSubmitLocks(impl);
    CHECK(impl.queues[0].submitLock == nullptr);
    CHECK(impl.queues[1].submitLock == &impl.submitLocks[1]);
    CHECK(impl.queues[2].submitLock == &impl.submitLocks[1]);
#if defined(ROJORHI_VULKAN_PRESENTS)
    CHECK(impl.presentation.spareSubmitLock == &impl.submitLocks[1]);
    impl.presentation.spareQueue = VK_NULL_HANDLE;
#endif

    // All three on the graphics VkQueue: the graphics lock.
    impl.queues[1].native = impl.queues[0].native;
    impl.queues[2].native = impl.queues[0].native;
    vulkan::assignSubmitLocks(impl);
    for (const QueueImpl& queue : impl.queues)
    {
        CHECK(queue.submitLock == &impl.submitLocks[0]);
    }
    // The handles are not real, so nothing is destroyed: the state goes without a teardown.
    for (QueueImpl& queue : impl.queues)
    {
        queue.native = VK_NULL_HANDLE;
    }
}
