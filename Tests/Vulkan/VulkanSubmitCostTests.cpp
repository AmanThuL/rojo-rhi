//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanSubmitCostTests.cpp
/// @brief Compares RojoRHI and native one-list graphics submissions and measures empty RojoRHI submits.
//----------------------------------------------------------------------------------------------------------------------

#if defined(_WIN32)

#include <rojoRHI/RHI.h>

#include "Support/Vulkan/NativeGraphicsQueue.h"
#include "VulkanCommon.h"

#include <catch2/catch_test_macros.hpp>
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr size_t kWarmupFrames = 1'000;
    constexpr size_t kSampleFrames = 10'000;
    constexpr DeviceDesc kDeviceDesc{};

    struct TestDevice
    {
        Device device;

        ~TestDevice()
        {
            destroyDevice(device);
        }
    };

    LONGLONG counter()
    {
        LARGE_INTEGER ticks{};
        QueryPerformanceCounter(&ticks);
        return ticks.QuadPart;
    }

    void printCost(const char* name, std::vector<LONGLONG>& samples, double nsPerTick)
    {
        std::ranges::sort(samples);
        const double middle = (static_cast<double>(samples[(samples.size() - 1) / 2]) + static_cast<double>(samples[samples.size() / 2])) / 2.0;
        const auto percentile = [&](size_t percent) { return static_cast<double>(samples[(samples.size() * percent + 99) / 100 - 1]) * nsPerTick; };
        std::printf(
            "presentcost: %s n=%zu median_ns=%.3f p90_ns=%.3f p99_ns=%.3f min_ns=%.3f\n",
            name,
            samples.size(),
            middle * nsPerTick,
            percentile(90),
            percentile(99),
            static_cast<double>(samples.front()) * nsPerTick
        );
    }

    void measureSubmits(Device device, bool recordList, Fence fence, uint64_t& fenceValue, std::vector<LONGLONG>& samples)
    {
        Queue graphics = device.queue(QueueType::Graphics);
        for (size_t frame = 0; frame < kWarmupFrames + samples.size(); ++frame)
        {
            device.beginFrame();
            CommandList list;
            std::span<const CommandList> lists;
            if (recordList)
            {
                list = device.acquireCommandList(QueueType::Graphics, "test.vulkan.submitCost");
                const GlobalBarrier barrier{ .srcStage = Stage::Copy, .dstStage = Stage::Copy };
                list.barrier({ &barrier, 1 });
                list.end();
                lists = { &list, 1 };
            }

            FenceValue signal;
            std::span<const FenceValue> signals;
            if (fence.bits != 0)
            {
                signal = { fence, ++fenceValue };
                signals = { &signal, 1 };
            }
            if (frame < kWarmupFrames)
            {
                graphics.submit(lists, {}, signals);
            }
            else
            {
                const LONGLONG before = counter();
                graphics.submit(lists, {}, signals);
                const LONGLONG after = counter();
                samples[frame - kWarmupFrames] = after - before;
            }
            device.endFrame();
        }
    }

    class NativeSubmits
    {
      public:
        explicit NativeSubmits(Device device) : m_native(test::nativeGraphicsQueue(device))
        {
        }

        ~NativeSubmits()
        {
            const auto& vkd = m_native.vkd;
            vulkan::requireSuccess(vkd.vkQueueWaitIdle(m_native.queue), "vkQueueWaitIdle after native submit cost");
            if (m_timeline != VK_NULL_HANDLE)
            {
                vkd.vkDestroySemaphore(m_native.device, m_timeline, nullptr);
            }
            if (m_pool != VK_NULL_HANDLE)
            {
                vkd.vkDestroyCommandPool(m_native.device, m_pool, nullptr);
            }
        }

        NativeSubmits(const NativeSubmits&) = delete;
        NativeSubmits& operator=(const NativeSubmits&) = delete;

        void create()
        {
            const auto& vkd = m_native.vkd;
            const VkDevice device = m_native.device;
            VkCommandPoolCreateInfo pool{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
            pool.queueFamilyIndex = m_native.family;
            REQUIRE(vkd.vkCreateCommandPool(device, &pool, nullptr, &m_pool) == VK_SUCCESS);
            VkCommandBufferAllocateInfo allocate{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            allocate.commandPool = m_pool;
            allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocate.commandBufferCount = 1;
            REQUIRE(vkd.vkAllocateCommandBuffers(device, &allocate, &m_buffer) == VK_SUCCESS);
            VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
            REQUIRE(vkd.vkBeginCommandBuffer(m_buffer, &begin) == VK_SUCCESS);

            // Stage::Copy covers copies and clears. Both access masks default to None.
            constexpr VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT;
            const VkMemoryBarrier2 barrier{ .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = stages, .dstStageMask = stages };
            VkDependencyInfo dependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
            dependency.memoryBarrierCount = 1;
            dependency.pMemoryBarriers = &barrier;
            vkd.vkCmdPipelineBarrier2(m_buffer, &dependency);
            REQUIRE(vkd.vkEndCommandBuffer(m_buffer) == VK_SUCCESS);

            const VkSemaphoreTypeCreateInfo type{ VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0 };
            const VkSemaphoreCreateInfo semaphore{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type };
            REQUIRE(vkd.vkCreateSemaphore(device, &semaphore, nullptr, &m_timeline) == VK_SUCCESS);
        }

        void idle() const
        {
            REQUIRE(m_native.vkd.vkQueueWaitIdle(m_native.queue) == VK_SUCCESS);
        }

        void measure(bool withFence, std::vector<LONGLONG>& samples)
        {
            const auto& vkd = m_native.vkd;
            const VkQueue queue = m_native.queue;
            VkCommandBufferSubmitInfo commands{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO };
            commands.commandBuffer = m_buffer;
            VkSemaphoreSubmitInfo signal{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
            signal.semaphore = m_timeline;
            signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            VkSubmitInfo2 submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
            submit.commandBufferInfoCount = 1;
            submit.pCommandBufferInfos = &commands;
            VkSubmitInfo2 pace{ VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
            pace.signalSemaphoreInfoCount = 1;
            pace.pSignalSemaphoreInfos = &signal;
            if (withFence)
            {
                submit.signalSemaphoreInfoCount = 1;
                submit.pSignalSemaphoreInfos = &signal;
            }

            for (size_t frame = 0; frame < kWarmupFrames + samples.size(); ++frame)
            {
                signal.value = ++m_value;
                if (frame >= kDeviceDesc.framesInFlight)
                {
                    const uint64_t retired = signal.value - kDeviceDesc.framesInFlight;
                    VkSemaphoreWaitInfo wait{ VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
                    wait.semaphoreCount = 1;
                    wait.pSemaphores = &m_timeline;
                    wait.pValues = &retired;
                    if (const VkResult result = vkd.vkWaitSemaphores(m_native.device, &wait, UINT64_MAX); result != VK_SUCCESS)
                    {
                        FAIL("vkWaitSemaphores failed with " << result);
                    }
                }

                VkResult result;
                if (frame < kWarmupFrames)
                {
                    result = vkd.vkQueueSubmit2(queue, 1, &submit, VK_NULL_HANDLE);
                }
                else
                {
                    const LONGLONG before = counter();
                    result = vkd.vkQueueSubmit2(queue, 1, &submit, VK_NULL_HANDLE);
                    const LONGLONG after = counter();
                    samples[frame - kWarmupFrames] = after - before;
                }
                if (result != VK_SUCCESS)
                {
                    FAIL("vkQueueSubmit2 failed with " << result);
                }
                if (!withFence)
                {
                    // Like endFrame, the pacing signal follows the measured submit outside the timed span.
                    if (const VkResult paced = vkd.vkQueueSubmit2(queue, 1, &pace, VK_NULL_HANDLE); paced != VK_SUCCESS)
                    {
                        FAIL("vkQueueSubmit2 for the pacing signal failed with " << paced);
                    }
                }
            }
        }

      private:
        test::NativeGraphicsQueue m_native;
        VkCommandPool m_pool = VK_NULL_HANDLE;
        VkCommandBuffer m_buffer = VK_NULL_HANDLE;
        VkSemaphore m_timeline = VK_NULL_HANDLE;
        uint64_t m_value = 0;
    };
} // namespace

TEST_CASE("Vulkan cost: one graphics submit", "[.][presentcost]")
{
    LARGE_INTEGER frequency{};
    REQUIRE(QueryPerformanceFrequency(&frequency) != 0);
    REQUIRE(frequency.QuadPart > 0);
    const double nsPerTick = 1.0e9 / static_cast<double>(frequency.QuadPart);
    std::vector<LONGLONG> samples(kSampleFrames);

    const Result<Device> created = createDevice(kDeviceDesc);
    if (!created && created.error().category == ErrorCategory::Unsupported)
    {
        SKIP(created.error().message);
    }
    INFO((created ? "ok" : created.error().message));
    REQUIRE(created.has_value());
    TestDevice test{ *created };
    NativeSubmits native(test.device);
    native.create();
    const Result<Fence> fence = test.device.createFence(0, "test.vulkan.submitCost");
    REQUIRE(fence.has_value());
    uint64_t fenceValue = 0;
    for (const bool withFence : { false, true })
    {
        for (int round = 0; round < 2; ++round)
        {
            measureSubmits(test.device, true, withFence ? *fence : Fence{}, fenceValue, samples);
            native.idle();
            printCost(withFence ? "graphics_submit_k1_fence" : "graphics_submit_k1", samples, nsPerTick);
            native.measure(withFence, samples);
            native.idle();
            printCost(withFence ? "graphics_submit_k1_fence_native" : "graphics_submit_k1_native", samples, nsPerTick);
        }
    }
    measureSubmits(test.device, false, {}, fenceValue, samples);
    printCost("graphics_submit_empty", samples, nsPerTick);
    test.device.destroy(*fence);
}

#endif
