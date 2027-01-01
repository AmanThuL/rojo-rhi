//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanTimestamps.cpp
/// @brief Implements Vulkan scope timing: each list's timestamp query pools, their host reset, and the frame wait's resolve; `VulkanRecording.h` declares them.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanRecording.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>

namespace rojoRHI::vulkan {
    namespace {
        constexpr std::array<std::string_view, 3> kTypeNames = { "graphics", "compute", "copy" };

        VkQueryPool createPool(DeviceImpl& impl, const ListNative& native, size_t number)
        {
            const std::string name = std::format("{}.timestamps.{}", native.name, number);
            const uint32_t count = native.timestamps.poolQueries();
            VkQueryPoolCreateInfo info{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
            info.queryType = VK_QUERY_TYPE_TIMESTAMP;
            info.queryCount = count;
            VkQueryPool pool = VK_NULL_HANDLE;
            requireSuccess(impl.vkd.vkCreateQueryPool(impl.device, &info, nullptr, &pool), "vkCreateQueryPool for {}", name);
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            setName(impl.vki, impl.device, VK_OBJECT_TYPE_QUERY_POOL, reinterpret_cast<uint64_t>(pool), name);
            // A query starts in an undefined state; a pool is reset before its first use.
            impl.vkd.vkResetQueryPool(impl.device, pool, 0, count);
            core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
            return pool;
        }
    } // namespace

    void Timestamps::create(DeviceImpl& impl, std::span<const VkQueueFamilyProperties> families)
    {
        const float period = impl.floor.properties.core.properties.limits.timestampPeriod;
        for (const QueueImpl& queue : impl.queues)
        {
            const size_t index = static_cast<size_t>(queue.type);
            const uint32_t bits = queue.slot.family < families.size() ? families[queue.slot.family].timestampValidBits : 0;
            m_validBits[index] = bits;
            m_unwraps[index] = TickUnwrap(bits);
            // A tick is `timestampPeriod` nanoseconds.
            m_frequency[index] = bits != 0 && period > 0.0f ? 1e9 / static_cast<double>(period) : 0.0;
        }
    }

    double Timestamps::frequency(QueueType type) const
    {
        return m_frequency[static_cast<size_t>(type)];
    }

    uint32_t Timestamps::validBits(QueueType type) const
    {
        return m_validBits[static_cast<size_t>(type)];
    }

    void Timestamps::resolve(DeviceImpl& impl, uint32_t slot, std::span<const core::ScopeRecord> records, std::span<ScopeTiming> report)
    {
        const QueueType queue = report.front().queue;
        const double ticksPerSecond = m_frequency[static_cast<size_t>(queue)];
        core::ScopeClock& clock = m_clocks[static_cast<size_t>(queue)];
        // A queue's records come list by list, so the pool, whose lookup takes its mutex, is asked once per list.
        ListTimestamps* timestamps = nullptr;
        uint32_t ordinal = core::kNoTimestamp;
        const auto listOf = [&](uint32_t timestamp) -> ListTimestamps& {
            if ((timestamp >> 16) != ordinal)
            {
                ordinal = timestamp >> 16;
                timestamps = &impl.lists.at(slot, queue, ordinal).native.timestamps;
            }
            return *timestamps;
        };
        // Each begin is carried past the clock's wraps once, before the base sees it: carrying a tick twice could place it
        // twice. Begins are read whether or not their end was written, so the base precedes every timestamp of the queue.
        const uint32_t bits = validBits(queue);
        TickUnwrap& unwrap = m_unwraps[static_cast<size_t>(queue)];
        m_carried.assign(records.size(), Carried{});
        if (ticksPerSecond != 0.0)
        {
            for (size_t i = 0; i < records.size(); ++i)
            {
                const uint32_t timestamp = records[i].timestamp;
                if (timestamp == core::kNoTimestamp)
                {
                    continue;
                }
                ListTimestamps& list = listOf(timestamp);
                const uint32_t pair = timestamp & 0xFFFF;
                const std::optional<uint64_t> begin = list.tick(impl, pair);
                if (!begin)
                {
                    continue;
                }
                const uint64_t carried = unwrap.extend(*begin);
                m_carried[i].begin = carried;
                if (const std::optional<uint64_t> end = list.tick(impl, pair + 1))
                {
                    if (const std::optional<uint64_t> duration = scopeDuration(*begin, *end, bits))
                    {
                        m_carried[i].ticks = core::ScopeTicks{ .begin = carried, .end = carried + *duration };
                    }
                }
            }
        }
        // The queue's base is fixed at the first frame that reports a time, one tick before the earliest begin read so far.
        if (!clock.fixed())
        {
            for (const Carried& carried : m_carried)
            {
                if (carried.begin)
                {
                    clock.observe(*carried.begin);
                }
            }
        }
        uint64_t untimed = 0;
        for (size_t i = 0; i < records.size(); ++i)
        {
            const uint32_t timestamp = records[i].timestamp;
            if (timestamp == core::kNoTimestamp)
            {
                ++untimed;
                continue;
            }
            // A pair the clock gives no time reports zero in both fields.
            if (m_carried[i].ticks)
            {
                clock.convert(*m_carried[i].ticks, ticksPerSecond, report[i]);
            }
        }
        const uint64_t frame = report.front().frame;
        clock.warnOutOfOrder(frame, queue);
        if (untimed == 0 || frame == m_warnedFrame)
        {
            return;
        }
        m_warnedFrame = frame;
        ROJORHI_LOG_WARN(
            "frame {}: {} scope(s) on the {} queue report no GPU time; {}",
            frame,
            untimed,
            kTypeNames[static_cast<size_t>(queue)],
            validBits(queue) != 0 ? std::format(
                                        "a list claimed more than its {} timestamp queries or its pool held more than {} lists",
                                        ListTimestamps::kMaxQueries,
                                        ListTimestamps::kMaxOrdinal + 1
                                    )
                                  : std::string("the queue's family reports no timestamp bits")
        );
    }

