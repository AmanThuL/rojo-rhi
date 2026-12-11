//----------------------------------------------------------------------------------------------------------------------
/// @file TrackerState.h
/// @brief Declares the validation tracker's byte range maps over heaps, the vector clocks of queues and fences, and the per-queue events of sparse tiles.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace rojoRHI::core {
    template<typename State> struct OffsetRange
    {
        uint64_t begin = 0;
        uint64_t end = 0;
        State state = {};

        bool operator==(const OffsetRange&) const = default;
    };

    // Ordered, disjoint ranges over every byte offset, each with one value-initialised `State`. A change splits the ranges at
    // its bounds, so it changes exactly the bytes it names; `merge` joins neighbours left equal.
    template<typename State> class OffsetMap
    {
      public:
        using Range = OffsetRange<State>;

        OffsetMap() : m_ranges{ Range{ .begin = 0, .end = std::numeric_limits<uint64_t>::max() } }
        {
        }

        // `end` is below the largest offset. The span is valid until the next call of a non-const member.
        std::span<Range> isolate(uint64_t begin, uint64_t end)
        {
            ROJORHI_INTERNAL_ASSERT(begin < end, "an empty byte range was isolated");
            const size_t first = splitAt(begin);
            const size_t last = splitAt(end);
            return std::span(m_ranges).subspan(first, last - first);
        }

        void merge(uint64_t begin, uint64_t end)
        {
            size_t first = holding(begin);
            const size_t last = std::min(holding(end - 1) + 1, m_ranges.size() - 1);
            first = first == 0 ? 0 : first - 1;
            size_t kept = first;
            for (size_t next = first + 1; next <= last; ++next)
            {
                if (m_ranges[kept].state == m_ranges[next].state)
                {
                    m_ranges[kept].end = m_ranges[next].end;
                    continue;
                }
                ++kept;
                if (kept != next)
                {
                    m_ranges[kept] = std::move(m_ranges[next]);
                }
            }
            m_ranges.erase(m_ranges.begin() + static_cast<std::ptrdiff_t>(kept) + 1, m_ranges.begin() + static_cast<std::ptrdiff_t>(last) + 1);
        }

        std::span<Range> ranges()
        {
            return m_ranges;
        }

        std::span<const Range> ranges() const
        {
            return m_ranges;
        }

        bool operator==(const OffsetMap&) const = default;

      private:
        size_t holding(uint64_t offset) const
        {
            return static_cast<size_t>(std::distance(m_ranges.begin(), std::ranges::upper_bound(m_ranges, offset, {}, &Range::end)));
        }

        size_t splitAt(uint64_t offset)
        {
            const size_t index = holding(offset);
            ROJORHI_INTERNAL_ASSERT(index < m_ranges.size(), "a byte range reaches the largest offset");
            if (m_ranges[index].begin == offset)
            {
                return index;
            }
            Range tail = m_ranges[index];
            tail.begin = offset;
            m_ranges[index].end = offset;
            m_ranges.insert(m_ranges.begin() + static_cast<std::ptrdiff_t>(index) + 1, std::move(tail));
            return index + 1;
        }

        std::vector<Range> m_ranges;
    };
} // namespace rojoRHI::core

namespace rojoRHI::core {
    // Per queue type, indexed by `QueueType`, the position on that queue through which work is ordered. Zero covers nothing.
    using Clock = std::array<uint64_t, 3>;

    Clock join(const Clock& a, const Clock& b);

    Clock meet(const Clock& a, const Clock& b);

    bool covers(const Clock& clock, QueueType queue, uint64_t position);

    // Each value submitted for signal carries the running clock of the queue that signalled it.
    class FenceClocks
    {
      public:
        explicit FenceClocks(uint64_t initial);

        // Values only grow on a fence (VU-rojo-queue-0003).
        void signal(uint64_t value, const Clock& clock);

        // The meet of the clocks of every value at least `value`, since any of them may reach it first; nothing for a value at
        // most the initial one or above every value submitted.
        std::optional<Clock> reached(uint64_t value) const;

        // Forgets the values the host clock covers but the last, which stays as the floor any wait up to it reaches. Its clock
        // may exceed such a wait's true meet, but the host clock covers it, so it orders nothing the host clock does not.
        void prune(const Clock& host);

