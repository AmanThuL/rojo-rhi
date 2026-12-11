//----------------------------------------------------------------------------------------------------------------------
/// @file TrackerState.cpp
/// @brief Implements the vector clocks of queues and fences, the per-queue events of sparse tiles, and the counting of objects unsubmitted lists reference.
//----------------------------------------------------------------------------------------------------------------------

#include "Core/Tracker/TrackerState.h"

#include "Base/Assert.h"
#include "Core/Tracker/References.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <ranges>
#include <string>

namespace rojoRHI::core {
    Clock join(const Clock& a, const Clock& b)
    {
        Clock joined{};
        for (size_t queue = 0; queue < joined.size(); ++queue)
        {
            joined[queue] = std::max(a[queue], b[queue]);
        }
        return joined;
    }

    Clock meet(const Clock& a, const Clock& b)
    {
        Clock met{};
        for (size_t queue = 0; queue < met.size(); ++queue)
        {
            met[queue] = std::min(a[queue], b[queue]);
        }
        return met;
    }

    bool covers(const Clock& clock, QueueType queue, uint64_t position)
    {
        return position != 0 && position <= clock[static_cast<size_t>(queue)];
    }

    FenceClocks::FenceClocks(uint64_t initial) : m_initial(initial)
    {
    }

    void FenceClocks::signal(uint64_t value, const Clock& clock)
    {
        ROJORHI_INTERNAL_ASSERT(value > m_initial && (m_values.empty() || value > m_values.back().first), "a fence value was signalled out of order");
        // Each earlier value may be reached by this one first, so its meet takes this clock in; once an earlier meet is already
        // below it, every meet before that one is too.
        for (auto& [earlier, met] : std::views::reverse(m_values))
        {
            const Clock lowered = meet(met, clock);
            if (lowered == met)
            {
                break;
            }
            met = lowered;
        }
        m_values.emplace_back(value, clock);
    }

    void FenceClocks::noteSignalled(QueueType queue, uint64_t position, uint64_t value)
    {
        const uint64_t before = m_last.has_value() ? m_last->value : m_initial;
        m_last = Signal{ .queue = queue, .position = position, .value = value, .before = before };
        m_ownWaits = {};
        m_ownObserved = false;
    }

    void FenceClocks::noteWait(QueueType queue, uint64_t value, uint64_t position)
    {
        uint64_t& earliest = m_ownWaits[static_cast<size_t>(queue)];
        if (m_last.has_value() && value > m_last->before && earliest == 0)
        {
            earliest = position;
        }
    }

    void FenceClocks::noteObserved(uint64_t value)
    {
        if (m_last.has_value() && value > m_last->before)
        {
            m_ownObserved = true;
        }
    }

    bool FenceClocks::orderedAfterLast(QueueType queue, const Clock& ordered) const
    {
        if (!m_last.has_value() || m_last->queue == queue || m_ownObserved)
        {
            return true;
        }
        // A later submission on the signal's queue takes a greater position than the signalling one, whose own signals all
        // carry its position.
        if (covers(ordered, m_last->queue, m_last->position + 1))
        {
            return true;
        }
        for (size_t other = 0; other < m_ownWaits.size(); ++other)
        {
            const uint64_t earliest = m_ownWaits[other];
            // Queue order carries a wait on `queue` itself; another queue's reaches this one through the clocks.
            if (earliest != 0 && (other == static_cast<size_t>(queue) || covers(ordered, static_cast<QueueType>(other), earliest)))
            {
                return true;
            }
        }
        return false;
    }

    std::optional<FenceClocks::Signal> FenceClocks::lastSignal() const
    {
        return m_last;
    }

    void FenceClocks::prune(const Clock& host)
    {
        // The stored meets rise along the list, since each is at most the next, so the values the host clock covers are a
        // prefix; the last of them stays as the floor every earlier value now reaches.
        size_t floor = 0;
        while (floor + 1 < m_values.size() && join(m_values[floor + 1].second, host) == host)
        {
            ++floor;
        }
        if (floor != 0)
        {
            m_values.erase(m_values.begin(), m_values.begin() + static_cast<std::ptrdiff_t>(floor));
        }
    }

    size_t FenceClocks::size() const
    {
        return m_values.size();
    }

    std::optional<Clock> FenceClocks::reached(uint64_t value) const
    {
        if (value <= m_initial)
        {
            return std::nullopt;
        }
        const auto found = std::ranges::lower_bound(m_values, value, {}, &std::pair<uint64_t, Clock>::first);
        if (found == m_values.end())
        {
            return std::nullopt;
        }
        return found->second;
    }
} // namespace rojoRHI::core

namespace rojoRHI::core {
    namespace {
        bool overlapsOnAxis(uint32_t aBegin, uint32_t aSize, uint32_t bBegin, uint32_t bSize)
        {
            return uint64_t{ aBegin } < uint64_t{ bBegin } + bSize && uint64_t{ bBegin } < uint64_t{ aBegin } + aSize;
        }

