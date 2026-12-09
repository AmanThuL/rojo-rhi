//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanSubmitTiming.h
/// @brief Declares Vulkan submission timing state and the hooks for acquiring, ending and submitting lists.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "SubmitTiming.h"
#include "VulkanApi.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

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
