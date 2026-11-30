//----------------------------------------------------------------------------------------------------------------------
/// @file ScopeClock.cpp
/// @brief Implements the time base of one queue's scope timestamps.
//----------------------------------------------------------------------------------------------------------------------
#include "Core/ScopeClock.h"

#include "Base/Log.h"

#include <algorithm>
#include <array>
#include <string_view>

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
