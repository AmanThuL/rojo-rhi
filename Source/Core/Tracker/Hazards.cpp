//----------------------------------------------------------------------------------------------------------------------
/// @file Hazards.cpp
/// @brief Implements the hazard state of one unit of memory on one queue, its coverage rules, heap aliasing, sparse first-use marks and buffer byte segments.
//----------------------------------------------------------------------------------------------------------------------

#include "Core/Tracker/Hazards.h"

#include "Base/Assert.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <limits>
#include <ranges>
#include <utility>
#include <vector>

namespace rojoRHI::core {
    namespace {
        constexpr Access kWrites = Access::ShaderWrite | Access::ColorAttachmentWrite | Access::DepthStencilWrite | Access::CopyWrite | Access::Resolve;

        bool isWrite(const TrackedUse& earlier)
        {
            return earlier.transition || hasWrite(earlier.scope.access);
        }

        bool ordered(const TrackedUse& earlier, Scope later)
        {
            const bool writes = isWrite(earlier);
            return std::ranges::any_of(earlier.reaches, [&](const Reach& reach) {
                return reach.sourceCovers && destinationCovers(reach.destination, later, writes);
            });
        }

        Hazard unordered(const TrackedUse& earlier)
        {
            return Hazard{ .kind = earlier.reaches.empty() ? HazardKind::NoBarrier : HazardKind::Unordered,
                           .earlier = earlier.scope,
                           .earlierTransition = earlier.transition };
        }

        bool sameKind(const Reach& a, const Reach& b)
        {
            return a.destination == b.destination && a.sourceCovers == b.sourceCovers;
        }

        // A reach's position matters only when it is at least `fresh`, a barrier call still being replayed, whose records never
        // order a transition of the same call; positions below it compare alike.
        bool sameReaches(const std::vector<Reach>& a, const std::vector<Reach>& b, uint64_t fresh)
        {
            return a.size() == b.size() && std::ranges::all_of(a, [&](const Reach& reach) {
                       return std::ranges::any_of(b, [&](const Reach& other) {
                           return sameKind(reach, other) && (reach.position >= fresh) == (other.position >= fresh);
                       });
                   });
        }

        // Positions are ignored: they only tell a later use of the same command apart, and an alike earlier use with no barrier
        // since conflicts with that later use as the dropped one would.
        bool alike(const TrackedUse& a, const TrackedUse& b, uint64_t fresh)
        {
            return a.scope == b.scope && a.transition == b.transition && a.afterWrite == b.afterWrite && sameReaches(a.reaches, b.reaches, fresh);
        }

        Scope merged(Scope a, Scope b)
        {
            return Scope{ .stage = a.stage | b.stage, .access = a.access | b.access };
        }

        // A record of the same barrier call, at `position`, never chains.
        bool chains(const TrackedUse& use, uint64_t position, Scope source)
        {
            return std::ranges::any_of(use.reaches, [&](const Reach& reach) {
                return reach.position != position && reach.sourceCovers && sharesStage(reach.destination.stage, source.stage);
            });
        }

        // An earlier transition is ordered by sharing a stage with its destination, not by coverage.
        bool transitionOrders(Scope source, bool discard, const TrackedUse& earlier)
        {
            return earlier.transition ? sharesStage(source.stage, earlier.scope.stage) : sourceCovers(source, earlier.scope, discard);
        }
    } // namespace

    bool sourceCovers(Scope source, Scope use, bool discard)
    {
        const Access writes = use.access & kWrites;
        return source.stage != Stage::None && (source.stage & use.stage) == use.stage && (discard || (source.access & writes) == writes);
    }

    bool destinationCovers(Scope destination, Scope use, bool earlierWrites)
    {
        return (destination.stage & use.stage) == use.stage && (!earlierWrites || (destination.access & use.access) == use.access);
    }

    bool sharesStage(Stage a, Stage b)
    {
        return (a & b) != Stage::None;
    }

    bool hasWrite(Access access)
    {
        return (access & kWrites) != Access::None;
    }

