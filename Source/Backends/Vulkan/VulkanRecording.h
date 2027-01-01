//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanRecording.h
/// @brief Declares Vulkan command list state and pools, render-pass and comparison mappings, and scope timestamp queries.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Recording.h"
#include "Core/Records.h"
#include "Core/ScopeLog.h"
#include "VulkanApi.h"
#if defined(ROJORHI_VULKAN_SETS)
#include "VulkanBlocks.h"
#endif

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rojoRHI {
    struct CommandListImpl;
    struct DeviceImpl;
} // namespace rojoRHI

namespace rojoRHI::vulkan {
    // One queue's ticks carried past the wraps of a clock narrower than 64 bits into one count that only grows, so the
    // queue's base, fixed once (chapter 14), stays below every later begin. A tick within half the clock's range of the
    // highest seen so far is placed beside it: a tick far below it is past a wrap, one far above it from before the last
    // wrap. A queue that writes no timestamp for more than half the range, about 34 s on a 36-bit clock of a nanosecond a
    // tick, can lose a wrap; its later begins then fall at or below the base and report no time, with the clock's warning.
    // The result is one more than the count, so no tick reaches the core as zero, which it reads as no timestamp.
    class TickUnwrap
    {
      public:
        explicit TickUnwrap(uint32_t validBits = 64) : m_bits(validBits)
        {
        }

        uint64_t extend(uint64_t tick);

      private:
        uint32_t m_bits;
        uint64_t m_high = 0; // The wraps so far, times the range.
        uint64_t m_last = 0; // The highest count so far.
        bool m_seen = false;
    };

    // The duration of a scope whose ticks a clock of `validBits` bits wrote, modulo the clock's range, so one wrap between
    // the writes is carried; `std::nullopt` when a 64-bit clock's end precedes its begin, which only a moved origin gives.
    std::optional<uint64_t> scopeDuration(uint64_t begin, uint64_t end, uint32_t validBits);

    // Each queue's clock is read at creation and fixed for the device's life. Only the scope-timing hook reads and writes
    // this state after creation.
    class Timestamps
    {
      public:
        // A queue times when its family reports nonzero `timestampValidBits`; its ticks are `timestampPeriod` nanoseconds.
        // Counts nothing.
        void create(DeviceImpl& impl, std::span<const VkQueueFamilyProperties> families);

        // 0 when the queue writes none.
        double frequency(QueueType type) const;

        // The bits a tick of `type`'s queue holds; Vulkan writes the bits above as zero.
        uint32_t validBits(QueueType type) const;

        // A record without a timestamp, a tick the GPU had not written, or a 64-bit end before its begin gives zero. Begins
        // pass through the queue's `TickUnwrap` once each, then to its `core::ScopeClock`. The first queue of a retired frame
        // that reports an untimed scope logs one warning naming the frame and the reason; the frame's other queues log none.
        void resolve(DeviceImpl& impl, uint32_t slot, std::span<const core::ScopeRecord> records, std::span<ScopeTiming> report);

      private:
        std::array<double, 3> m_frequency = {}; // Indexed by `QueueType`; 0 for a queue that writes none.
        std::array<uint32_t, 3> m_validBits = {};
        // One time base for each queue type's begin times, and the ticks carried past its clock's wraps, used under the
        // scope log's lock.
        std::array<core::ScopeClock, 3> m_clocks;
        std::array<TickUnwrap, 3> m_unwraps;
        // A frame's begins and pairs, each carried once; kept between frames so a frame wait allocates only to grow it.
        struct Carried
        {
            std::optional<uint64_t> begin;
            std::optional<core::ScopeTicks> ticks;
        };
        std::vector<Carried> m_carried;
        uint64_t m_warnedFrame = 0;
    };

