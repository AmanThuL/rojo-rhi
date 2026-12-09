//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanFences.h
/// @brief Declares the Vulkan timeline semaphores: caller fences, queue progress, frame pacing and destroyed fences kept.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Records.h"
#include "VulkanApi.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string_view>
#include <vector>

namespace rojoRHI {
    struct DeviceImpl;
    struct QueueImpl;
} // namespace rojoRHI

namespace rojoRHI::vulkan {
    // Only its queue signals it, each time with the next value. Compute and copy use it when the frame signal cannot
    // cover all their fence operations. Graphics signals it only for batches that consume acquires.
    struct QueueProgress
    {
        VkSemaphore semaphore = VK_NULL_HANDLE;
        // Submission publishes the last enqueued value.
        std::atomic<uint64_t> value = 0;
    };

    // The frame semaphore, which endFrame signals with the frame's number, and the semaphores of destroyed caller
    // fences, which a queue may still wait on or signal.
    class FrameState
    {
      public:
        // The frame semaphore and each queue's progress semaphore.
        Result<void> create(DeviceImpl& impl);

        VkSemaphore semaphore() const;

        // After frame retirement, keeps `semaphore` until Compute and Copy pass their recorded progress values.
        void keep(DeviceImpl& impl, VkSemaphore semaphore);

        // Reads a queue's progress semaphore, one counted native host call, only when a kept semaphore waits for that queue.
        void releasePassed(DeviceImpl& impl);

        // At teardown, before the core drains its records: a retired fence's semaphore is kept and never polled, since the
        // device has idled, or been lost, and `destroyAll` destroys it.
        void stopReleasing();

        // At teardown, once no queue holds work: every kept semaphore, each queue's progress and the frame semaphore.
        void destroyAll(DeviceImpl& impl);

        size_t keptCount() const;

      private:
        struct Kept
        {
            VkSemaphore semaphore = VK_NULL_HANDLE;
            std::array<uint64_t, 3> progress = {};
        };

        VkSemaphore m_frame = VK_NULL_HANDLE;
        mutable std::mutex m_mutex; // Guards `m_kept` and `m_seen`; a leaf lock.
        std::vector<Kept> m_kept;
        std::array<uint64_t, 3> m_seen = {};
        bool m_stopped = false; // Set by `stopReleasing`, under `m_mutex`.
    };

    // A timeline semaphore at `initial`, named `label`.
    Result<VkSemaphore> createTimeline(DeviceImpl& impl, uint64_t initial, std::string_view label);

    // Aliases of the same VkQueue share one submission lock. The spare always has a lock when present.
    void assignSubmitLocks(DeviceImpl& impl);

    // Acquire the native queue locks before taking the tracker lock. A Compute acquire handoff locks the spare first.
    std::array<std::unique_lock<std::mutex>, 2> lockSubmitQueues(QueueImpl& queue, VkPipelineStageFlags2 swapchainBarrierStages, bool hasCallerWork = true);

    // The caller serializes submission on this queue and publishes the value when the native submit succeeds.
    VkSemaphoreSubmitInfo nextProgressSignal(const QueueImpl& queue);

    // One `vkQueueSubmit2` of `buffers` between `wait` and `signal`, with locks held by the caller via lockSubmitQueues.
    // With a spare, graphics consumes pending acquires before `buffers` and signals progress only if it consumed any.
    // Compute lists with swapchain barriers submit any pending acquires on the spare and wait for acquire progress
    // from both native queues where applicable.
    // With no work to submit, there is no native call. `signalProgress` appends a second batch to the call,
    // signalling only the queue's progress. Signals within one batch are unordered, and a later batch's signals follow
    // every signal of an earlier one, so progress becomes visible only after the caller's signals. A failure is fatal.
    void submitNative(
        QueueImpl& queue,
        std::span<const VkSemaphoreSubmitInfo> wait,
        std::span<const VkSemaphoreSubmitInfo> signal,
        std::span<const VkCommandBufferSubmitInfo> buffers,
        bool signalProgress,
        std::string_view entry,
        VkPipelineStageFlags2 swapchainBarrierStages = 0
    );

    // As above, on `native` under `submitLock` where it is not null, returning the native result instead of failing: for
    // the upload queue, which no `QueueType` names. A failed submission leaves its resources and semaphores unaffected.
    VkResult submitNative(
        DeviceImpl& device,
        VkQueue native,
        std::mutex* submitLock,
        std::span<const VkSemaphoreSubmitInfo> wait,
        std::span<const VkSemaphoreSubmitInfo> signal,
        std::span<const VkCommandBufferSubmitInfo> buffers,
        const VkSemaphoreSubmitInfo* progress
    );

    // Blocks until `semaphore` reaches `value` or `timeoutNs` passes, a zero timeout only polling; true when it reached
    // it. Each call counts one `nativeHostCalls`, and a lost device is fatal.
    bool waitSemaphore(DeviceImpl& impl, VkSemaphore semaphore, uint64_t value, uint64_t timeoutNs, std::string_view entry);

    // `context` is the DeviceImpl; a null payload is skipped. Runs under the fence pool's lock.
    void retireFence(void* context, core::FenceRecord& record);

    // `context` is the DeviceImpl.
    void waitFrame(void* context, uint64_t frame);

    // Destroys the kept semaphores every queue has passed. `context` is the DeviceImpl.
    void reuseSlot(void* context, uint32_t slot);
} // namespace rojoRHI::vulkan