    Hazard checkUse(const QueueHazards& state, uint64_t position, Scope use, uint64_t fenced)
    {
        // A fence wait or the CPU's observation orders a use with full visibility, as a barrier covering it would.
        const auto orderedBefore = [&](const TrackedUse& earlier) { return earlier.position <= fenced || ordered(earlier, use); };
        const bool otherWrite = state.write.has_value() && state.write->position != position;
        if (!hasWrite(use.access))
        {
            return otherWrite && !orderedBefore(*state.write) ? unordered(*state.write) : Hazard{};
        }
        // A write after reads: each read, latest first, then the write before them, which a read between may order.
        for (const TrackedUse& read : std::views::reverse(state.reads))
        {
            if (read.position != position && !orderedBefore(read))
            {
                return unordered(read);
            }
        }
        if (!otherWrite || orderedBefore(*state.write))
        {
            return Hazard{};
        }
        const bool chained =
            std::ranges::any_of(state.reads, [&](const TrackedUse& read) { return read.afterWrite && read.position != position && orderedBefore(read); });
        return chained ? Hazard{} : unordered(*state.write);
    }

    void recordUse(QueueHazards& state, uint64_t position, Scope use, uint64_t fenced)
    {
        if (!hasWrite(use.access))
        {
            if (state.write.has_value() && state.write->position == position)
            {
                state.write->scope = merged(state.write->scope, use);
                return;
            }
            const auto same = std::ranges::find(state.reads, position, &TrackedUse::position);
            if (same != state.reads.end())
            {
                same->scope = merged(same->scope, use);
                return;
            }
            const bool afterWrite = state.write.has_value() && (state.write->position <= fenced || ordered(*state.write, use));
            const TrackedUse read{ .position = position, .scope = use, .afterWrite = afterWrite };
            // A read alike to one remembered adds nothing, so reads repeated without a write between keep the state bounded.
            if (std::ranges::none_of(state.reads, [&](const TrackedUse& other) { return alike(other, read, position); }))
            {
                state.reads.push_back(read);
            }
            return;
        }
        // The reads and write of this command join the new write; every earlier use is ordered before it or was reported.
        Scope scope = use;
        if (state.write.has_value() && state.write->position == position)
        {
            scope = merged(scope, state.write->scope);
        }
        for (const TrackedUse& read : state.reads)
        {
            if (read.position == position)
            {
                scope = merged(scope, read.scope);
            }
        }
        state.write = TrackedUse{ .position = position, .scope = scope };
        state.reads.clear();
    }

    void recordBarrier(QueueHazards& state, uint64_t position, Scope source, Scope destination)
    {
        const auto reach = [&](TrackedUse& use) {
            if (use.position >= position)
            {
                return;
            }
            // A transition is ordered only through a chain, from its own destination, its first reach.
            const bool orders = (!use.transition && sourceCovers(source, use.scope)) || chains(use, position, source);
            // The first barrier of each kind is kept: an earlier one orders whatever a later one of its kind would.
            const Reach added{ .destination = destination, .sourceCovers = orders, .position = position };
            if (std::ranges::none_of(use.reaches, [&](const Reach& reach) { return sameKind(reach, added); }))
            {
                use.reaches.push_back(added);
            }
        };
        if (state.write.has_value())
        {
            reach(*state.write);
        }
        std::ranges::for_each(state.reads, reach);
        // Reads the barrier left alike are judged alike from now on; keep the first of each.
        std::vector<TrackedUse> distinct;
        distinct.reserve(state.reads.size());
        for (TrackedUse& read : state.reads)
        {
            if (std::ranges::none_of(distinct, [&](const TrackedUse& kept) { return alike(kept, read, position); }))
            {
                distinct.push_back(std::move(read));
            }
        }
        state.reads = std::move(distinct);
    }

