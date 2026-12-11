//----------------------------------------------------------------------------------------------------------------------
/// @file Hazards.h
/// @brief Declares the tracker's hazard state per unit of memory and queue, its coverage rules, heap aliasing, sparse first-use marks and byte segments.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Tracker/TrackerState.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace rojoRHI::core {
    struct Scope
    {
        Stage stage = Stage::None;
        Access access = Access::None;

        bool operator==(const Scope&) const = default;
    };

    // VU-rojo-sync-0024: every stage bit of the use, and every write access of it, since a read needs no availability. A
    // discard from `Layout::Undefined` needs no source access. The bit test lowers a combined stage such as `All` as chapter
    // 09 does. A source with no stage covers no use.
    bool sourceCovers(Scope source, Scope use, bool discard = false);

    // VU-rojo-sync-0024: every stage bit of the use and, after a write, every access of it, which must see the write.
    bool destinationCovers(Scope destination, Scope use, bool earlierWrites);

    // Sharing a stage is what lets an execution dependency chain from one barrier into another.
    bool sharesStage(Stage a, Stage b);

    bool hasWrite(Access access);

    // A barrier replayed after a use, on its queue and over its memory.
    struct Reach
    {
        Scope destination;
        // The source covers the use, or chains over it by sharing a stage with the destination of an earlier reach that orders
        // it. A layout transition's own destination is its first reach, so a later barrier orders it only through a chain.
        bool sourceCovers = false;
        // Of the first barrier of its kind, since an earlier one orders whatever a later one would. A reach at a transition's
        // own position, a record of its own barrier call, never orders it.
        uint64_t position = 0;

        bool operator==(const Reach&) const = default;
    };

    struct TrackedUse
    {
        // Uses of one command share a position and are never compared with each other; the records of one barrier call share
        // one too, so they never order each other.
        uint64_t position = 0;
        Scope scope; // For a transition, its destination.
        // A texture barrier that changed the layout, standing as a write between the uses around it.
        bool transition = false;
        // For a read: a barrier ordered it after the last write, so a write after the read may be ordered after that write
        // through it.
        bool afterWrite = false;
        // Each once, in no meaningful order.
        std::vector<Reach> reaches;

        bool operator==(const TrackedUse&) const = default;
    };

    enum class HazardKind : uint8_t
    {
        None,
        NoBarrier, // No barrier lies between a pair that needs one (VU-rojo-sync-0021).
        Unordered  // Barriers lie between such a pair, and none orders it (VU-rojo-sync-0024).
    };

    struct Hazard
    {
        HazardKind kind = HazardKind::None;
        Scope earlier; // A transition's destination when `earlierTransition`.
        bool earlierTransition = false;
    };

    // Read by a check that reports its own rule ahead of VU-rojo-sync-0021 and VU-rojo-sync-0024.
    enum class WriteOrder : uint8_t
    {
        None,      // The queue has no write of the memory to order.
        Ordered,   // A barrier since the write covers the write at its source and the use at its destination.
        Unordered, // A barrier since the write has a destination that covers the use, but none of those covers the write.
        Missing    // No barrier since the write has a destination that covers the use.
    };

    // Uses on different queues are never compared.
    struct QueueHazards
    {
        std::optional<TrackedUse> write; // Or the last layout transition.
        std::vector<TrackedUse> reads;   // Since `write`, or since tracking began, in replay order.

        bool operator==(const QueueHazards&) const = default;
    };

    // One texture subresource or buffer segment.
    struct UnitHazards
    {
        std::array<QueueHazards, 3> queues;

        QueueHazards& on(QueueType queue)
        {
            return queues[static_cast<size_t>(queue)];
        }

        bool operator==(const UnitHazards&) const = default;
    };

    // VU-rojo-sync-0021, VU-rojo-sync-0024: a read against the last write, a write against the reads since it and the write.
    // A pair is ordered by an ordering reach of the earlier use whose destination covers the later one; a write after a write
    // also through a read between them ordered after the first and before the second. A use at or below `fenced` is ordered by
    // a fence wait or the CPU's observation, with full visibility. Returns the latest unordered pair; uses at `position` are
    // the same command's and are not judged.
    Hazard checkUse(const QueueHazards& state, uint64_t position, Scope use, uint64_t fenced = 0);

    // `fenced` is the one `checkUse` judged with. A use at a remembered one's position, the same command's, merges into it.
    void recordUse(QueueHazards& state, uint64_t position, Scope use, uint64_t fenced = 0);

    // Each remembered use before `position` gains a reach, which orders it when `source` covers it or chains over it from a
    // reach of an earlier barrier call.
    void recordBarrier(QueueHazards& state, uint64_t position, Scope source, Scope destination);

    // A transition is a write ordered after earlier uses only through its own source or an execution chain: it shares a stage
    // with the destination of a reach that orders the use, an earlier transition's own included; the last write may also be
    // ordered through a read a barrier ordered after it. A record of the same barrier call never orders it, and a source with
    // no stage orders nothing. Returns the latest unordered use as `HazardKind::Unordered`, since the transition is itself a
    // barrier between.
    Hazard checkTransition(const QueueHazards& state, uint64_t position, Scope source, bool discard, uint64_t fenced = 0);

    // The transition becomes the write, the reads are forgotten, and its own destination is its first reach.
    void recordTransition(QueueHazards& state, uint64_t position, Scope destination);

    struct QueueHazard
    {
        QueueType queue = QueueType::Graphics;
        Scope earlier; // A transition's destination when `earlierTransition`.
        bool earlierTransition = false;
    };

    // VU-rojo-queue-0005: a pair on different queues, at least one of which writes, is ordered only when `ordered`, the later
    // submission's clock joined with the host clock, covers the earlier use. A `transition` is a write whatever its accesses.
    std::optional<QueueHazard> checkOtherQueues(const UnitHazards& unit, QueueType queue, Scope use, const Clock& ordered, bool transition = false);

    // A write at or below `fenced` is ordered by a fence wait or the CPU's observation.
    WriteOrder lastWriteOrder(const QueueHazards& state, Scope use, uint64_t fenced = 0);

    // Alike for every later use, transition and barrier: writes and reads match in all but position, reaches compared as sets,
    // and every position is below `floor`, so no later use is of the same command.
    bool mergeable(const QueueHazards& a, const QueueHazards& b, uint64_t floor);

    // `mergeable` on every queue, each below `floor` of its queue type.
    bool mergeable(const UnitHazards& a, const UnitHazards& b, const std::array<uint64_t, 3>& floor);
} // namespace rojoRHI::core