        bool containsOnAxis(uint32_t outerBegin, uint32_t outerSize, uint32_t innerBegin, uint32_t innerSize)
        {
            return outerBegin <= innerBegin && uint64_t{ innerBegin } + innerSize <= uint64_t{ outerBegin } + outerSize;
        }
    } // namespace

    bool overlaps(const TexelBox& a, const TexelBox& b)
    {
        return overlapsOnAxis(a.offset.x, a.extent.width, b.offset.x, b.extent.width) &&
               overlapsOnAxis(a.offset.y, a.extent.height, b.offset.y, b.extent.height) &&
               overlapsOnAxis(a.offset.z, a.extent.depth, b.offset.z, b.extent.depth);
    }

    bool contains(const TexelBox& outer, const TexelBox& inner)
    {
        return containsOnAxis(outer.offset.x, outer.extent.width, inner.offset.x, inner.extent.width) &&
               containsOnAxis(outer.offset.y, outer.extent.height, inner.offset.y, inner.extent.height) &&
               containsOnAxis(outer.offset.z, outer.extent.depth, inner.offset.z, inner.extent.depth);
    }

    void TileEvents::note(const std::optional<TexelBox>& box, uint64_t position, uint64_t floor)
    {
        if (!box.has_value())
        {
            // Every part is older, so the whole event is the latest of each of its texels.
            m_whole = position;
            m_parts.clear();
            return;
        }
        std::erase_if(m_parts, [&](const std::pair<TexelBox, uint64_t>& part) { return part.second <= floor || contains(*box, part.first); });
        if (m_whole <= floor)
        {
            m_whole = 0;
        }
        m_parts.emplace_back(*box, position);
    }

    uint64_t TileEvents::latest(const std::optional<TexelBox>& box) const
    {
        uint64_t found = m_whole;
        for (const auto& [part, position] : m_parts)
        {
            if (!box.has_value() || overlaps(*box, part))
            {
                found = std::max(found, position);
            }
        }
        return found;
    }

    size_t TileEvents::parts() const
    {
        return m_parts.size();
    }

    void ByteEvents::note(uint64_t begin, uint64_t end, uint64_t position, uint64_t floor)
    {
        for (OffsetMap<uint64_t>::Range& range : m_ranges.ranges())
        {
            if (range.state <= floor)
            {
                range.state = 0;
            }
        }
        for (OffsetMap<uint64_t>::Range& range : m_ranges.isolate(begin, end))
        {
            range.state = position;
        }
        m_ranges.merge(0, std::numeric_limits<uint64_t>::max());
    }

    uint64_t ByteEvents::latest(uint64_t begin, uint64_t end) const
    {
        uint64_t found = 0;
        for (const OffsetMap<uint64_t>::Range& range : m_ranges.ranges())
        {
            if (range.begin < end && begin < range.end)
            {
                found = std::max(found, range.state);
            }
        }
        return found;
    }

    size_t ByteEvents::ranges() const
    {
        return m_ranges.ranges().size();
    }

    std::optional<TileRace> findRace(const std::array<TileEvents, 3>& events, const std::optional<TexelBox>& box, QueueType queue, const Clock& ordered)
    {
        for (size_t index = 0; index < events.size(); ++index)
        {
            const QueueType other = static_cast<QueueType>(index);
            const uint64_t position = events[index].latest(box);
            if (other != queue && position != 0 && !covers(ordered, other, position))
            {
                return TileRace{ .queue = other, .position = position };
            }
        }
        return std::nullopt;
    }

    std::optional<TileRace> findRace(const std::array<ByteEvents, 3>& events, uint64_t begin, uint64_t end, QueueType queue, const Clock& ordered)
    {
        for (size_t index = 0; index < events.size(); ++index)
        {
            const QueueType other = static_cast<QueueType>(index);
            const uint64_t position = events[index].latest(begin, end);
            if (other != queue && position != 0 && !covers(ordered, other, position))
            {
                return TileRace{ .queue = other, .position = position };
            }
        }
        return std::nullopt;
    }
} // namespace rojoRHI::core

namespace rojoRHI::core {
    namespace {
        [[maybe_unused]] uint32_t& countOf(ListReferences& refs, RefKind kind)
        {
            switch (kind)
            {
            case RefKind::Root: return refs.roots;
            case RefKind::Addr: return refs.addrs;
            case RefKind::Handle: break;
            }
            return refs.others;
        }

        // Returns false when the handle is not live, or for a frame-arena page named by address: frame data resolves to no
        // caller buffer.
        template<typename Handle> [[maybe_unused]] bool adjust(DeviceCore& core, Handle handle, RefKind kind, int delta, bool& image)
        {
            bool applied = false;
            core.pool<Handle>().update(handle, [&](auto& record) {
                if constexpr (std::is_same_v<Handle, Buffer>)
                {
                    if (delta > 0 && kind != RefKind::Handle && record.arenaFrame != 0)
                    {
                        return;
                    }
                }
                if constexpr (std::is_same_v<Handle, Texture>)
                {
                    image = record.swapchainImage;
                }
                uint32_t& count = countOf(record.refs, kind);
                count = static_cast<uint32_t>(static_cast<int64_t>(count) + delta);
                applied = true;
            });
            return applied;
        }