    Hazard checkTransition(const QueueHazards& state, uint64_t position, Scope source, bool discard, uint64_t fenced)
    {
        // A fence wait or the CPU's observation orders an earlier use as a chain would.
        const auto chained = [&](const TrackedUse& earlier) { return earlier.position <= fenced || chains(earlier, position, source); };
        const auto orderedBefore = [&](const TrackedUse& earlier) { return transitionOrders(source, discard, earlier) || chained(earlier); };
        const auto missed = [](const TrackedUse& use) {
            return Hazard{ .kind = HazardKind::Unordered, .earlier = use.scope, .earlierTransition = use.transition };
        };
        for (const TrackedUse& read : std::views::reverse(state.reads))
        {
            if (!orderedBefore(read))
            {
                return missed(read);
            }
        }
        if (!state.write.has_value())
        {
            return Hazard{};
        }
        // With no use since the last transition, only an execution chain from its destination stage orders the two: the
        // transition's own reach, or a later barrier whose source stage shares a stage with it.
        if (state.write->transition && state.reads.empty())
        {
            return chained(*state.write) ? Hazard{} : missed(*state.write);
        }
        if (orderedBefore(*state.write))
        {
            return Hazard{};
        }
        // Every read is ordered before the transition by now, so one a barrier ordered after the last write chains the two.
        const bool throughRead = std::ranges::any_of(state.reads, [](const TrackedUse& read) { return read.afterWrite; });
        return throughRead ? Hazard{} : missed(*state.write);
    }

    void recordTransition(QueueHazards& state, uint64_t position, Scope destination)
    {
        state.write = TrackedUse{ .position = position,
                                  .scope = destination,
                                  .transition = true,
                                  .reaches = { Reach{ .destination = destination, .sourceCovers = true, .position = position } } };
        state.reads.clear();
    }

    std::optional<QueueHazard> checkOtherQueues(const UnitHazards& unit, QueueType queue, Scope use, const Clock& ordered, bool transition)
    {
        const bool writes = transition || hasWrite(use.access);
        for (size_t index = 0; index < unit.queues.size(); ++index)
        {
            const QueueType other = static_cast<QueueType>(index);
            if (other == queue)
            {
                continue;
            }
            const auto missed = [&](const TrackedUse& earlier) { return (writes || isWrite(earlier)) && !covers(ordered, other, earlier.position); };
            const QueueHazards& state = unit.queues[index];
            if (state.write.has_value() && missed(*state.write))
            {
                return QueueHazard{ .queue = other, .earlier = state.write->scope, .earlierTransition = state.write->transition };
            }
            // Reads conflict only with a write.
            const auto read = std::ranges::find_if(state.reads, missed);
            if (read != state.reads.end())
            {
                return QueueHazard{ .queue = other, .earlier = read->scope };
            }
        }
        return std::nullopt;
    }

    WriteOrder lastWriteOrder(const QueueHazards& state, Scope use, uint64_t fenced)
    {
        if (!state.write.has_value())
        {
            return WriteOrder::None;
        }
        if (state.write->position <= fenced || ordered(*state.write, use))
        {
            return WriteOrder::Ordered;
        }
        const bool reached =
            std::ranges::any_of(state.write->reaches, [&](const Reach& reach) { return destinationCovers(reach.destination, use, isWrite(*state.write)); });
        return reached ? WriteOrder::Unordered : WriteOrder::Missing;
    }

    bool mergeable(const QueueHazards& a, const QueueHazards& b, uint64_t floor)
    {
        const auto older = [floor](const TrackedUse& use) { return use.position < floor; };
        const auto contains = [floor](const std::vector<TrackedUse>& reads, const TrackedUse& read) {
            return std::ranges::any_of(reads, [&](const TrackedUse& other) { return alike(other, read, floor); });
        };
        if (a.write.has_value() != b.write.has_value() || a.reads.size() != b.reads.size())
        {
            return false;
        }
        if (a.write.has_value() && !(older(*a.write) && older(*b.write) && alike(*a.write, *b.write, floor)))
        {
            return false;
        }
        return std::ranges::all_of(a.reads, older) && std::ranges::all_of(b.reads, older) &&
               std::ranges::all_of(a.reads, [&](const TrackedUse& read) { return contains(b.reads, read); });
    }

    bool mergeable(const UnitHazards& a, const UnitHazards& b, const std::array<uint64_t, 3>& floor)
    {
        for (size_t queue = 0; queue < a.queues.size(); ++queue)
        {
            if (!mergeable(a.queues[queue], b.queues[queue], floor[queue]))
            {
                return false;
            }
        }
        return true;
    }
} // namespace rojoRHI::core

