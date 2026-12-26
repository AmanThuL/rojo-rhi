//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanPresent.cpp
/// @brief Implements Vulkan presentation and acquired-image handoff submissions; `VulkanPresentation.h` declares them.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanPresentation.h"

#include "Base/Assert.h"
#include "Core/Swapchains.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"

#include <atomic>
#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace rojoRHI {
#if defined(ROJORHI_VULKAN_PRESENTS)
    namespace {
        using namespace vulkan;
        constexpr VkPipelineStageFlags2 kAcquireStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

        QueueImpl& graphicsQueue(DeviceImpl& device)
        {
            return device.queues[static_cast<size_t>(QueueType::Graphics)];
        }

        void nameObject(DeviceImpl& device, VkObjectType type, auto handle, std::string_view label)
        {
            setName(device.vki, device.device, type, reinterpret_cast<uint64_t>(handle), label);
        }

        void noteWsiResult(SwapchainImpl& swapchain, VkResult result)
        {
            if (result == VK_ERROR_SURFACE_LOST_KHR)
            {
                swapchain.status = SwapchainStatus::SurfaceLost;
            }
            else if (result == VK_ERROR_OUT_OF_DATE_KHR && swapchain.status != SwapchainStatus::SurfaceLost)
            {
                swapchain.status = SwapchainStatus::OutOfDate;
            }
        }

        VkSemaphore makeBinarySemaphore(DeviceImpl& device, std::string_view label)
        {
            // The default semaphore type is binary, as required for acquisition by VUID-vkAcquireNextImageKHR-semaphore-03265.
            VkSemaphoreCreateInfo info{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
            VkSemaphore semaphore = VK_NULL_HANDLE;
            requireSuccess(device.vkd.vkCreateSemaphore(device.device, &info, nullptr, &semaphore), "vkCreateSemaphore for presentation");
            core::DeviceCounts::add(device.core.counts().nativeCreateCalls);
            nameObject(device, VK_OBJECT_TYPE_SEMAPHORE, semaphore, label);
            return semaphore;
        }

        VkResult createPresentationFence(DeviceImpl& device, std::string_view label, VkFence& fence)
        {
            VkFenceCreateInfo info{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
            const VkResult result = device.vkd.vkCreateFence(device.device, &info, nullptr, &fence);
            if (result == VK_SUCCESS)
            {
                core::DeviceCounts::add(device.core.counts().nativeCreateCalls);
                nameObject(device, VK_OBJECT_TYPE_FENCE, fence, label);
            }
            return result;
        }

        VkResult presentFenceStatus(DeviceImpl& device, VkFence fence)
        {
            if (fence == VK_NULL_HANDLE)
            {
                return VK_SUCCESS;
            }
            const VkResult result = device.vkd.vkGetFenceStatus(device.device, fence);
            core::DeviceCounts::add(device.core.counts().nativeHostCalls);
            return result;
        }

        bool fencePassed(DeviceImpl& device, VkFence fence)
        {
            const VkResult result = presentFenceStatus(device, fence);
            if (result == VK_NOT_READY)
            {
                return false;
            }
            requireSuccess(result, "vkGetFenceStatus for swapchain retirement");
            return true;
        }

        void recyclePresents(DeviceImpl& device, SwapchainGeneration& generation)
        {
            auto& presents = generation.presents;
            while (!presents.empty() && fencePassed(device, presents.front().fence))
            {
                generation.presentPool.push_back(presents.front());
                presents.pop_front();
            }
        }

        PresentSync takePresentSync(DeviceImpl& device, SwapchainImpl& swapchain)
        {
            auto& generation = swapchain.current;
            recyclePresents(device, generation);
            if (!generation.presentPool.empty())
            {
                const PresentSync sync = generation.presentPool.back();
                generation.presentPool.pop_back();
                // Only completed fences enter the pool, and present requires an unsignaled fence (VUID-VkSwapchainPresentFenceInfoKHR-pFences-07758).
                const VkResult reset = device.vkd.vkResetFences(device.device, 1, &sync.fence);
                core::DeviceCounts::add(device.core.counts().nativeHostCalls);
                requireSuccess(reset, "vkResetFences for presentation");
                return sync;
            }
            VkFence fence = VK_NULL_HANDLE;
            requireSuccess(createPresentationFence(device, swapchain.core.label + ".present.fence", fence), "vkCreateFence for presentation");
            return { makeBinarySemaphore(device, swapchain.core.label + ".present"), fence };
        }
    } // namespace

    namespace vulkan {
        // A competing drain must see either the pending acquires or their submitted progress signal.
        // The caller holds acquireMutex until it publishes that signal.
        static bool drainPendingAcquires(
            PresentationState& presentation,
            AcquireSubmit& scratch,
            std::span<const VkSemaphoreSubmitInfo>& waits,
            std::span<const VkCommandBufferSubmitInfo>& buffers
        )
        {
            if (presentation.pendingAcquires.empty())
            {
                return false;
            }
            auto& combinedWaits = scratch.waits;
            auto& combinedBuffers = scratch.buffers;
            combinedWaits.assign(waits.begin(), waits.end());
            combinedBuffers.clear();
            for (const PendingAcquire& pending : presentation.pendingAcquires)
            {
                VkSemaphoreSubmitInfo wait{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
                wait.semaphore = pending.semaphore;
                wait.stageMask = kAcquireStage;
                combinedWaits.push_back(wait);
                if (pending.transition != VK_NULL_HANDLE)
                {
                    VkCommandBufferSubmitInfo buffer{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO };
                    buffer.commandBuffer = pending.transition;
                    combinedBuffers.push_back(buffer);
                }
            }
            // Each transition already provides the execution dependency for all waits in this batch. If there
            // are no transitions, one execution-only barrier serves every repeat acquire.
            if (combinedBuffers.empty())
            {
                VkCommandBufferSubmitInfo buffer{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO };
                buffer.commandBuffer = presentation.acquireBarrier;
                combinedBuffers.push_back(buffer);
            }
            combinedBuffers.insert(combinedBuffers.end(), buffers.begin(), buffers.end());
            waits = combinedWaits;
            buffers = combinedBuffers;
            presentation.pendingAcquires.clear();
            return true;
        }

        void submitGraphicsWithAcquires(
            QueueImpl& queue,
            std::span<const VkSemaphoreSubmitInfo> waits,
            std::span<const VkSemaphoreSubmitInfo> signals,
            std::span<const VkCommandBufferSubmitInfo> buffers,
            std::string_view entry
        )
        {
            DeviceImpl& device = *queue.device;
            auto& presentation = device.presentation;
            auto& scratch = presentation.graphicsAcquires;
            uint64_t spareConsumed = presentation.graphicsWaitedForSpare;
            bool consumed = false;
            std::unique_lock<std::mutex> lock;
            // The caller orders acquire before a batch that uses its image. The release/acquire pair makes the
            // pending acquire or the spare's handoff visible. An unrelated batch can miss a concurrent acquire.
            // endFrame is ordered after every acquire in the frame and consumes any that are still pending.
            if (presentation.acquiresPending.load(std::memory_order_acquire) ||
                presentation.spareAcquireConsumed.load(std::memory_order_acquire) > spareConsumed)
            {
                lock = std::unique_lock(presentation.acquireMutex);
                spareConsumed = presentation.spareAcquireConsumed.load(std::memory_order_relaxed);
                consumed = drainPendingAcquires(presentation, scratch, waits, buffers);
                if (!consumed)
                {
                    lock.unlock();
                }
            }
            if (waits.empty() && signals.empty() && buffers.empty())
            {
                return;
            }

            VkSemaphoreSubmitInfo spareWait;
            if (spareConsumed > presentation.graphicsWaitedForSpare)
            {
                // The first graphics batch to observe the handoff waits at ALL_COMMANDS. The frame signal follows
                // that batch or carries the wait itself.
                spareWait = { VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
                spareWait.semaphore = presentation.spareProgress;
                spareWait.value = spareConsumed;
                spareWait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                if (waits.empty())
                {
                    waits = { &spareWait, 1 };
                }
                else
                {
                    if (!consumed)
                    {
                        scratch.waits.assign(waits.begin(), waits.end());
                    }
                    scratch.waits.push_back(spareWait);
                    waits = scratch.waits;
                }
                // Only this path reads the value, and a failed submission is fatal.
                presentation.graphicsWaitedForSpare = spareConsumed;
            }

            // Compute waits for acquire completion, so acquire progress can share a batch with other signals.
            VkSemaphoreSubmitInfo progress{};
            if (consumed)
            {
                progress = nextProgressSignal(queue);
                if (signals.empty())
                {
                    signals = { &progress, 1 };
                }
                else
                {
                    auto& combinedSignals = presentation.graphicsSignals;
                    combinedSignals.assign(signals.begin(), signals.end());
                    combinedSignals.push_back(progress);
                    signals = combinedSignals;
                }
            }
            if (const VkResult submitted = submitNative(device, queue.native, nullptr, waits, signals, buffers, nullptr); submitted != VK_SUCCESS)
            {
                requireSuccess(submitted, "vkQueueSubmit2 in {}", entry);
            }
            if (consumed)
            {
                queue.progress.value.store(progress.value, std::memory_order_release);
                // Compute reads this watermark under acquireMutex after our release.
                presentation.graphicsAcquireConsumed = progress.value;
                presentation.acquiresPending.store(false, std::memory_order_release);
            }
        }

        // The caller holds the spare submit lock and acquireMutex until the handoff is enqueued and recorded.
        static void submitPendingSpareAcquires(DeviceImpl& device)
        {
            auto& presentation = device.presentation;
            std::span<const VkSemaphoreSubmitInfo> waits;
            std::span<const VkCommandBufferSubmitInfo> buffers;
            if (!drainPendingAcquires(presentation, presentation.spareAcquires, waits, buffers))
            {
                return;
            }

            VkSemaphoreSubmitInfo progress{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
            progress.semaphore = presentation.spareProgress;
            progress.value = presentation.spareAcquireConsumed.load(std::memory_order_relaxed) + 1;
            progress.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            const VkResult result = submitNative(device, presentation.spareQueue, nullptr, waits, { &progress, 1 }, buffers, nullptr);
            if (result != VK_SUCCESS)
            {
                requireSuccess(result, "vkQueueSubmit2 in the swapchain acquire handoff");
            }
            // A graphics batch that sees the cleared flag must also see this watermark.
            presentation.spareAcquireConsumed.store(progress.value, std::memory_order_release);
            presentation.acquiresPending.store(false, std::memory_order_release);
        }

        std::span<const VkSemaphoreSubmitInfo> submitSpareAcquires(
            DeviceImpl& device, std::span<const VkSemaphoreSubmitInfo> waits, VkPipelineStageFlags2 stages
        )
        {
            auto& presentation = device.presentation;
            auto& scratch = presentation.spareAcquires;
            QueueImpl& graphics = graphicsQueue(device);
            uint64_t graphicsConsumed;
            uint64_t spareConsumed;
            {
                std::lock_guard lock(presentation.acquireMutex);
                submitPendingSpareAcquires(device);
                graphicsConsumed = presentation.graphicsAcquireConsumed;
                spareConsumed = presentation.spareAcquireConsumed.load(std::memory_order_relaxed);
            }
            if (graphicsConsumed == 0 && spareConsumed == 0)
            {
                return waits;
            }

            // A Compute batch can use images whose acquire waits were consumed on either queue. Wait for both
            // acquire watermarks in the Compute work batch so the spare handoff can submit independently of graphics.
            auto& combined = scratch.waits;
            combined.assign(waits.begin(), waits.end());
            const auto append = [&](VkSemaphore semaphore, uint64_t value) {
                if (value != 0)
                {
                    VkSemaphoreSubmitInfo wait{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
                    wait.semaphore = semaphore;
                    wait.value = value;
                    wait.stageMask = stages;
                    combined.push_back(wait);
                }
            };
            append(presentation.spareProgress, spareConsumed);
            append(graphics.progress.semaphore, graphicsConsumed);
            return combined;
        }
    } // namespace vulkan
#endif

    void Queue::present([[maybe_unused]] Swapchain handle) noexcept
    {
#if defined(ROJORHI_VULKAN_PRESENTS)
        QueueImpl& queue = QueueImpl::of(*this);
        DeviceImpl& device = *queue.device;
        core::presentImage(device.core, queue.type, core::coreOf(handle));
        SwapchainImpl& swapchain = SwapchainImpl::of(handle);
        const vulkan::PresentSync sync = takePresentSync(device, swapchain);
        VkSemaphoreSubmitInfo signal{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
        signal.semaphore = sync.semaphore;
        // Vulkan's vkQueueSubmit2 description includes all earlier commands in submission order in the signal's first
        // synchronization scope. ALL_COMMANDS preserves that scope and is supported under VUID-vkQueueSubmit2-stageMask-03869.
        signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

        // VUID-VkPresentId2KHR-presentIds-10819 requires rising IDs. The counter spans all generations of this swapchain.
        const uint64_t id = ++swapchain.presentId;
        VkSwapchainPresentFenceInfoKHR fence{ VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR };
        fence.swapchainCount = 1;
        fence.pFences = &sync.fence;
        VkPresentId2KHR ids{ VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR, &fence };
        ids.swapchainCount = 1;
        ids.pPresentIds = &id;
        VkPresentInfoKHR info{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, &fence };
        if (swapchain.presentIds)
        {
            info.pNext = &ids;
        }
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &sync.semaphore;
        info.swapchainCount = 1;
        info.pSwapchains = &swapchain.current.handle;
        info.pImageIndices = &swapchain.imageIndex;

        vulkan::submitGraphicsWithAcquires(queue, {}, { &signal, 1 }, {}, "Queue::present");
        // The binary signal has only this waiter (VUID-vkQueuePresentKHR-pWaitSemaphores-03268 and
        // VUID-vkQueuePresentKHR-pWaitSemaphores-01294). The acquire lock has been released before entering WSI.
        const VkResult result = device.vkd.vkQueuePresentKHR(queue.native, &info);
        core::DeviceCounts::add(device.core.counts().nativeSubmitCalls);
        // The vkQueuePresentKHR description still enqueues queue operations for OUT_OF_DATE and SURFACE_LOST.
        swapchain.current.presents.push_back(sync);
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR)
        {
            noteWsiResult(swapchain, result);
        }
        else if (result != VK_SUBOPTIMAL_KHR)
        {
            vulkan::requireSuccess(result, "vkQueuePresentKHR in Queue::present");
        }
        // Only a swapchain bounded by the display waits on these.
        if ((result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) && swapchain.bound == LatencyBound::Display)
        {
            swapchain.current.lastPresentId = id;
        }
#else
        core::checkObject(m_impl, "Queue");
        vulkan::notImplemented("Queue::present");
#endif
    }
} // namespace rojoRHI