        [[maybe_unused]] bool adjustBits(DeviceCore& core, uint64_t bits, RefKind kind, int delta, bool& image)
        {
            const auto tag = static_cast<uint8_t>(bits >> 56);
            if (tag == handleTypeTag<Buffer>())
            {
                return adjust(core, Buffer{ bits }, kind, delta, image);
            }
            if (tag == handleTypeTag<Texture>())
            {
                return adjust(core, Texture{ bits }, kind, delta, image);
            }
            if (tag == handleTypeTag<Pipeline>())
            {
                return adjust(core, Pipeline{ bits }, kind, delta, image);
            }
            if (tag == handleTypeTag<Upscaler>())
            {
                return adjust(core, Upscaler{ bits }, kind, delta, image);
            }
            return false; // A type no recorded command names.
        }

        [[maybe_unused]] std::unordered_set<uint64_t>& setOf(TrackerLog& log, RefKind kind)
        {
            switch (kind)
            {
            case RefKind::Root: return log.rootRefs;
            case RefKind::Addr: return log.addrRefs;
            case RefKind::Handle: break;
            }
            return log.otherRefs;
        }

        [[maybe_unused]] void releaseSet(DeviceCore& core, std::unordered_set<uint64_t>& set, RefKind kind)
        {
            for (const uint64_t bits : set)
            {
                bool image = false;
                adjustBits(core, bits, kind, -1, image);
            }
            set.clear();
        }
    } // namespace

    void noteReferenceChecked([[maybe_unused]] CommandListCore& list, [[maybe_unused]] RefKind kind, [[maybe_unused]] uint64_t handleBits)
    {
#ifndef NDEBUG
        if (!list.device->validation() || handleBits == 0)
        {
            return;
        }
        std::unordered_set<uint64_t>& set = setOf(list.trackerLog, kind);
        if (set.contains(handleBits))
        {
            return;
        }
        bool image = false;
        if (!adjustBits(*list.device, handleBits, kind, 1, image))
        {
            return;
        }
        set.insert(handleBits);
        if (image)
        {
            list.trackerLog.images.push_back(Texture{ handleBits });
        }
#endif
    }

    void releaseReferencesChecked([[maybe_unused]] CommandListCore& list)
    {
#ifndef NDEBUG
        if (list.device == nullptr)
        {
            return;
        }
        releaseSet(*list.device, list.trackerLog.rootRefs, RefKind::Root);
        releaseSet(*list.device, list.trackerLog.addrRefs, RefKind::Addr);
        releaseSet(*list.device, list.trackerLog.otherRefs, RefKind::Handle);
#endif
    }

    void releaseSubmittedChecked([[maybe_unused]] std::span<const CommandList> lists)
    {
#ifndef NDEBUG
        for (const CommandList& list : lists)
        {
            CommandListCore& core = coreOf(list);
            for (const std::string& advice : core.trackerLog.advice)
            {
                ROJORHI_LOG_WARN("{}", advice);
            }
            core.trackerLog.advice.clear();
            releaseReferencesChecked(core);
        }
#endif
    }

    template<typename Handle> void checkUnreferencedChecked([[maybe_unused]] DeviceCore& core, [[maybe_unused]] Handle handle)
    {
#ifndef NDEBUG
        if (!core.validation())
        {
            return;
        }
        // The read here and the release below are separate lock holds; a race with a thread recording a reference is misuse.
        ListReferences refs;
        std::string label;
        // A handle that is not live is left to the destroy, which reports VU-rojo-core-0001 to 0003.
        core.pool<Handle>().update(handle, [&](const auto& record) {
            if constexpr (requires { record.refs; })
            {
                refs = record.refs;
                label = record.label;
            }
        });
        ROJORHI_VU(
            refs.roots == 0,
            "VU-rojo-abi-0003",
            "the buffer \"{}\" is destroyed while {} unsubmitted lists use an address in it as their root",
            label,
            refs.roots
        );
        ROJORHI_VU(
            refs.addrs == 0, "VU-rojo-buffer-0019", "the buffer \"{}\" is destroyed while {} unsubmitted lists were passed an address in it", label, refs.addrs
        );
        ROJORHI_VU(refs.others == 0, "VU-rojo-device-0007", "the object \"{}\" is destroyed while {} unsubmitted lists reference it", label, refs.others);
#endif
    }

    template void checkUnreferencedChecked<Buffer>(DeviceCore&, Buffer);
    template void checkUnreferencedChecked<Texture>(DeviceCore&, Texture);
    template void checkUnreferencedChecked<Pipeline>(DeviceCore&, Pipeline);
    template void checkUnreferencedChecked<ShaderLibrary>(DeviceCore&, ShaderLibrary);
    template void checkUnreferencedChecked<Heap>(DeviceCore&, Heap);
    template void checkUnreferencedChecked<Fence>(DeviceCore&, Fence);
    template void checkUnreferencedChecked<Upscaler>(DeviceCore&, Upscaler);
} // namespace rojoRHI::core