namespace rojoRHI::core {
    void noteHeapUse(HeapUses& uses, QueueType queue, HeapOwner owner, uint64_t position, Scope scope, bool transition)
    {
        std::optional<HeapUse>& last = uses[static_cast<size_t>(queue)];
        if (last.has_value() && last->owner == owner && last->use.position == position)
        {
            last->use.scope = Scope{ .stage = last->use.scope.stage | scope.stage, .access = last->use.scope.access | scope.access };
            last->use.transition = last->use.transition || transition;
            return;
        }
        last = HeapUse{ .owner = owner, .use = TrackedUse{ .position = position, .scope = scope, .transition = transition } };
    }

    void reachHeapUse(HeapUses& uses, QueueType queue, uint64_t position, Scope source, Scope destination)
    {
        std::optional<HeapUse>& last = uses[static_cast<size_t>(queue)];
        if (!last.has_value() || last->use.position >= position)
        {
            return;
        }
        // A barrier of another call that orders the use and shares a stage with this source chains into it, as VU-rojo-sync-0024
        // reads a chain.
        const bool chains = std::ranges::any_of(last->use.reaches, [&](const Reach& reach) {
            return reach.position != position && reach.sourceCovers && sharesStage(reach.destination.stage, source.stage);
        });
        // The first barrier of each kind is kept: an earlier one orders whatever a later one of its kind would.
        const Reach added{ .destination = destination, .sourceCovers = chains || sourceCovers(source, last->use.scope), .position = position };
        const bool known = std::ranges::any_of(last->use.reaches, [&](const Reach& reach) {
            return reach.destination == added.destination && reach.sourceCovers == added.sourceCovers;
        });
        if (!known)
        {
            last->use.reaches.push_back(added);
        }
    }

    bool aliasOrdered(const HeapUse& other, Scope use)
    {
        const bool writes = other.use.transition || hasWrite(other.use.scope.access);
        return std::ranges::any_of(other.use.reaches, [&](const Reach& reach) {
            return reach.sourceCovers && destinationCovers(reach.destination, use, writes);
        });
    }

    void markAlias(std::optional<AliasMark>& mark, HeapOwner owner, uint64_t position, Scope scope)
    {
        if (mark.has_value() && mark->owner == owner && mark->position == position)
        {
            mark->scope = Scope{ .stage = mark->scope.stage | scope.stage, .access = mark->scope.access | scope.access };
            return;
        }
        if (!mark.has_value() || mark->position < position)
        {
            mark = AliasMark{ .owner = owner, .position = position, .scope = scope };
        }
    }

    void markAlias(AliasMarks& marks, uint64_t begin, uint64_t end, HeapOwner owner, uint64_t position, Scope scope)
    {
        for (AliasMarks::Range& range : marks.isolate(begin, end))
        {
            markAlias(range.state, owner, position, scope);
        }
        marks.merge(begin, end);
    }

    void clearCovered(AliasMarks& marks, uint64_t begin, uint64_t end, QueueType queue, const Clock& ordered)
    {
        for (AliasMarks::Range& range : marks.ranges())
        {
            if (range.state.has_value() && covers(ordered, queue, range.state->position))
            {
                range.state.reset();
            }
        }
        marks.merge(begin, end);
    }
} // namespace rojoRHI::core

