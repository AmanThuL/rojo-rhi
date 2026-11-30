//----------------------------------------------------------------------------------------------------------------------
/// @file Clocks.h
/// @brief Declares the vector clocks that order the queues of a device for the validation tracker, and the clocks of a fence.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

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
        // not ordered among themselves (ADR 0057).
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