    uint32_t ListTimestamps::claimPair(CommandListImpl& list)
    {
        DeviceImpl& device = deviceOf(list);
        const ListNative& native = list.native;
        if (gate == Gate::Unknown) [[unlikely]]
        {
            // A device created without scope timings claims nothing, so its lists make no query pool.
            const bool times = device.core.timesScopes() && native.ordinal <= kMaxOrdinal && device.timestamps.validBits(native.type) != 0;
            gate = times ? Gate::Open : Gate::Closed;
            if (times && previous > poolQueries())
            {
                // The frame wait proved the GPU done, the scope hook read the ticks before `reuseSlot`, the command pool
                // reset cleared this list's command buffer, and `pools` is cleared here, so no GPU work, later read or
                // live handle can reach the destroyed pools.
                core::DeviceCounts::add(device.core.counts().nativeCreateCalls, pools.size());
                destroy(device);
                poolShift = static_cast<uint32_t>(std::countr_zero(std::bit_ceil(previous)));
                previous = 0;
            }
        }
        if (gate == Gate::Closed || next + 2 > kMaxQueries)
        {
            return core::kNoTimestamp;
        }
        const uint32_t pair = next;
        if ((pair >> poolShift) == pools.size())
        {
            // The pool is the list's own, so its creation takes no lock.
            pools.push_back(createPool(device, native, pools.size()));
        }
        next += 2;
        return pair;
    }

    void ListTimestamps::reset(DeviceImpl& impl)
    {
        const uint32_t queries = poolQueries();
        // When a recording needed more than one pool, the next claim destroys them and sizes one to hold it, so skip
        // resetting them here. Keep `previous` above `poolQueries()` until that claim runs, so an empty recording in
        // between neither resets discarded pools nor loses the unreset state.
        if (next > queries || previous > queries)
        {
            previous = std::max(previous, next);
        }
        else
        {
            // The frame wait before this slot's reuse proved the GPU done with the queries, and the hook has read them.
            for (uint32_t first = 0; first < next; first += queries)
            {
                impl.vkd.vkResetQueryPool(impl.device, poolOf(first), 0, std::min(next - first, queries));
                core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
            }
            previous = next;
        }
        next = 0;
        read = false;
        // A closed gate was decided by what does not change for the list, so it is not decided again.
        if (gate != Gate::Closed)
        {
            gate = Gate::Unknown;
        }
        open.clear();
    }

    void ListTimestamps::readAll(DeviceImpl& impl)
    {
        read = true;
        ticks.assign(next, 0);
        available.assign(next, 0);
        const uint32_t queries = poolQueries();
        for (uint32_t first = 0; first < next; first += queries)
        {
            const uint32_t count = std::min(next - first, queries);
            // Each query gives its tick and then its availability, nonzero once the GPU wrote it; without WAIT an unwritten
            // query leaves both zero and the call returns VK_NOT_READY. A written tick may itself be zero, at a wrap.
            results.assign(size_t{ 2 } * count, 0);
            const VkResult result = impl.vkd.vkGetQueryPoolResults(
                impl.device,
                poolOf(first),
                0,
                count,
                results.size() * sizeof(uint64_t),
                results.data(),
                2 * sizeof(uint64_t),
                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT
            );
            core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
            if (result != VK_SUCCESS && result != VK_NOT_READY)
            {
                requireSuccess(result, "vkGetQueryPoolResults at the frame wait");
            }
            for (uint32_t i = 0; i < count; ++i)
            {
                ticks[first + i] = results[size_t{ 2 } * i];
                available[first + i] = results[size_t{ 2 } * i + 1] != 0 ? 1 : 0;
            }
        }
    }

