//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanDevice.h
/// @brief Declares the Vulkan device and queue state, capability reports, timeline fences and submission timing state.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Records.h"
#include "SubmitTiming.h"
#include "VulkanApi.h"
#if defined(ROJORHI_VULKAN_SETS)
#include "VulkanBlocks.h"
#endif
#include "VulkanCommon.h"
#include "VulkanPipelines.h"
#include "VulkanPresentation.h"
#include "VulkanRecording.h"
#include "VulkanResources.h"
#if defined(ROJORHI_VULKAN_SETS)
#include "VulkanSets.h"
#endif

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI {
    struct DeviceImpl;
}

namespace rojoRHI::vulkan {
    struct PhysicalDeviceReport
    {
        std::string name;
        VkPhysicalDeviceType type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
        FloorQuery query;
        Result<void> queried; // The query's failure, which refuses the device as an item below the floor does.
    };

    // Reads the version first, through vkGetPhysicalDeviceProperties. Below the floor's version the report holds those properties
    // alone, so no structure the device does not define is chained and `checkFloor` names the version. Otherwise each
    // structure of an extension is linked only when the device lists the extension; the result is unlinked.
    PhysicalDeviceReport queryPhysicalDevice(const InstanceTable& table, VkPhysicalDevice physical);

    // `checkFloor`'s answer for the device, or its query's failure, naming the device.
    Result<void> floorOf(const PhysicalDeviceReport& report);

    // Fills the core's capabilities, limits and format table from `impl.floor`. Nothing past the floor is reported until
    // the backend implements it. Fails only when a format query fails other than by refusing the format.
    Result<void> reportCapabilities(DeviceImpl& impl);
} // namespace rojoRHI::vulkan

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

namespace rojoRHI {
    struct CommandListImpl;
    struct DeviceImpl;
} // namespace rojoRHI

namespace rojoRHI::vulkan {
    struct PendingSubmission
    {
        uint64_t serial = 0;
        uint64_t startPair = 0;
        uint64_t endPair = 0;
        VkQueryPool startPool = VK_NULL_HANDLE;
        VkQueryPool endPool = VK_NULL_HANDLE;
        bool timed = false; // Both lists write timestamps into this attachment's query pools.
    };

    struct SubmitCalibration
    {
        uint64_t gpu = 0;
        uint64_t cpu = 0;
    };

    struct SubmitQueryBlock
    {
        VkQueryPool pool = VK_NULL_HANDLE;
        std::atomic<uint64_t> generation = 0;
        uint64_t closedFrame = 0; // Last frame that could acquire from this block, or 0 while current.
    };

    // Each list claims a unique pair from a block host-reset for its generation. A drain discards the result after
    // kPairs later claims or a different submission's write to the same logical pair. The pending ring is bounded
    // too; overflow still takes serials and reports failed.
    struct SubmitTimingState
    {
        static constexpr uint32_t kPendingSubmissions = 1024;
        static constexpr uint32_t kListsPerSubmission = 4;
        static constexpr uint32_t kPairs = kPendingSubmissions * kListsPerSubmission;

        QueueType queue = QueueType::Graphics;
        SubmitTimingCallback callback = nullptr;
        void* user = nullptr;
        // Each generation uses host-reset queries so a drain cannot see availability from an earlier write.
        std::atomic<SubmitQueryBlock*> currentQueries = nullptr; // Null when the family writes no timestamps.
        std::mutex queryBlocksMutex;                             // Protects block changes and host reads against recycling.
        std::vector<std::unique_ptr<SubmitQueryBlock>> queryBlocks;
        PFN_vkGetCalibratedTimestampsKHR getCalibratedTimestamps = nullptr;
        uint32_t validBits = 0;
        double gpuTicksPerSecond = 0.0;
        double cpuTicksPerSecond = 0.0;
        SubmitCalibration calibration;
        std::atomic<uint64_t> claimed = 0; // Acquisition is free-threaded.
        // The most recently submitted claim at each slot. Only submit and drain access this array.
        std::array<uint64_t, kPairs> writers = {};
        uint64_t serial = 0;
        uint64_t overflowFrom = 0; // The first serial the full ring refused since the last drain; 0 for none.
        uint32_t head = 0;
        uint32_t count = 0;
        std::array<PendingSubmission, kPendingSubmissions> pending = {};
    };

    // After vkBeginCommandBuffer. Detached, costs one relaxed atomic load. Counts nothing.
    void beginSubmitTiming(CommandListImpl& list);

    // Before vkEndCommandBuffer. Counts nothing.
    void endSubmitTiming(CommandListImpl& list);

    // After the submission of the caller's lists. Makes no native call.
    void noteSubmitTiming(SubmitTimingState& timing, std::span<const CommandList> lists);

