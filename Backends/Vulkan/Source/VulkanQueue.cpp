//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanQueue.cpp
/// @brief Implements Vulkan command-list submission, fence waits and signals, and the sparse mapping stub.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanDevice.h"

#include <rojoRHI/RHI.h>

#include "Core/CommandLists.h"
#include "Core/DeviceCore.h"
#include "Core/Fences.h"
#include "Core/Sparse.h"
#include "Core/Swapchains.h"
#include "Core/Tracker/References.h"
#include "Core/Tracker/Tracker.h"
#include "VulkanCommon.h"
#include "VulkanFences.h"
#include "VulkanSubmitTiming.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <span>

namespace rojoRHI {
    void Queue::submit(std::span<const CommandList> lists, std::span<const FenceValue> wait, std::span<const FenceValue> signal) noexcept
    {
        QueueImpl& queue = QueueImpl::of(*this);
        DeviceImpl& device = *queue.device;
        core::DeviceCore& core = device.core;
        core::submitLists(core, queue.type, lists);
        VkPipelineStageFlags2 swapchainBarrierStages = 0;
#if defined(_WIN32)
        if (queue.type == QueueType::Compute)
        {
            for (const CommandList list : lists)
            {
                swapchainBarrierStages |= CommandListImpl::of(list).native.swapchainBarrierStages;
            }
        }
#endif
        {
            const bool hasCallerWork =
                !lists.empty() || !signal.empty() ||
                (queue.type == QueueType::Graphics ? std::ranges::any_of(wait, [](const FenceValue& entry) { return entry.value != 0; }) : !wait.empty());
            const auto locks = vulkan::lockSubmitQueues(queue, swapchainBarrierStages, hasCallerWork);
            // Take any submit locks before the validation tracker lock, which covers replay and native submission.
            const core::TrackerLock tracked = core::lockTracker(core);
            core::checkSubmitRecords(core, wait, signal);
            core::replayLists(core, queue.type, lists, wait, signal, tracked);
            // The signals are recorded before the queue can reach them, so a value completedValue observes is never above
            // the greatest value submitted for signal (VU-rojo-queue-0008 reads both).
            core::recordSignals(core, signal, core::SignalCompletion::Later);
            // Every list goes in one call, after any prerecorded acquire barriers and between the waits and the signals.
            queue.buffers.clear();
            for (const CommandList list : lists)
            {
                const vulkan::ListNative& native = CommandListImpl::of(list).native;
                VkCommandBufferSubmitInfo info{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO };
                info.commandBuffer = native.commands;
                queue.buffers.push_back(info);
            }
            // checkSubmit has accepted every fence, so their semaphores are read without a lock. The queue's vectors keep
            // their storage, and calls on one queue are serialized by the caller.
            queue.waits.clear();
            for (const FenceValue& entry : wait)
            {
                // Every fence has reached zero, so a wait for it orders nothing.
                if (entry.value == 0)
                {
                    continue;
                }
                VkSemaphoreSubmitInfo info{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
                info.semaphore = static_cast<VkSemaphore>(core.pool<Fence>().native(entry.fence));
                info.value = entry.value;
                info.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                queue.waits.push_back(info);
            }
            queue.signals.clear();
            for (const FenceValue& entry : signal)
            {
                VkSemaphoreSubmitInfo info{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
                info.semaphore = static_cast<VkSemaphore>(core.pool<Fence>().native(entry.fence));
                info.value = entry.value;
                info.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                queue.signals.push_back(info);
            }
            // The frame signal follows the frame's graphics submissions. Their fence waits join Compute and Copy
            // command-list submissions (VU-rojo-device-0006). A fence-only Compute or Copy submission joins no frame,
            // and a join through one of several signals leaves the other signals unordered. Either submission adds a
            // second batch whose queue progress signal follows the caller's signals. A destroyed fence's semaphore
            // is kept until the queue passes this point.
            const bool joined = !lists.empty() && signal.size() <= 1;
            const bool signalsProgress = queue.type != QueueType::Graphics && !joined && (!wait.empty() || !signal.empty());
            vulkan::submitNative(queue, queue.waits, queue.signals, queue.buffers, signalsProgress, "Queue::submit", swapchainBarrierStages);
        }
        if (!lists.empty())
        {
            if (vulkan::SubmitTimingState* timing = queue.timing.load(std::memory_order_relaxed))
            {
                std::atomic_thread_fence(std::memory_order_acquire);
                vulkan::noteSubmitTiming(*timing, lists);
            }
        }
        // The objects the lists name stay counted until replay has read them; the counts go outside the tracker's lock.
        core::releaseSubmitted(lists);
    }

    // A non-empty batch names a sparse resource, which the Vulkan backend cannot yet create.
    void Queue::mapTiles(std::span<const TileMapping> mappings) noexcept
    {
        const QueueImpl& queue = QueueImpl::of(*this);
        core::mapTiles(queue.device->core, queue.type, mappings);
        if (mappings.empty())
        {
            return;
        }
        // When a spare exists, take graphicsQueueLock with a blocking lock around vkQueueBindSparse on the graphics VkQueue.
        // The lock orders the bind with endFrame. Chapter 01 serializes mapTiles with submit and present on the queue.
        // Chain the bind's completion into subsequent graphics batches.
        vulkan::notImplemented("Queue::mapTiles");
    }
} // namespace rojoRHI
