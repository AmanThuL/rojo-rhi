//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanTimestamps.h
/// @brief Declares the Vulkan device's timestamp clock, each command list's timestamp queries and the scope-timing hook.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/ScopeClock.h"
#include "Core/ScopeRecord.h"
#include "VulkanApi.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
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

    // The list's own, so recording takes no lock. Pools of `kPoolQueries` timestamp queries are made when a recording first
    // needs one more and kept for later recordings. A scope's pair begins at the even index and ends at the odd one; a pair
    // never straddles two pools. Each pool is reset from the host (`vkResetQueryPool`, `hostQueryReset` is in the floor)
    // when it is made and, over the queries the last recording claimed, at the list's next acquisition: the frame wait
    // before that slot's reuse proved the GPU done with them and the scope-timing hook has read them.
    struct ListTimestamps
    {
        static constexpr uint32_t kPoolQueries = 256;     // 128 scopes a pool.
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
        Gate gate = Gate::Unknown;  // Reset at each acquisition unless closed.
        std::vector<uint32_t> open; // Innermost last; `core::kNoTimestamp` for an untimed scope.
        // The recording's ticks and whether the GPU wrote each, read on the hook's first look at the list after its frame
        // retired; empty until then. A written tick may be zero, so availability is read with it.
        std::vector<uint64_t> ticks;
        std::vector<uint8_t> available;
        std::vector<uint64_t> results; // One pool's value and availability pairs, kept so a read allocates only to grow.
        bool read = false;

        // `core::kNoTimestamp` on a device created without `DeviceDesc::scopeTimings`, once the recording has claimed
        // `kMaxQueries` queries, when the list's ordinal exceeds `kMaxOrdinal`, or on a queue that writes no timestamps. A
        // pair that needs one more pool makes it, counting one `nativeCreateCalls`, and resets it, one `nativeHostCalls`; a
        // refused creation logs and aborts, in every build. Takes no lock.
        uint32_t claimPair(CommandListImpl& list);

        // At each acquisition: resets the queries the last recording claimed, one `nativeHostCalls` per pool.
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
} // namespace rojoRHI::vulkan