    // The list's own, so recording takes no lock. Pools of one size, starting at `kPoolQueries` timestamp queries, are
    // made when a recording first needs one more and kept for later recordings. After a recording that needed more than
    // one pool, the next recording's first claim destroys them and sizes the pool to the power of two that holds every
    // query that recording claimed, at most `kMaxQueries`, never shrinking. A scope's pair begins at the even index and
    // ends at the odd one; a pair never straddles two pools. Each pool is reset from the host (`vkResetQueryPool`,
    // `hostQueryReset` is in the floor) when it is made and, unless the next claim will destroy the pools, over the
    // queries the last recording claimed at the list's next acquisition: the frame wait before that slot's reuse proved
    // the GPU done with them and the scope-timing hook has read them.
    struct ListTimestamps
    {
        static constexpr uint32_t kPoolQueries = 256;     // The first pool size: 128 scopes.
        static constexpr uint32_t kMaxQueries = 1u << 16; // Per recording; the scopes past them go untimed.
        static constexpr uint32_t kMaxOrdinal = 0xFFFF;   // The highest list ordinal a scope's timestamp encodes.

        // Decided at the recording's first claim from the device, the list's ordinal and its queue, none of which changes
        // while the pooled list lives. An open gate is decided again at each recording; a closed one stays closed, so a
        // list that times nothing claims nothing and keeps no `open` entry for the rest of its life.
        enum class Gate : uint8_t
        {
            Unknown,
            Open,
            Closed,
        };

        std::vector<VkQueryPool> pools;
        uint32_t next = 0;
        // The queries the list's last recording claimed; stays above `poolQueries()` while a grow is pending so an empty
        // recording in between neither resets pools the next claim destroys nor loses their unreset state.
        uint32_t previous = 0;
        // Each pool holds `1u << poolShift` queries: `kPoolQueries` until the list grows them.
        uint32_t poolShift = static_cast<uint32_t>(std::countr_zero(kPoolQueries));
        Gate gate = Gate::Unknown;  // Reset at each acquisition unless closed.
        std::vector<uint32_t> open; // Innermost last; `core::kNoTimestamp` for an untimed scope.
        // The recording's ticks and whether the GPU wrote each, read on the hook's first look at the list after its frame
        // retired; empty until then. A written tick may be zero, so availability is read with it.
        std::vector<uint64_t> ticks;
        std::vector<uint8_t> available;
        std::vector<uint64_t> results; // One pool's value and availability pairs, kept so a read allocates only to grow.
        bool read = false;

        uint32_t poolQueries() const
        {
            return 1u << poolShift;
        }

        // The pool that holds `query`, and the query's index in it.
        VkQueryPool poolOf(uint32_t query) const
        {
            return pools[query >> poolShift];
        }

        uint32_t indexOf(uint32_t query) const
        {
            return query & (poolQueries() - 1);
        }

        // `core::kNoTimestamp` on a device created without `DeviceDesc::scopeTimings`, once the recording has claimed
        // `kMaxQueries` queries, when the list's ordinal exceeds `kMaxOrdinal`, or on a queue that writes no timestamps. A
        // recording's first claim after one that needed more than one pool destroys them first, counting one
        // `nativeCreateCalls` each, and sizes the pool to the power of two holding that count, at most `kMaxQueries`. A
        // pair that needs one more pool makes it, counting one `nativeCreateCalls`, and resets it, one `nativeHostCalls`; a
        // refused creation logs and aborts, in every build. Takes no lock.
        uint32_t claimPair(CommandListImpl& list);

        // At each acquisition: skips resetting when the next claim will destroy the pools; otherwise resets the queries the
        // last recording claimed, one `nativeHostCalls` per pool.
        void reset(DeviceImpl& impl);

        // One query's tick, as the clock wrote it; `std::nullopt` when the GPU had not written it.
        std::optional<uint64_t> tick(DeviceImpl& impl, uint32_t query);

        void destroy(DeviceImpl& impl);

      private:
        // One `vkGetQueryPoolResults` per pool the recording used, with availability, counted as one `nativeHostCalls`
        // each.
        void readAll(DeviceImpl& impl);
    };

