//----------------------------------------------------------------------------------------------------------------------
/// @file Tracker.cpp
/// @brief Implements the validation tracker's state of a device: its resources, and the submissions, fences, frames and clocks that order their uses.
//----------------------------------------------------------------------------------------------------------------------

#include "Core/Tracker/Tracker.h"

#include "Base/Assert.h"
#include "Core/DeviceCore.h"
#include "Core/Recording.h"

#include <algorithm>
#include <format>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace rojoRHI::core {
    namespace {
        // The recording checks keep the range inside the buffer.
        uint64_t rangeEnd(uint64_t offset, uint64_t size, uint64_t total)
        {
            return size == kWholeSize ? total : offset + size;
        }

        [[maybe_unused]] std::string_view queueName(QueueType queue)
        {
            switch (queue)
            {
            case QueueType::Compute: return "Compute";
            case QueueType::Copy: return "Copy";
            default: return "Graphics";
            }
        }

        void reportUseRace([[maybe_unused]] const std::optional<TileRace>& race, [[maybe_unused]] std::string_view memory, [[maybe_unused]] QueueType queue)
        {
            ROJORHI_VU(
                !race.has_value(),
                "VU-rojo-sparse-0013",
                "mapTiles on the {} queue changes the mapping of tiles of {}, which work on the {} queue used at position {}; no fence orders "
                "that work before the change, and the CPU has not seen it complete",
                queueName(queue),
                memory,
                queueName(race->queue),
                race->position
            );
        }
    } // namespace

    //==================================================================================================================
    // Resources
    TrackerLock Tracker::lock()
    {
        return TrackerLock(m_mutex);
    }

    void Tracker::addTexture(
        Texture texture,
        std::string_view label,
        uint32_t mips,
        uint32_t layers,
        Layout initial,
        bool acquired,
        Heap heap,
        uint64_t heapOffset,
        uint64_t heapSize,
        bool sparse,
        bool transient
    )
    {
        const size_t subresources = static_cast<size_t>(mips) * layers;
        TextureState state{ .label = std::string(label),
                            .mips = mips,
                            .layers = layers,
                            .layouts = std::vector<LayoutEvent>(subresources, LayoutEvent{ .layout = initial }),
                            .hazards = std::vector<UnitHazards>(subresources),
                            .acquired = acquired,
                            .transient = transient,
                            .heap = heap,
                            .heapOffset = heapOffset,
                            .heapSize = heapSize };
        if (sparse)
        {
            state.tileUses.resize(subresources);
            state.tileMaps.resize(subresources);
            state.newTiles.resize(subresources);
        }
        const std::lock_guard held(m_mutex);
        if (heap.bits != 0)
        {
            ROJORHI_INTERNAL_ASSERT(heapSize != 0, "a placed texture occupies no bytes of its heap");
            // The texture's first event on each queue follows the uses other resources already made of its bytes there.
            HeapState& placed = m_heaps[heap.bits];
            std::array<AliasMarks, 3> marks;
            for (const HeapSegments::Range& segment : placed.segments.isolate(heapOffset, heapOffset + heapSize))
            {
                for (size_t queue = 0; queue < marks.size(); ++queue)
                {
                    const std::optional<HeapUse>& last = segment.state[queue];
                    if (last.has_value())
                    {
                        markAlias(marks[queue], segment.begin, segment.end, last->owner, last->use.position, last->use.scope);
                    }
                }
            }
            placed.segments.merge(heapOffset, heapOffset + heapSize);
            placed.textures.push_back(texture.bits);
            state.aliases.assign(subresources, marks);
        }
        m_textures.insert_or_assign(texture.bits, std::move(state));
    }

    void Tracker::removeTexture(Texture texture)
    {
        const TrackerLock held = lock();
        removeTexture(held, texture);
    }

    void Tracker::removeTexture([[maybe_unused]] const TrackerLock& held, Texture texture)
    {
        ROJORHI_INTERNAL_ASSERT(held.owns_lock() && held.mutex() == &m_mutex, "a texture was removed without the tracker's lock");
        const auto found = m_textures.find(texture.bits);
        if (found == m_textures.end())
        {
            return;
        }
        const auto heap = m_heaps.find(found->second.heap.bits);
        if (heap != m_heaps.end())
        {
            std::erase(heap->second.textures, texture.bits);
        }
        m_textures.erase(found);
    }

    std::optional<Layout> Tracker::layoutOf(Texture texture, uint32_t mip, uint32_t layer)
    {
        const std::lock_guard held(m_mutex);
        const auto found = m_textures.find(texture.bits);
        if (found == m_textures.end() || mip >= found->second.mips || layer >= found->second.layers)
        {
            return std::nullopt;
        }
        return found->second.layouts[static_cast<size_t>(mip) * found->second.layers + layer].layout;
    }

    void Tracker::addBuffer(Buffer buffer, std::string_view label, uint64_t size, Heap heap, uint64_t heapOffset, bool sparse)
    {
        BufferState state{
            .label = std::string(label), .size = size, .heap = heap, .heapOffset = heapOffset, .segments = ByteSegments(size), .sparse = sparse
        };
        const std::lock_guard held(m_mutex);
        if (heap.bits != 0)
        {
            m_heaps.try_emplace(heap.bits);
        }
        m_buffers.insert_or_assign(buffer.bits, std::move(state));
    }

    void Tracker::removeBuffer(Buffer buffer)
    {
        const std::lock_guard held(m_mutex);
        m_buffers.erase(buffer.bits);
    }

    void Tracker::removeHeap(Heap heap)
    {
        const std::lock_guard held(m_mutex);
        m_heaps.erase(heap.bits);
    }

    std::optional<size_t> Tracker::segmentCount(Buffer buffer)
    {
        const std::lock_guard held(m_mutex);
        const auto found = m_buffers.find(buffer.bits);
        if (found == m_buffers.end())
        {
            return std::nullopt;
        }
        return found->second.segments.segments().size();
    }

    std::optional<size_t> Tracker::fenceValueCount(Fence fence)
    {
        const std::lock_guard held(m_mutex);
        const auto found = m_fences.find(fence.bits);
        if (found == m_fences.end())
        {
            return std::nullopt;
        }
        return found->second.size();
    }

    std::optional<uint64_t> Tracker::lastMapping(Texture texture, uint32_t mip, uint32_t layer, QueueType queue)
    {
        const std::lock_guard held(m_mutex);
        const auto found = m_textures.find(texture.bits);
        if (found == m_textures.end() || found->second.tileMaps.empty() || mip >= found->second.mips || layer >= found->second.layers)
        {
            return std::nullopt;
        }
        return found->second.tileMaps[static_cast<size_t>(mip) * found->second.layers + layer][static_cast<size_t>(queue)].latest(std::nullopt);
    }

    std::optional<size_t> Tracker::aliasMarkCount(Texture texture)
    {
        const std::lock_guard held(m_mutex);
        const auto found = m_textures.find(texture.bits);
        if (found == m_textures.end())
        {
            return std::nullopt;
        }
        size_t count = 0;
        for (const std::array<AliasMarks, 3>& queues : found->second.aliases)
        {
            for (const AliasMarks& marks : queues)
            {
                count += static_cast<size_t>(std::ranges::count_if(marks.ranges(), [](const AliasMarks::Range& range) { return range.state.has_value(); }));
            }
        }
        return count;
    }

    std::optional<size_t> Tracker::heapSegmentCount(Heap heap)
    {
        const std::lock_guard held(m_mutex);
        const auto found = m_heaps.find(heap.bits);
        if (found == m_heaps.end())
        {
            return std::nullopt;
        }
        return found->second.segments.ranges().size();
    }

    WriteOrder Tracker::lastWriteOrder(const TrackerLock& held, QueueType queue, Buffer buffer, uint64_t offset, uint64_t size, Scope use)
    {
        const BufferState* state = locate(held, buffer);
        if (state == nullptr)
        {
            return WriteOrder::None;
        }
        const uint64_t end = rangeEnd(offset, size, state->size);
        const uint64_t fenced = orderedBefore(queue)[static_cast<size_t>(queue)];
        WriteOrder worst = WriteOrder::None;
        for (const ByteSegment& segment : state->segments.segments())
        {
            if (segment.end > offset && segment.begin < end)
            {
                const WriteOrder order = core::lastWriteOrder(segment.hazards.queues[static_cast<size_t>(queue)], use, fenced);
                worst = order > worst ? order : worst;
            }
        }
        return worst;
    }

    //==================================================================================================================
    // Submissions and clocks
    void Tracker::replay(
        [[maybe_unused]] const TrackerLock& held,
        [[maybe_unused]] const TrackerLog& log,
        [[maybe_unused]] QueueType queue,
        [[maybe_unused]] std::string_view list,
        [[maybe_unused]] size_t slot
    )
    {
        // A Release build never replays, since `replayLists` compiles to nothing there, and its tracker holds no advice.
#ifndef NDEBUG
        ROJORHI_INTERNAL_ASSERT(held.owns_lock() && held.mutex() == &m_mutex, "a list was replayed without the tracker's lock");
        ROJORHI_INTERNAL_ASSERT(log.commands.size() == log.events.size(), "a tracker event was logged without its command");
        ROJORHI_INTERNAL_ASSERT(slot < m_advice.lists.size(), "a list was replayed outside its submission's advice");
        // An image presented since the list recorded it is no longer followed. Judging the images first keeps the events that
        // name it from reaching a texture that is gone.
        for ([[maybe_unused]] const Texture image : log.images)
        {
            ROJORHI_VU(
                locate(held, image) != nullptr,
                "VU-rojo-present-0019",
                "the list \"{}\" references the swapchain image {:#x}, which was presented after the list recorded it",
                list,
                image.bits
            );
        }
        ListAdvice& advice = m_advice.lists[slot];
        advice.label = list;
        // Work for a label each rule has already advised, or will not, is skipped.
        const bool judgesBarriers = !m_gate.quiet(AdviceRule::Barrier, list);
        DispatchRunJudge runs(m_gate.quiet(AdviceRule::Batch, list) ? std::vector<std::vector<DispatchMember>>{} : findDispatchCandidates(log));
        uint64_t& position = m_positions[static_cast<size_t>(queue)];
        const auto independent = [&](const DispatchMember& member, uint64_t since) {
            for (size_t index = member.first; index < member.last; ++index)
            {
                if (!passesWithout(held, std::get<UseEvent>(log.events[index]), queue, position, since))
                {
                    return false;
                }
            }
            return true;
        };
        // Work that declared no access logs no event; it runs after the command before it, so it takes that one's position.
        size_t work = 0;
        const auto opaqueBefore = [&](uint64_t command) {
            for (; work < log.work.size() && log.work[work].command < command; ++work)
            {
                if (!log.work[work].declared)
                {
                    adviseOpaque(queue, position);
                }
            }
        };
        // Barrier calls count from 1 in the list, and each kind's records from 0 in the call.
        uint32_t call = 0;
        uint32_t buffers = 0;
        uint32_t textures = 0;
        for (size_t index = 0; index < log.events.size(); ++index)
        {
            // Each command takes the next position on the queue; the events of one command, and the first event of each list,
            // are told apart by the command ordinal.
            if (index == 0 || log.commands[index] != log.commands[index - 1])
            {
                opaqueBefore(log.commands[index]);
                ++position;
                if (!std::holds_alternative<UseEvent>(log.events[index]))
                {
                    ++call;
                    buffers = 0;
                    textures = 0;
                }
                runs.at(index, position, independent);
            }
            // Rule 1 reaches a record only when it is of rule 1's kind or a shadow is open; `memory` names the record's memory only
            // for a record it judges, so other records format nothing.
            const auto barrier = [&](bool advised, const auto& touchOf, const auto& replayed, bool texture, uint32_t record, const auto& memory) {
                ++advice.barrierRecords;
                if (!advised && m_advice.undecided == 0)
                {
                    replayed();
                    return;
                }
                const BarrierTouch touch = touchOf();
                std::optional<std::vector<AdviceShadow>> own = adviseBefore(held, touch, queue, position);
                if (!judgesBarriers)
                {
                    own.reset();
                }
                replayed();
                BarrierSite at{ .call = call, .texture = texture, .index = record };
                if (own.has_value())
                {
                    at.memory = memory(touch);
                }
                adviseAfter(held, touch, queue, position, std::move(own), std::move(at), slot);
            };
            std::visit(
                [&](const auto& record) {
                    using Record = std::decay_t<decltype(record)>;
                    if constexpr (std::is_same_v<Record, UseEvent>)
                    {
                        adviseUse(held, record, queue, position);
                        replayUse(held, record, queue, list, position);
                        if (record.texture.bits != 0)
                        {
                            m_advice.see(record.texture, record.range, position);
                        }
                        else
                        {
                            m_advice.see(record.buffer, record.offset, record.size, position);
                        }
                    }
                    else if constexpr (std::is_same_v<Record, GlobalBarrier>)
                    {
                        barrier(
                            false,
                            [&] { return touchOf(record); },
                            [&] { replayGlobal(record, queue, position); },
                            false,
                            0,
                            [](const BarrierTouch&) { return std::string(); }
                        );
                    }
                    else if constexpr (std::is_same_v<Record, BufferBarrier>)
                    {
                        barrier(
                            true,
                            [&] { return touchOf(held, record); },
                            [&] { replayBuffer(held, record, queue, position); },
                            false,
                            buffers++,
                            [&](const BarrierTouch& touch) {
                                return std::format("bytes {} to {} of the buffer \"{}\"", touch.begin, touch.end, locate(held, record.buffer)->label);
                            }
                        );
                        m_advice.see(record.buffer, record.offset, record.size, position);
                    }
                    else
                    {
                        static_assert(std::is_same_v<Record, TextureBarrier>, "every kind of tracker event has a replay");
                        barrier(
                            record.oldLayout == record.newLayout && record.oldLayout != Layout::Undefined,
                            [&] { return touchOf(held, record); },
                            [&] { replayTexture(held, record, queue, list, position); },
                            true,
                            textures++,
                            [&](const BarrierTouch& touch) {
                                return std::format(
                                    "mips {} to {} and layers {} to {} of the texture \"{}\"",
                                    touch.begin,
                                    touch.end,
                                    touch.baseLayer,
                                    touch.layerEnd,
                                    locate(held, record.texture)->label
                                );
                            }
                        );
                        m_advice.see(record.texture, record.range, position);
                    }
                },
                log.events[index]
            );
        }
        opaqueBefore(std::numeric_limits<uint64_t>::max());
        runs.at(log.events.size(), position, independent);
        advice.runs = runs.runs();
#endif
    }

    void Tracker::wait([[maybe_unused]] const TrackerLock& held, QueueType queue, Fence fence, uint64_t value)
    {
        ROJORHI_INTERNAL_ASSERT(held.owns_lock() && held.mutex() == &m_mutex, "a fence wait was ordered without the tracker's lock");
        const auto found = m_fences.find(fence.bits);
        if (found == m_fences.end())
        {
            // No submission signalled the fence, so the wait names a value at most its initial one, which orders nothing.
            return;
        }
        const std::optional<Clock> reached = found->second.reached(value);
        if (reached.has_value())
        {
            Clock& waited = m_waited[static_cast<size_t>(queue)];
            waited = join(waited, *reached);
        }
        // The submission's commands and its own position come after every position taken so far on the queue.
        found->second.noteWait(queue, value, m_positions[static_cast<size_t>(queue)] + 1);
    }

    void Tracker::submitted([[maybe_unused]] const TrackerLock& held, QueueType queue)
    {
        ROJORHI_INTERNAL_ASSERT(held.owns_lock() && held.mutex() == &m_mutex, "a submission was noted without the tracker's lock");
        const size_t index = static_cast<size_t>(queue);
        m_submitted[index] = ++m_positions[index];
    }

    void Tracker::mapTiles(const TrackerLock& held, QueueType queue, std::span<const TileChange> changes)
    {
        // The waits of earlier submissions to the queue, and what the CPU observed, order other queues' work before the change.
        const Clock ordered = orderedBefore(queue);
        for (const TileChange& change : changes)
        {
            if (change.texture.bits == 0)
            {
                const BufferState* buffer = locate(held, change.buffer);
                if (buffer == nullptr || !buffer->sparse)
                {
                    continue;
                }
                const std::optional<TileRace> race = findRace(buffer->byteUses, change.offset, change.offset + change.size, queue, ordered);
                reportUseRace(
                    race,
                    race.has_value() ? std::format("bytes {} to {} of the buffer \"{}\"", change.offset, change.offset + change.size, buffer->label)
                                     : std::string(),
                    queue
                );
                continue;
            }
            const TextureState* texture = locate(held, change.texture);
            if (texture == nullptr || texture->tileUses.empty())
            {
                continue;
            }
            for (uint32_t mip = change.range.baseMip; mip < change.range.baseMip + change.range.mipCount; ++mip)
            {
                for (uint32_t layer = change.range.baseLayer; layer < change.range.baseLayer + change.range.layerCount; ++layer)
                {
                    const std::optional<TileRace> race =
                        findRace(texture->tileUses[static_cast<size_t>(mip) * texture->layers + layer], change.box, queue, ordered);
                    reportUseRace(
                        race, race.has_value() ? std::format("mip {} layer {} of the texture \"{}\"", mip, layer, texture->label) : std::string(), queue
                    );
                }
            }
        }
        // Every change of the call is one queue operation: one position, which a later use on another queue must be ordered after.
        const size_t index = static_cast<size_t>(queue);
        const uint64_t position = ++m_positions[index];
        for (const TileChange& change : changes)
        {
            if (change.texture.bits == 0)
            {
                BufferState* buffer = locate(held, change.buffer);
                if (buffer != nullptr && buffer->sparse)
                {
                    buffer->byteMaps[index].note(change.offset, change.offset + change.size, position, m_host[index]);
                    // A mapped range's first use must follow a global barrier; an unmapped one has no first use to order.
                    if (change.unmap)
                    {
                        buffer->newBytes.clear(change.offset, change.offset + change.size);
                    }
                    else
                    {
                        buffer->newBytes.mark(change.offset, change.offset + change.size, queue, position);
                    }
                }
                continue;
            }
            TextureState* texture = locate(held, change.texture);
            if (texture == nullptr || texture->tileMaps.empty())
            {
                continue;
            }
            for (uint32_t mip = change.range.baseMip; mip < change.range.baseMip + change.range.mipCount; ++mip)
            {
                for (uint32_t layer = change.range.baseLayer; layer < change.range.baseLayer + change.range.layerCount; ++layer)
                {
                    const size_t subresource = static_cast<size_t>(mip) * texture->layers + layer;
                    texture->tileMaps[subresource][index].note(change.box, position, m_host[index]);
                    // A mapped tile's first event must discard its subresource; an unmapped one has no first use to order.
                    if (change.unmap)
                    {
                        texture->newTiles[subresource].clear(change.box);
                    }
                    else
                    {
                        texture->newTiles[subresource].mark(change.box);
                    }
                }
            }
        }
    }

    void Tracker::signal(const TrackerLock& held, QueueType queue, Fence fence, uint64_t initial, uint64_t value)
    {
        FenceClocks& clocks = m_fences.try_emplace(fence.bits, initial).first->second;
        clocks.signal(value, runningClock(held, queue));
        clocks.noteSignalled(queue, m_positions[static_cast<size_t>(queue)], value);
        // Values the CPU has already seen complete order nothing more than the host clock; one stays as their floor.
        clocks.prune(m_host);
    }

    std::optional<FenceClocks::Signal> Tracker::unorderedSignal([[maybe_unused]] const TrackerLock& held, QueueType queue, Fence fence) const
    {
        ROJORHI_INTERNAL_ASSERT(held.owns_lock() && held.mutex() == &m_mutex, "a fence's last signal was read without the tracker's lock");
        const auto found = m_fences.find(fence.bits);
        if (found == m_fences.end())
        {
            return std::nullopt;
        }
        if (found->second.orderedAfterLast(queue, orderedBefore(queue)))
        {
            return std::nullopt;
        }
        return found->second.lastSignal();
    }

    void Tracker::observe([[maybe_unused]] const TrackerLock& held, Fence fence, uint64_t value)
    {
        ROJORHI_INTERNAL_ASSERT(held.owns_lock() && held.mutex() == &m_mutex, "a fence was observed without the tracker's lock");
        const auto found = m_fences.find(fence.bits);
        if (found == m_fences.end())
        {
            return;
        }
        const std::optional<Clock> reached = found->second.reached(value);
        if (reached.has_value())
        {
            m_host = join(m_host, *reached);
        }
        found->second.noteObserved(value);
    }

    void Tracker::endFrame(const TrackerLock& held, uint64_t frame)
    {
        [[maybe_unused]] const std::optional<QueueType> open = unjoined(held);
        ROJORHI_VU(
            !open.has_value(),
            "VU-rojo-device-0006",
            "endFrame closes frame {}, but the submission to the {} queue at position {} is not ordered before the frame's graphics-queue "
            "signal: no graphics submission of the frame waits, directly or through other fences, on a value signalled by or after it",
            frame,
            queueName(*open),
            m_submitted[static_cast<size_t>(*open)]
        );
        // The frame's signal is a graphics queue operation after the frame's submissions on every backend, so it takes its own
        // position: a CPU that sees the frame retire has seen a later graphics signal than any submission's (VU-rojo-queue-0009).
        ++m_positions[static_cast<size_t>(QueueType::Graphics)];
        m_frames.insert_or_assign(frame, runningClock(held, QueueType::Graphics));
    }

    void Tracker::beginFrame([[maybe_unused]] const TrackerLock& held, uint64_t retired)
    {
        ROJORHI_INTERNAL_ASSERT(held.owns_lock() && held.mutex() == &m_mutex, "a frame was begun without the tracker's lock");
        m_frameStart = m_positions;
        const auto found = m_frames.find(retired);
        if (retired == 0 || found == m_frames.end())
        {
            return;
        }
        m_host = join(m_host, found->second);
        m_frames.erase(m_frames.begin(), std::next(found));
    }

    std::optional<QueueType> Tracker::unjoined(const TrackerLock& held) const
    {
        // The graphics submissions of the frame join a compute or copy submission through the values they waited on, which the
        // graphics running clock gathers; the queue's later submissions of the frame cover its earlier ones in queue order.
        const Clock graphics = runningClock(held, QueueType::Graphics);
        for (const QueueType queue : { QueueType::Compute, QueueType::Copy })
        {
            const size_t index = static_cast<size_t>(queue);
            if (m_submitted[index] > m_frameStart[index] && !covers(graphics, queue, m_submitted[index]))
            {
                return queue;
            }
        }
        return std::nullopt;
    }

    std::optional<QueueType> Tracker::unjoined()
    {
        const TrackerLock held = lock();
        return unjoined(held);
    }

    void Tracker::removeFence(Fence fence)
    {
        const std::lock_guard held(m_mutex);
        m_fences.erase(fence.bits);
    }

    Clock Tracker::runningClock([[maybe_unused]] const TrackerLock& held, QueueType queue) const
    {
        ROJORHI_INTERNAL_ASSERT(held.owns_lock() && held.mutex() == &m_mutex, "a running clock was read without the tracker's lock");
        // Every submission's clock holds the queue's earlier waits, so the join of them is the waits' join with the queue's
        // own position advanced to its last command.
        Clock running = m_waited[static_cast<size_t>(queue)];
        running[static_cast<size_t>(queue)] = m_positions[static_cast<size_t>(queue)];
        return running;
    }

    Clock Tracker::runningClock(QueueType queue)
    {
        const TrackerLock held = lock();
        return runningClock(held, queue);
    }

    Clock Tracker::hostClock([[maybe_unused]] const TrackerLock& held) const
    {
        ROJORHI_INTERNAL_ASSERT(held.owns_lock() && held.mutex() == &m_mutex, "the host clock was read without the tracker's lock");
        return m_host;
    }

    Clock Tracker::hostClock()
    {
        const TrackerLock held = lock();
        return hostClock(held);
    }
} // namespace rojoRHI::core