namespace rojoRHI::core {
    namespace {
        TexelBox spanning(uint64_t x0, uint64_t y0, uint64_t z0, uint64_t x1, uint64_t y1, uint64_t z1)
        {
            return TexelBox{ .offset = { static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), static_cast<uint32_t>(z0) },
                             .extent = { static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0), static_cast<uint32_t>(z1 - z0) } };
        }
    } // namespace

    std::vector<TexelBox> subtract(const TexelBox& from, const TexelBox& cut)
    {
        if (!overlaps(from, cut))
        {
            return { from };
        }
        const uint64_t fromX0 = from.offset.x, fromX1 = fromX0 + from.extent.width;
        const uint64_t fromY0 = from.offset.y, fromY1 = fromY0 + from.extent.height;
        const uint64_t fromZ0 = from.offset.z, fromZ1 = fromZ0 + from.extent.depth;
        // The texels both boxes hold.
        const uint64_t x0 = std::max<uint64_t>(fromX0, cut.offset.x), x1 = std::min<uint64_t>(fromX1, uint64_t{ cut.offset.x } + cut.extent.width);
        const uint64_t y0 = std::max<uint64_t>(fromY0, cut.offset.y), y1 = std::min<uint64_t>(fromY1, uint64_t{ cut.offset.y } + cut.extent.height);
        const uint64_t z0 = std::max<uint64_t>(fromZ0, cut.offset.z), z1 = std::min<uint64_t>(fromZ1, uint64_t{ cut.offset.z } + cut.extent.depth);
        // Slabs on either side along x, then within the shared x run along y, then within the shared x and y runs along z.
        std::vector<TexelBox> rest;
        if (fromX0 < x0)
        {
            rest.push_back(spanning(fromX0, fromY0, fromZ0, x0, fromY1, fromZ1));
        }
        if (x1 < fromX1)
        {
            rest.push_back(spanning(x1, fromY0, fromZ0, fromX1, fromY1, fromZ1));
        }
        if (fromY0 < y0)
        {
            rest.push_back(spanning(x0, fromY0, fromZ0, x1, y0, fromZ1));
        }
        if (y1 < fromY1)
        {
            rest.push_back(spanning(x0, y1, fromZ0, x1, fromY1, fromZ1));
        }
        if (fromZ0 < z0)
        {
            rest.push_back(spanning(x0, y0, fromZ0, x1, y1, z0));
        }
        if (z1 < fromZ1)
        {
            rest.push_back(spanning(x0, y0, z1, x1, y1, fromZ1));
        }
        return rest;
    }

    void TileMarks::mark(const std::optional<TexelBox>& box)
    {
        if (!box.has_value())
        {
            m_whole = true;
            m_boxes.clear();
            return;
        }
        if (m_whole)
        {
            return;
        }
        std::erase_if(m_boxes, [&](const TexelBox& marked) { return contains(*box, marked); });
        m_boxes.push_back(*box);
    }

    void TileMarks::clear(const std::optional<TexelBox>& box)
    {
        if (!box.has_value())
        {
            m_whole = false;
            m_boxes.clear();
            return;
        }
        std::vector<TexelBox> kept;
        for (const TexelBox& marked : m_boxes)
        {
            const std::vector<TexelBox> rest = subtract(marked, *box);
            kept.insert(kept.end(), rest.begin(), rest.end());
        }
        m_boxes = std::move(kept);
    }

    bool TileMarks::reaches(const std::optional<TexelBox>& box) const
    {
        if (m_whole)
        {
            return true;
        }
        if (!box.has_value())
        {
            return !m_boxes.empty();
        }
        return std::ranges::any_of(m_boxes, [&](const TexelBox& marked) { return overlaps(*box, marked); });
    }

    size_t TileMarks::count() const
    {
        return (m_whole ? 1 : 0) + m_boxes.size();
    }

    void ByteMarks::mark(uint64_t begin, uint64_t end, QueueType queue, uint64_t position)
    {
        for (OffsetMap<std::optional<ByteMark>>::Range& range : m_ranges.isolate(begin, end))
        {
            range.state = ByteMark{ .queue = queue, .position = position };
        }
        m_ranges.merge(begin, end);
    }

    void ByteMarks::clear(uint64_t begin, uint64_t end)
    {
        for (OffsetMap<std::optional<ByteMark>>::Range& range : m_ranges.isolate(begin, end))
        {
            range.state.reset();
        }
        m_ranges.merge(begin, end);
    }

    void ByteMarks::reach(QueueType queue, const Clock& ordered, Scope destination)
    {
        bool reached = false;
        for (OffsetMap<std::optional<ByteMark>>::Range& range : m_ranges.ranges())
        {
            std::optional<ByteMark>& mark = range.state;
            // The barrier follows a mapping on its own queue in queue order, and one on another queue only through a fence or
            // the CPU's observation.
            if (!mark.has_value() || (mark->queue != queue && !covers(ordered, mark->queue, mark->position)))
            {
                continue;
            }
            std::vector<Scope>& reaches = mark->reaches[static_cast<size_t>(queue)];
            if (std::ranges::find(reaches, destination) == reaches.end())
            {
                reaches.push_back(destination);
                reached = true;
            }
        }
        if (reached)
        {
            m_ranges.merge(0, std::numeric_limits<uint64_t>::max());
        }
    }

    std::optional<ByteMark> ByteMarks::firstUse(uint64_t begin, uint64_t end, QueueType queue, Scope use)
    {
        if (begin >= end)
        {
            return std::nullopt;
        }
        bool marked = false;
        for (const OffsetMap<std::optional<ByteMark>>::Range& range : m_ranges.ranges())
        {
            const std::optional<ByteMark>& mark = range.state;
            if (!mark.has_value() || range.end <= begin || end <= range.begin)
            {
                continue;
            }
            // The use sees the new memory as an aliasing barrier's destination sees it: every stage and access it makes.
            const std::vector<Scope>& reaches = mark->reaches[static_cast<size_t>(queue)];
            if (std::ranges::none_of(reaches, [&](Scope destination) { return destinationCovers(destination, use, true); }))
            {
                return mark;
            }
            marked = true;
        }
        if (marked)
        {
            clear(begin, end);
        }
        return std::nullopt;
    }

    size_t ByteMarks::count() const
    {
        return static_cast<size_t>(std::ranges::count_if(m_ranges.ranges(), [](const OffsetMap<std::optional<ByteMark>>::Range& range) {
            return range.state.has_value();
        }));
    }
} // namespace rojoRHI::core