    // Writes the scope's begin timestamp where its list times; `CommandList::beginScope` calls it after the core's entry.
    void beginTimedScope(CommandListImpl& list);

    // Writes the innermost open scope's end timestamp where it was timed.
    void endTimedScope(CommandListImpl& list);

    // `context` is the DeviceImpl.
    void scopeTimes(void* context, uint32_t slot, std::span<const core::ScopeRecord> records, std::span<ScopeTiming> report);

    constexpr VkAttachmentLoadOp loadOpOf(LoadOp load)
    {
        switch (load)
        {
        case LoadOp::Load: return VK_ATTACHMENT_LOAD_OP_LOAD;
        case LoadOp::Clear: return VK_ATTACHMENT_LOAD_OP_CLEAR;
        default: return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        }
    }

    constexpr VkAttachmentStoreOp storeOpOf(StoreOp store)
    {
        return store == StoreOp::Store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
    }

    constexpr VkViewport viewportOf(const Viewport& viewport)
    {
        return { viewport.x, viewport.y + viewport.height, viewport.width, -viewport.height, viewport.minDepth, viewport.maxDepth };
    }

    constexpr VkRect2D rectOf(const Rect2D& rect)
    {
        return { { static_cast<int32_t>(rect.x), static_cast<int32_t>(rect.y) }, { rect.width, rect.height } };
    }

    constexpr VkPrimitiveTopology topologyOf(PrimitiveTopology topology)
    {
        switch (topology)
        {
        case PrimitiveTopology::PointList: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        case PrimitiveTopology::LineList: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case PrimitiveTopology::LineStrip: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case PrimitiveTopology::TriangleList: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        case PrimitiveTopology::TriangleStrip: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        }
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }

    constexpr VkIndexType indexTypeOf(IndexType type)
    {
        return type == IndexType::UInt16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    }

    inline VkCompareOp nativeCompareOp(CompareOp compare)
    {
        constexpr VkCompareOp ops[] = {
            VK_COMPARE_OP_NEVER,
            VK_COMPARE_OP_LESS,
            VK_COMPARE_OP_EQUAL,
            VK_COMPARE_OP_LESS_OR_EQUAL,
            VK_COMPARE_OP_GREATER,
            VK_COMPARE_OP_NOT_EQUAL,
            VK_COMPARE_OP_GREATER_OR_EQUAL,
            VK_COMPARE_OP_ALWAYS,
        };
        return ops[std::to_underlying(compare)];
    }
} // namespace rojoRHI::vulkan

namespace rojoRHI {
    struct DeviceImpl;

    namespace vulkan {
        struct SubmitTimingState;

#if defined(ROJORHI_VULKAN_SETS)
        // Per-list descriptor pools for set 1 (input attachments of reading render passes). None is created until the
        // list's first reading pass, touched pools reset when the list's frame slot retires, and all are destroyed with
        // the list. Recording accesses this without locking.
        struct ListColorReadSets
        {
            static constexpr uint32_t kSetsPerPool = 16;

            std::vector<VkDescriptorPool> pools;
            uint32_t poolIndex = 0;
            uint32_t usedInPool = 0;
            bool used = false;

            VkDescriptorSet allocate(CommandListImpl& list);
            void reset(DeviceImpl& impl);
            void destroy(DeviceImpl& impl);
        };
#endif

        // The frame slot's pool creates this state as it grows and keeps it for each reuse. The recording thread owns it.
        // Recording updates this state without locking. A frame-arena page claim locks as the core's claim does.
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
#if defined(ROJORHI_VULKAN_SETS)
            BlockHit lastBlock; // Where the last indirect argument or count lay; every lookup re-reads the table.
            ListColorReadSets colorReadSets;
            VkDescriptorSet passColorReadSet = VK_NULL_HANDLE;
            bool passColorReadSetBound = false;
            uint64_t descriptorWrites = 0; // Per-pass input-attachment writes, folded into the device at submission.
#endif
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