    std::optional<uint64_t> ListTimestamps::tick(DeviceImpl& impl, uint32_t query)
    {
        if (!read)
        {
            readAll(impl);
        }
        if (query >= ticks.size() || available[query] == 0)
        {
            return std::nullopt;
        }
        return ticks[query];
    }

    uint64_t TickUnwrap::extend(uint64_t tick)
    {
        if (m_bits >= 64)
        {
            return tick + 1;
        }
        const uint64_t range = uint64_t{ 1 } << m_bits;
        const uint64_t half = range >> 1;
        uint64_t count = m_high + tick;
        if (m_seen)
        {
            if (count + half < m_last)
            {
                count += range;
            }
            else if (count > m_last + half && count >= range)
            {
                count -= range;
            }
        }
        if (!m_seen || count > m_last)
        {
            m_seen = true;
            m_last = count;
            m_high = count & ~(range - 1);
        }
        return count + 1;
    }

    std::optional<uint64_t> scopeDuration(uint64_t begin, uint64_t end, uint32_t validBits)
    {
        // A clock of fewer than 64 bits that wrapped between the two writes gives an end below the begin; the duration modulo
        // 2^bits is still the scope's, since Vulkan requires 36 bits or more, so one wrap takes at least 2^36 ticks, about 68 s
        // at a nanosecond a tick and far longer than one scope. A 64-bit clock never wraps, so there an end below the begin
        // has no time.
        if (validBits >= 64)
        {
            return end < begin ? std::nullopt : std::optional<uint64_t>(end - begin);
        }
        return (end - begin) & ((uint64_t{ 1 } << validBits) - 1);
    }

    void ListTimestamps::destroy(DeviceImpl& impl)
    {
        for (const VkQueryPool pool : pools)
        {
            impl.vkd.vkDestroyQueryPool(impl.device, pool, nullptr);
        }
        pools.clear();
    }

    void beginTimedScope(CommandListImpl& list)
    {
        // A closed gate claims nothing and pushes nothing for the scope's end to pop, so a list that times no scope pays a
        // test of the gate and no more. The first claim of a recording decides an unknown gate.
        ListTimestamps& timestamps = list.native.timestamps;
        if (timestamps.gate == ListTimestamps::Gate::Closed)
        {
            return;
        }
        const uint32_t pair = timestamps.claimPair(list);
        if (timestamps.gate == ListTimestamps::Gate::Closed)
        {
            return;
        }
        timestamps.open.push_back(pair);
        if (pair == core::kNoTimestamp)
        {
            return;
        }
        // ALL_COMMANDS: the tick is written once every earlier command of the queue completes, as D3D12's EndQuery is.
        DeviceImpl& impl = deviceOf(list);
        impl.vkd.vkCmdWriteTimestamp2(list.native.commands, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, timestamps.poolOf(pair), timestamps.indexOf(pair));
        core::noteNativeCall(list.core);
        // The frame wait finds the list by its ordinal and the ticks by the pair.
        list.core.scopeLog.back().timestamp = (list.native.ordinal << 16) | pair;
    }

    void endTimedScope(CommandListImpl& list)
    {
        ListTimestamps& timestamps = list.native.timestamps;
        // The gate cannot close while a scope is open, so a closed one here pushed nothing at the scope's begin.
        if (timestamps.gate == ListTimestamps::Gate::Closed)
        {
            return;
        }
        const uint32_t pair = timestamps.open.back();
        timestamps.open.pop_back();
        if (pair == core::kNoTimestamp)
        {
            return;
        }
        deviceOf(list).vkd.vkCmdWriteTimestamp2(
            list.native.commands, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, timestamps.poolOf(pair), timestamps.indexOf(pair) + 1
        );
        core::noteNativeCall(list.core);
    }

    void scopeTimes(void* context, uint32_t slot, std::span<const core::ScopeRecord> records, std::span<ScopeTiming> report)
    {
        DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
        impl.timestamps.resolve(impl, slot, records, report);
    }
} // namespace rojoRHI::vulkan