        size_t size() const;

        // The queue, position and value of the submission that signalled the fence last, and the fence's value before it: the
        // greatest value signalled earlier, or the initial one. Only that signal reaches a value above `before`.
        struct Signal
        {
            QueueType queue = QueueType::Graphics;
            uint64_t position = 0;
            uint64_t value = 0;
            uint64_t before = 0;
        };

        // Records the submission that signalled the fence last, which a signal from another queue must be ordered after
        // (VU-rojo-queue-0009), and forgets every wait and observation that reached the one before.
        void noteSignalled(QueueType queue, uint64_t position, uint64_t value);

        // A submission on `queue` whose first position will be `position` waits on `value`. A value above the one before the
        // last signal is reached only by that signal, so it is the fence's own value from that submission: this submission
        // and every later one on the queue are ordered after the signal itself, which a sibling fence does not give.
        void noteWait(QueueType queue, uint64_t value, uint64_t position);

        // The CPU saw `value` complete through `Device::wait` or `completedValue`.
        void noteObserved(uint64_t value);

        // Nothing until a submission signals the fence.
        std::optional<Signal> lastSignal() const;

        // VU-rojo-queue-0009: whether a submission on `queue`, whose waits and the host clock give `ordered`, is ordered after
        // the last signal: through a value a later submission on the signal's queue signalled, directly or through other
        // fences, or through this fence's own value, waited on by a submission on some queue that `ordered` covers, or
        // observed by the CPU. Another fence the signalling submission set orders nothing, since a submission's signals are
        // not ordered among themselves.
        bool orderedAfterLast(QueueType queue, const Clock& ordered) const;

      private:
        uint64_t m_initial;
        std::optional<Signal> m_last;
        // Per queue, the first position of the earliest submission that waited on the last signal's value or above it; zero
        // for none.
        Clock m_ownWaits{};
        bool m_ownObserved = false;
        // In increasing value order, each with the meet of its clock and every later value's, so the stored clocks rise along
        // the list; the first may be the floor `prune` left.
        std::vector<std::pair<uint64_t, Clock>> m_values;
    };
} // namespace rojoRHI::core

namespace rojoRHI::core {
    // A mapping region is a union of whole tiles, clipped at the level's edge, so a box overlaps it exactly when it touches
    // one of its tiles.
    struct TexelBox
    {
        Offset3D offset;
        Extent3D extent;
    };

    bool overlaps(const TexelBox& a, const TexelBox& b);

    bool contains(const TexelBox& outer, const TexelBox& inner);

    // Positions only grow on a queue, so the latest event a query overlaps is the one a clock must cover for every earlier one
    // to be covered too.
    class TileEvents
    {
      public:
        // Events at or below `floor`, which the CPU observed complete, order nothing more and are forgotten, as are parts a
        // later event contains.
        void note(const std::optional<TexelBox>& box, uint64_t position, uint64_t floor);

        uint64_t latest(const std::optional<TexelBox>& box) const;

        size_t parts() const;

      private:
        uint64_t m_whole = 0;
        std::vector<std::pair<TexelBox, uint64_t>> m_parts;
    };

    class ByteEvents
    {
      public:
        // Events at or below `floor`, which the CPU observed complete, order nothing more and are forgotten.
        void note(uint64_t begin, uint64_t end, uint64_t position, uint64_t floor);

        uint64_t latest(uint64_t begin, uint64_t end) const;

        size_t ranges() const;

      private:
        OffsetMap<uint64_t> m_ranges;
    };

    struct TileRace
    {
        QueueType queue = QueueType::Graphics;
        uint64_t position = 0;
    };

    std::optional<TileRace> findRace(const std::array<TileEvents, 3>& events, const std::optional<TexelBox>& box, QueueType queue, const Clock& ordered);

    std::optional<TileRace> findRace(const std::array<ByteEvents, 3>& events, uint64_t begin, uint64_t end, QueueType queue, const Clock& ordered);

    struct TileChange
    {
        Texture texture = {};
        SubresourceRange range;
        std::optional<TexelBox> box; // Empty for the whole of each subresource, as a mip tail changes.
        Buffer buffer = {};
        uint64_t offset = 0;
        uint64_t size = 0;
        bool unmap = false; // An unmap marks nothing.
    };
} // namespace rojoRHI::core