namespace rojoRHI::core {
    struct HeapOwner
    {
        uint64_t bits = 0;
        bool texture = false;

        bool operator==(const HeapOwner&) const = default;
    };

    // Only the global barriers replayed on the queue since the use order a placed buffer's first use after it
    // (VU-rojo-sync-0009); its position tells whether a clock covers it (VU-rojo-queue-0005).
    struct HeapUse
    {
        HeapOwner owner;
        TrackedUse use;

        bool operator==(const HeapUse&) const = default;
    };

    // Indexed by `QueueType`.
    using HeapUses = std::array<std::optional<HeapUse>, 3>;

    using HeapSegments = OffsetMap<HeapUses>;

    // Another resource's latest use of a placed texture subresource's bytes on one queue since the subresource's last event
    // there. The subresource's next first event must be a barrier from `Layout::Undefined` whose source covers it, unless a
    // clock covers it (VU-rojo-sync-0017). A newer use replaces it: ordering among the others is their own rules' to judge.
    struct AliasMark
    {
        HeapOwner owner;
        uint64_t position = 0;
        Scope scope;

        bool operator==(const AliasMark&) const = default;
    };

    using AliasMarks = OffsetMap<std::optional<AliasMark>>;

    // Merges into the last use when the same command of the same resource made both. A `transition` (a placed texture's
    // barrier that changes the layout or discards) passes its destination as `scope` and counts as a write whatever its
    // accesses.
    void noteHeapUse(HeapUses& uses, QueueType queue, HeapOwner owner, uint64_t position, Scope scope, bool transition = false);

