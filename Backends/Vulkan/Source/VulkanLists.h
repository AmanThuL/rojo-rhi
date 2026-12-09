//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanLists.h
/// @brief Declares the native state a Vulkan command list owns and records into, and the list pools of each frame slot.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/CommandLists.h"
#include "VulkanApi.h"
#include "VulkanTimestamps.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI {
    struct DeviceImpl;

    namespace vulkan {
        struct SubmitTimingState;

        // The frame slot's pool creates this state as it grows and keeps it for each reuse. The recording thread owns it.
        // Recording updates this state without locking. Frame-arena page claims follow ADR 0041.
        struct ListNative
        {
            VkCommandPool pool = VK_NULL_HANDLE;       // The list's own, reset when its frame slot is reused.
            VkCommandBuffer commands = VK_NULL_HANDLE; // Begun at each acquisition, ended by `CommandList::end`.
            SubmitTimingState* submitTiming = nullptr; // The attachment receiving this recording's timestamps, if any.
            VkQueryPool submitQueries = VK_NULL_HANDLE;
            uint64_t submitPair = 0;
            DeviceImpl* device = nullptr;
            QueueType type = QueueType::Graphics;
            uint32_t slot = 0;
            uint32_t ordinal = 0;
            VkQueueFlags familyFlags = 0;
            VkPipelineStageFlags2 swapchainBarrierStages = 0; // Nonzero on Compute lists that barrier a swapchain image.
            std::string name;                                 // `rojorhi.list.<slot>.<graphics|compute|copy>.<ordinal>`.
            std::string label;                                // The name the command buffer holds, so a list acquired again with it sends none.
            // A batch's lowered barriers. Kept across recordings, so a batch allocates nothing once they have grown.
            std::vector<VkMemoryBarrier2> globals;
            std::vector<VkMemoryBarrier2> aliasing;
            std::vector<VkBufferMemoryBarrier2> buffers;
            std::vector<VkImageMemoryBarrier2> images;
            std::string event; // A scope's label, NUL-terminated for `VkDebugUtilsLabelEXT`.
            ListTimestamps timestamps;
            // These are the pipelines bound at the graphics and compute bind points, respectively, since acquisition.
            // Binding the same pipeline again sends no native pipeline bind.
            std::array<VkPipeline, 2> bound = {};
            VkDeviceAddress pushedRoot = 0;
            VkDeviceAddress pushedDrawRecord = 0;
            uint32_t pushedDrawStride = 0;
            Buffer indexBuffer;
            IndexType indexType = IndexType::UInt16;
            bool pushed = false;
        };
    } // namespace vulkan

    struct CommandListImpl
    {
        core::CommandListCore core;
        vulkan::ListNative native;

        // Checks VU-rojo-core-0004.
        static CommandListImpl& of(CommandList list);

        static CommandList wrap(CommandListImpl* impl);
    };

    namespace vulkan {
        // Those taken since the slot was reused come first; the rest wait to be reused.
        struct ListPool
        {
            std::mutex mutex; // Acquisition is free-threaded.
            std::vector<std::unique_ptr<CommandListImpl>> lists;
            size_t used = 0;
        };

        // A device's list pools, one per frame slot and `QueueType`; a device uses its first `framesInFlight` slots.
        class ListPools
        {
          public:
            // A list the pool grows by is one explicit allocation, counted in `cpuAllocations`, with its own command pool
            // in its queue's family and one primary command buffer, named `rojorhi.list.<slot>.<graphics|compute|copy>.
            // <ordinal>` and counted as one `nativeCreateCalls` each; a refused creation logs and aborts, in every build.
            // The pool's mutex is a leaf lock: acquisition is not recording.
            CommandListImpl& acquire(DeviceImpl& impl, uint32_t slot, QueueType type);

            // Once the slot's frame has retired. Resets each handed-out list's command pool, one `nativeHostCalls` each; a
            // refused reset logs and aborts, in every build.
            void reset(DeviceImpl& impl, uint32_t slot);

            // The list the scope-timing hook names by its ordinal.
            CommandListImpl& at(uint32_t slot, QueueType type, uint32_t ordinal);

            // Snapshot of all pooled lists for the native-handle seam, taking each pool's acquisition mutex.
            std::vector<const CommandListImpl*> all();

            // At device destruction, after the device idles: every command pool, which frees its command buffer, and every
            // list's timestamp query pools.
            void destroyAll(DeviceImpl& impl);

          private:
            std::array<std::array<ListPool, 3>, 3> m_slots;
        };

        DeviceImpl& deviceOf(const CommandListImpl& list);

        void beginNativeScope(CommandListImpl& list, std::string_view label);
        void endNativeScope(CommandListImpl& list);

        // The address of `offset` bytes into `buffer`, read from its payload with acquire loads and no lock.
        VkDeviceAddress addressIn(const core::CommandListCore& list, Buffer buffer, uint64_t offset);
    } // namespace vulkan
} // namespace rojoRHI