    // Lets the availability test exercise the timeout without waiting out the production bound.
    void drainSubmitTiming(Queue queue, uint64_t timeoutNs);

    // After the device idles and its command pools are destroyed.
    void destroySubmitTimings(DeviceImpl& impl);
} // namespace rojoRHI::vulkan

namespace rojoRHI {
    struct DeviceImpl;

    struct QueueImpl
    {
        DeviceImpl* device = nullptr;
        QueueType type = QueueType::Graphics;
        VkQueue native = VK_NULL_HANDLE;
        vulkan::QueueSlot slot;
        vulkan::QueueProgress progress;
        // Aliases of the same VkQueue share a lock.
        std::mutex* submitLock = nullptr;
        // A submission's semaphore and command buffer infos; only the queue's own submissions touch them, which the caller
        // serializes.
        std::vector<VkSemaphoreSubmitInfo> waits;
        std::vector<VkSemaphoreSubmitInfo> signals;
        std::vector<VkCommandBufferSubmitInfo> buffers;
        // List acquisition and submission inspect this with one relaxed load while detached.
        std::atomic<vulkan::SubmitTimingState*> timing = nullptr;
        // An already acquired list can still write to a detached attachment's query pool.
        std::vector<std::unique_ptr<vulkan::SubmitTimingState>> timings;

        // Checks VU-rojo-core-0004.
        static QueueImpl& of(Queue queue);

        static Queue wrap(QueueImpl* impl);
    };

    // Members are declared in creation order. Device teardown releases pending uploads after idling, then drains
    // the core and releases the remaining native objects.
    struct DeviceImpl
    {
        explicit DeviceImpl(const DeviceDesc& desc) : core(desc)
        {
            for (size_t i = 0; i < queues.size(); ++i)
            {
                queues[i].device = this;
                queues[i].type = static_cast<QueueType>(i);
            }
        }

        core::DeviceCore core;
        vulkan::Loader loader;
        VkInstance instance = VK_NULL_HANDLE;
        vulkan::InstanceTable vki;
        vulkan::SurfaceExtensions surfaceExtensions;
        bool validationLayer = false; // The instance was created with the Khronos validation layer.
        vulkan::Messenger messenger;
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        vulkan::FloorQuery floor; // What the chosen device reported, unlinked.
        vulkan::QueueChoice queueChoice;
        VkDevice device = VK_NULL_HANDLE;
        vulkan::DeviceTable vkd;
        vulkan::SwapchainExtensions swapchainExtensions;
#if defined(ROJORHI_VULKAN_PRESENTS)
        vulkan::PresentationState presentation;
#endif
        bool depthRangeUnrestricted = false;  // True when `VK_EXT_depth_range_unrestricted` was enabled on the device.
        bool forceSrgbResolve = false;        // Each resolve of an sRGB format asks for the conversion (`forcesSrgbResolve`).
        bool addressRead = false;             // Test seam (`ForceAddressRead`): use `vkCmdCopyImageToMemoryKHR` in `copyTextureToBuffer`.
        bool bufferUpload = false;            // Test seam (`ForceBufferUpload`): use `vkCmdCopyBufferToImage2` in `copyBufferToTexture`.
        std::array<QueueImpl, 3> queues = {}; // Indexed by `QueueType`.
        vulkan::UploadQueue upload;
        // A shared `VkQueue`'s lock is the one at its lowest index: the queue types, then the upload queue at 3.
        std::array<std::mutex, 5> submitLocks;
        vulkan::FrameState frames;
#if defined(ROJORHI_VULKAN_SETS)
        vulkan::BlockTable blocks;         // One entry for each live memory object that has a block buffer.
        vulkan::NativeMemory objectMemory; // The memory calls under `blockMemory`'s.
#endif
        vulkan::MemoryAllocator memory;
        std::array<uint32_t, 3> heapTypes = {}; // The memory types a heap of each `Memory` may take.
#if defined(ROJORHI_VULKAN_SETS)
        uint64_t bufferAlignment = 1; // The alignment of a buffer's memory, one for every buffer of the backend's usage.
#endif
        vulkan::Stager stager;
        vulkan::NativeBuffer zeroRecord;
#if defined(ROJORHI_VULKAN_SETS)
        vulkan::GlobalSet globalSet;
#else
        vulkan::DescriptorHeaps heaps;
#endif
        vulkan::PipelineCache pipelineCache;
        vulkan::ListPools lists;
        vulkan::Timestamps timestamps;
        vulkan::AddressMap addresses; // Debug builds only.
        std::string adapterName;      // The storage `Capabilities::adapterName` views.
        std::string floorName;        // The storage `Capabilities::floorName` views.

        // Checks VU-rojo-core-0004.
        static DeviceImpl& of(Device device);

        static Device wrap(DeviceImpl* impl);
    };
} // namespace rojoRHI