    void reachHeapUse(HeapUses& uses, QueueType queue, uint64_t position, Scope source, Scope destination);

    // VU-rojo-sync-0009: a global barrier since `other` whose source covers it and whose destination covers `use`, all its
    // accesses when `other` writes or is a transition.
    bool aliasOrdered(const HeapUse& other, Scope use);

    void markAlias(std::optional<AliasMark>& mark, HeapOwner owner, uint64_t position, Scope scope);

    void markAlias(AliasMarks& marks, uint64_t begin, uint64_t end, HeapOwner owner, uint64_t position, Scope scope);

    // A mark that `ordered` covers owes no discard: the event the clock orders after it is the first since it.
    void clearCovered(AliasMarks& marks, uint64_t begin, uint64_t end, QueueType queue, const Clock& ordered);
} // namespace rojoRHI::core

namespace rojoRHI::core {
    // At most six disjoint boxes.
    std::vector<TexelBox> subtract(const TexelBox& from, const TexelBox& cut);

    // Newly mapped tiles of one sparse texture subresource not discarded since: the first event that reaches one must be a
    // texture barrier from `Layout::Undefined` (VU-rojo-sparse-0014). The marks belong to the texture, whichever queue mapped
    // or uses the tiles.
    class TileMarks
    {
      public:
        void mark(const std::optional<TexelBox>& box);

        // A box leaves a mark of the whole subresource, which only a mip tail makes and only a change of the tail or a discard
        // clears.
        void clear(const std::optional<TexelBox>& box);

        bool reaches(const std::optional<TexelBox>& box) const;

        size_t count() const;

      private:
        bool m_whole = false;
        std::vector<TexelBox> m_boxes; // Disjoint after a clear; a later box contains none before it.
    };

    struct ByteMark
    {
        QueueType queue = QueueType::Graphics;
        uint64_t position = 0;
        // Per queue type, each distinct destination of the global barriers replayed there and ordered after the mapping.
        std::array<std::vector<Scope>, 3> reaches;

        bool operator==(const ByteMark&) const = default;
    };

    // A newly mapped range's first use must follow the mapping through a global barrier on its queue whose destination covers
    // it (VU-rojo-sparse-0014).
    class ByteMarks
    {
      public:
        // A remap forgets the barriers since the last mapping.
        void mark(uint64_t begin, uint64_t end, QueueType queue, uint64_t position);

        void clear(uint64_t begin, uint64_t end);

        // `ordered` is the submission's clock joined with the host clock.
        void reach(QueueType queue, const Clock& ordered, Scope destination);

        // Returns the first mark over the bytes that no global barrier on `queue` orders the use after; otherwise clears the
        // marks the use followed.
        std::optional<ByteMark> firstUse(uint64_t begin, uint64_t end, QueueType queue, Scope use);

        size_t count() const;

      private:
        OffsetMap<std::optional<ByteMark>> m_ranges;
    };
} // namespace rojoRHI::core

namespace rojoRHI::core {
    struct ByteSegment
    {
        uint64_t begin = 0;
        uint64_t end = 0;
        UnitHazards hazards;
    };

    // Ordered, disjoint segments covering the whole buffer. A use or barrier splits them at its bounds, so it changes exactly
    // the bytes it names; `merge` joins neighbours left alike.
    class ByteSegments
    {
      public:
        explicit ByteSegments(uint64_t size);

        // The span is valid until the next call of a non-const member.
        std::span<ByteSegment> isolate(uint64_t begin, uint64_t end);

        // Joins neighbours from the segment before `begin` to the one after `end` whose states are `mergeable` below `floor`;
        // the merged segment keeps the state of its first part.
        void merge(uint64_t begin, uint64_t end, const std::array<uint64_t, 3>& floor);

        std::span<ByteSegment> segments();

        std::span<const ByteSegment> segments() const;

      private:
        // An `offset` equal to the size returns the number of segments.
        size_t splitAt(uint64_t offset);

        std::vector<ByteSegment> m_segments;
    };
} // namespace rojoRHI::core