namespace rojoRHI::core {
    ByteSegments::ByteSegments(uint64_t size) : m_segments{ ByteSegment{ .begin = 0, .end = size } }
    {
    }

    std::span<ByteSegment> ByteSegments::isolate(uint64_t begin, uint64_t end)
    {
        ROJORHI_INTERNAL_ASSERT(begin < end && end <= m_segments.back().end, "a byte range outside its buffer was isolated");
        const size_t first = splitAt(begin);
        const size_t last = splitAt(end);
        return std::span(m_segments).subspan(first, last - first);
    }

    void ByteSegments::merge(uint64_t begin, uint64_t end, const std::array<uint64_t, 3>& floor)
    {
        // The segments holding `begin` and `end - 1`, widened by one neighbour on each side.
        const auto holding = [&](uint64_t offset) {
            return static_cast<size_t>(std::distance(m_segments.begin(), std::ranges::upper_bound(m_segments, offset, {}, &ByteSegment::end)));
        };
        size_t first = holding(begin);
        size_t last = std::min(holding(end - 1) + 1, m_segments.size() - 1);
        first = first == 0 ? 0 : first - 1;
        size_t kept = first;
        for (size_t next = first + 1; next <= last; ++next)
        {
            if (mergeable(m_segments[kept].hazards, m_segments[next].hazards, floor))
            {
                m_segments[kept].end = m_segments[next].end;
                continue;
            }
            ++kept;
            if (kept != next)
            {
                m_segments[kept] = std::move(m_segments[next]);
            }
        }
        m_segments.erase(m_segments.begin() + static_cast<std::ptrdiff_t>(kept) + 1, m_segments.begin() + static_cast<std::ptrdiff_t>(last) + 1);
    }

    std::span<ByteSegment> ByteSegments::segments()
    {
        return m_segments;
    }

    std::span<const ByteSegment> ByteSegments::segments() const
    {
        return m_segments;
    }

    size_t ByteSegments::splitAt(uint64_t offset)
    {
        // The first segment that ends after `offset` holds it.
        const auto holder = std::ranges::upper_bound(m_segments, offset, {}, &ByteSegment::end);
        if (holder == m_segments.end())
        {
            return m_segments.size();
        }
        const size_t index = static_cast<size_t>(std::distance(m_segments.begin(), holder));
        if (holder->begin == offset)
        {
            return index;
        }
        ByteSegment tail = *holder;
        tail.begin = offset;
        m_segments[index].end = offset;
        m_segments.insert(m_segments.begin() + static_cast<std::ptrdiff_t>(index) + 1, std::move(tail));
        return index + 1;
    }
} // namespace rojoRHI::core
