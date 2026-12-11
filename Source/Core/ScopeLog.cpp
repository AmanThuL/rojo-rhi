//----------------------------------------------------------------------------------------------------------------------
/// @file ScopeLog.cpp
/// @brief Implements the per-slot record of submitted scopes, the report of the retired frame and the time base of a queue's scope timestamps.
//----------------------------------------------------------------------------------------------------------------------

#include "Core/ScopeLog.h"

#include "Base/Assert.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>

namespace rojoRHI::core {
    ScopeLog::ScopeLog(uint32_t slots) : m_slots(slots)
    {
    }

    void ScopeLog::submit(uint32_t slot, QueueType queue, std::span<const ScopeRecord> scopes)
    {
        if (scopes.empty())
        {
            return;
        }
        std::lock_guard lock(m_mutex);
        ROJORHI_INTERNAL_ASSERT(slot < m_slots.size(), "scopes were submitted for a slot the log does not have");
        std::vector<ScopeRecord>& record = m_slots[slot][static_cast<size_t>(queue)];
        record.insert(record.end(), scopes.begin(), scopes.end());
    }

    void ScopeLog::clearReport()
    {
        m_report.clear();
        m_labels.clear();
    }

    void ScopeLog::retire(uint32_t slot, uint64_t frame, ScopeTimesFn scopeTimes, void* context)
    {
        std::lock_guard lock(m_mutex);
        ROJORHI_INTERNAL_ASSERT(slot < m_slots.size(), "a slot the log does not have was retired");
        std::array<std::vector<ScopeRecord>, 3>& record = m_slots[slot];
        // The labels are copied first, so the views are taken once the storage no longer moves.
        for (const std::vector<ScopeRecord>& queue : record)
        {
            for (const ScopeRecord& scope : queue)
            {
                m_labels.emplace_back(scope.label);
            }
        }
        const size_t first = m_report.size();
        size_t next = 0;
        for (size_t queue = 0; queue < record.size(); ++queue)
        {
            for (const ScopeRecord& scope : record[queue])
            {
                m_report.push_back(ScopeTiming{ .label = m_labels[next++], .frame = frame, .queue = static_cast<QueueType>(queue), .depth = scope.depth });
            }
        }
        // The report no longer grows, so each queue's entries are handed over as a span; the records' labels still view the
        // slot's arena, which the caller rewinds after this returns.
        size_t at = first;
        for (std::vector<ScopeRecord>& queue : record)
        {
            if (scopeTimes != nullptr && !queue.empty())
            {
                scopeTimes(context, slot, queue, std::span(m_report).subspan(at, queue.size()));
            }
            at += queue.size();
            queue.clear();
        }
    }

    std::span<const ScopeTiming> ScopeLog::report() const
    {
        return m_report;
    }
} // namespace rojoRHI::core

namespace rojoRHI::core {
    void ScopeClock::observe(uint64_t begin)
    {
        if (!m_fixed && begin != 0)
        {
            m_earliest = std::min(m_earliest, begin);
        }
    }

    bool ScopeClock::convert(const ScopeTicks& ticks, double ticksPerSecond, ScopeTiming& timing)
    {
        // A begin tick of zero is one no timestamp wrote, so it neither fixes the base nor has a time.
        if (ticks.begin != 0 && !m_fixed)
        {
            m_base = std::min(m_earliest, ticks.begin) - 1;
            m_fixed = true;
        }
        if (ticks.begin != 0 && ticks.begin <= m_base)
        {
            ++m_outOfOrder;
        }
        if (ticks.begin == 0 || ticks.begin <= m_base)
        {
            timing.gpuMilliseconds = 0.0;
            timing.gpuBeginMilliseconds = 0.0;
            return false;
        }
        // Both differences are taken as integers first, so a time keeps the clock's resolution however long the device has
        // run.
        timing.gpuMilliseconds = static_cast<double>(ticks.end - ticks.begin) * 1000.0 / ticksPerSecond;
        timing.gpuBeginMilliseconds = static_cast<double>(ticks.begin - m_base) * 1000.0 / ticksPerSecond;
        return true;
    }

    void ScopeClock::warnOutOfOrder(uint64_t frame, QueueType queue)
    {
        if (m_outOfOrder == 0)
        {
            return;
        }
        constexpr std::array<std::string_view, 3> kQueueNames = { "graphics", "compute", "copy" };
        ROJORHI_LOG_WARN(
            "frame {}: {} scope(s) on the {} queue began before the queue's first timestamp, so they report no GPU time; "
            "chapter 14 says a queue's timestamps never go back",
            frame,
            m_outOfOrder,
            kQueueNames[static_cast<size_t>(queue)]
        );
        m_outOfOrder = 0;
    }
} // namespace rojoRHI::core
