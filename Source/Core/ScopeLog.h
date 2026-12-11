//----------------------------------------------------------------------------------------------------------------------
/// @file ScopeLog.h
/// @brief Declares the scopes a device collects per frame slot, the ones it reports for the retired frame, and the time base of a queue's scope timestamps.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Records.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace rojoRHI::core {
    // A list's scopes join its slot's record at submission, under the log's lock; recording takes none. Retiring a slot copies
    // its labels into storage the log owns, because the arena pages they lived in are claimable again from that frame on.
    class ScopeLog
    {
      public:
        explicit ScopeLog(uint32_t slots);

        // Thread-safe.
        void submit(uint32_t slot, QueueType queue, std::span<const ScopeRecord> scopes);

        // Invalidates every span `report` returned.
        void clearReport();

        // Queues in `QueueType` order, each in submission order; `scopeTimes`, unless null, fills each queue's durations.
        void retire(uint32_t slot, uint64_t frame, ScopeTimesFn scopeTimes, void* context);

        std::span<const ScopeTiming> report() const;

      private:
        std::mutex m_mutex;
        std::vector<std::array<std::vector<ScopeRecord>, 3>> m_slots;
        std::vector<std::string> m_labels;
        std::vector<ScopeTiming> m_report;
    };
} // namespace rojoRHI::core

namespace rojoRHI::core {
    // A scope's two GPU ticks, as its backend read them.
    struct ScopeTicks
    {
        uint64_t begin = 0;
        uint64_t end = 0;
    };

    // The base tick of one queue's begin times (chapter 14): fixed at the first frame that reports a time on the queue, one
    // tick before that frame's earliest begin, so a timed scope begins above zero, and kept for the device's life. A backend
    // owns one for each queue type and uses it only under the scope log's lock, at the frame wait.
    class ScopeClock
    {
      public:
        // Before the base is fixed: every begin tick written for a timed scope on the queue, its end written or not, so the
        // base precedes the queue's first timestamp. It does nothing once the base is fixed, or for a tick of zero, which no
        // timestamp wrote.
        void observe(uint64_t begin);

        // Whether the base is fixed, so a backend reads the frame's begins for `observe` only before.
        bool fixed() const
        {
            return m_fixed;
        }

        // Converts one timed scope's ticks, the end not before the begin, into the report's two fields and returns true; the
        // base is fixed on the first call with a nonzero begin, after the frame's begins were observed. A begin of zero, which
        // no timestamp wrote, or one at or below the base, which only a clock whose origin moved can give, has no time on the
        // queue's clock: both fields report zero, as chapter 14 states for a scope with no time, and it returns false.
        bool convert(const ScopeTicks& ticks, double ticksPerSecond, ScopeTiming& timing);

        // After a frame's scopes on the queue are converted: logs one warning naming the frame and the queue when a nonzero
        // begin fell at or below the base, which chapter 14 says never happens, since a timestamp the GPU wrote later is never
        // the smaller; such a scope reports no time, so without the warning it would vanish unexplained.
        void warnOutOfOrder(uint64_t frame, QueueType queue);

      private:
        uint64_t m_base = 0;
        uint64_t m_earliest = UINT64_MAX;
        uint64_t m_outOfOrder = 0;
        bool m_fixed = false;
    };
} // namespace rojoRHI::core
