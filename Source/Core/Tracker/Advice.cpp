//----------------------------------------------------------------------------------------------------------------------
/// @file Advice.cpp
/// @brief Implements the validation tracker's advice: the deferred verdict on barrier records and the dispatch runs; `Tracker.h` declares its methods.
//----------------------------------------------------------------------------------------------------------------------

#include "Core/Tracker/Advice.h"

#include "Base/Assert.h"
#include "Core/Tracker/Tracker.h"

#include <algorithm>
#include <format>
#include <limits>
#include <span>
#include <tuple>
#include <utility>
#include <variant>

#ifndef NDEBUG
namespace rojoRHI::core {
    namespace {
        constexpr std::string_view kUnnamed = "rojorhi.commandlist.unnamed";

        // The limit every message states, since the tracker sees only what a list declares and its other commands log.
        constexpr std::string_view kReads =
            "; advice reads declared and observed accesses only, and takes a draw or dispatch that declares some of its accesses to declare all";

        std::string_view queueName(QueueType queue)
        {
            switch (queue)
            {
            case QueueType::Compute: return "Compute";
            case QueueType::Copy: return "Copy";
            default: return "Graphics";
            }
        }

        uint64_t rangeEnd(uint64_t offset, uint64_t size, uint64_t total)
        {
            return size == kWholeSize ? total : offset + size;
        }

        uint32_t resolvedCount(uint32_t base, uint32_t count, uint32_t total)
        {
            return count == kAllMips ? total - base : count;
        }

        // The memory a use names, without the resource's size: a whole range runs to the end of every resource.
        struct Footprint
        {
            uint64_t bits = 0;
            bool texture = false;
            uint64_t begin = 0;
            uint64_t end = 0;
            uint32_t layerBegin = 0;
            uint32_t layerEnd = 0;
            bool writes = false;
        };

        Footprint footprintOf(const UseEvent& use)
        {
            constexpr uint32_t kAll = std::numeric_limits<uint32_t>::max();
            if (use.texture.bits == 0)
            {
                const uint64_t end = use.size == kWholeSize ? std::numeric_limits<uint64_t>::max() : use.offset + use.size;
                return Footprint{ .bits = use.buffer.bits, .begin = use.offset, .end = end, .writes = hasWrite(use.access) };
            }
            const uint32_t mipEnd = use.range.mipCount == kAllMips ? kAll : use.range.baseMip + use.range.mipCount;
            const uint32_t layerEnd = use.range.layerCount == kAllLayers ? kAll : use.range.baseLayer + use.range.layerCount;
            return Footprint{ .bits = use.texture.bits,
                              .texture = true,
                              .begin = use.range.baseMip,
                              .end = mipEnd,
                              .layerBegin = use.range.baseLayer,
                              .layerEnd = layerEnd,
                              .writes = hasWrite(use.access) };
        }

        bool conflicts(const Footprint& a, const Footprint& b)
        {
            if (a.bits != b.bits || a.texture != b.texture || !(a.writes || b.writes))
            {
                return false;
            }
            const bool bytes = a.begin < b.end && b.begin < a.end;
            return a.texture ? bytes && a.layerBegin < b.layerEnd && b.layerBegin < a.layerEnd : bytes;
        }

        // A barrier call that may separate members of a run: one that transitions no layout, since a transition must stay
        // where it is, between the uses on either side of it.
        bool separates(const TrackerLog& log, size_t first, size_t last)
        {
            for (size_t index = first; index < last; ++index)
            {
                const TrackerEvent& event = log.events[index];
                if (std::holds_alternative<UseEvent>(event))
                {
                    return false;
                }
                const TextureBarrier* texture = std::get_if<TextureBarrier>(&event);
                if (texture != nullptr && (texture->oldLayout != texture->newLayout || texture->oldLayout == Layout::Undefined))
                {
                    return false;
                }
            }
            return first < last;
        }
    } // namespace

    AdviceGate::Admit AdviceGate::admit(AdviceRule rule, std::string_view label)
    {
        // Once per list label, per rule and per device, carrying the count of the first submission that finds something.
        std::unordered_set<std::string>& labels = m_labels[static_cast<size_t>(rule)];
        if (labels.contains(std::string(label)))
        {
            return Admit::Quiet;
        }
        if (labels.size() >= kLabels)
        {
            return std::exchange(m_bounded[static_cast<size_t>(rule)], true) ? Admit::Quiet : Admit::Bound;
        }
        labels.emplace(label);
        return Admit::Report;
    }

    bool AdviceGate::quiet(AdviceRule rule, std::string_view label) const
    {
        return m_bounded[static_cast<size_t>(rule)] || m_labels[static_cast<size_t>(rule)].contains(std::string(label));
    }

    void DispatchRunJudge::close(size_t begin, size_t end)
    {
        if (end - begin < 3)
        {
            return;
        }
        if (m_found.runs == 0)
        {
            m_found.firstDispatch = m_candidates[m_run][begin].number;
            m_found.firstLength = static_cast<uint32_t>(end - begin);
        }
        ++m_found.runs;
    }

    void SubmissionAdvice::clear(size_t listCount)
    {
        lists.assign(listCount, ListAdvice{});
        candidates.clear();
        shadows.clear();
        buffers.clear();
        textures.clear();
        seenBytes.clear();
        seenSubresources.clear();
        seenFull = false;
        created = 0;
        undecided = 0;
    }

    void SubmissionAdvice::see(Buffer buffer, uint64_t offset, uint64_t size, uint64_t position)
    {
        const uint64_t end = size == kWholeSize ? std::numeric_limits<uint64_t>::max() : offset + size;
        if (!seenBytes.empty() && seenBytes.back().bits == buffer.bits && seenBytes.back().begin == offset && seenBytes.back().end == end)
        {
            return;
        }
        if (seenBytes.size() == kShadowCap)
        {
            seenFull = true;
            return;
        }
        seenBytes.push_back(SeenBytes{ .bits = buffer.bits, .begin = offset, .end = end, .position = position });
    }

    void SubmissionAdvice::see(Texture texture, const SubresourceRange& range, uint64_t position)
    {
        if (!seenSubresources.empty())
        {
            const SeenSubresources& last = seenSubresources.back();
            if (last.bits == texture.bits && last.range.baseMip == range.baseMip && last.range.mipCount == range.mipCount &&
                last.range.baseLayer == range.baseLayer && last.range.layerCount == range.layerCount)
            {
                return;
            }
        }
        if (seenSubresources.size() == kShadowCap)
        {
            seenFull = true;
            return;
        }
        seenSubresources.push_back(SeenSubresources{ .bits = texture.bits, .range = range, .position = position });
    }

    bool SubmissionAdvice::saw(Buffer buffer, uint64_t begin, uint64_t end, uint64_t position) const
    {
        if (seenFull)
        {
            return false;
        }
        std::vector<std::pair<uint64_t, uint64_t>> ranges;
        for (const SeenBytes& seen : seenBytes)
        {
            if (seen.bits == buffer.bits && seen.position < position && seen.end > begin && seen.begin < end)
            {
                ranges.emplace_back(seen.begin, seen.end);
            }
        }
        std::ranges::sort(ranges);
        uint64_t covered = begin;
        for (const auto& [from, to] : ranges)
        {
            if (from > covered)
            {
                break;
            }
            covered = std::max(covered, to);
        }
        return covered >= end;
    }

    bool SubmissionAdvice::saw(Texture texture, uint32_t mip, uint32_t layer, uint64_t position) const
    {
        const auto inside = [](uint32_t value, uint32_t base, uint32_t count) { return value >= base && (count == kAllMips || value - base < count); };
        return !seenFull && std::ranges::any_of(seenSubresources, [&](const SeenSubresources& seen) {
            return seen.bits == texture.bits && seen.position < position && inside(mip, seen.range.baseMip, seen.range.mipCount) &&
                   inside(layer, seen.range.baseLayer, seen.range.layerCount);
        });
    }

    bool BarrierSite::before(const BarrierSite& other) const
    {
        return std::tie(call, texture, index) < std::tie(other.call, other.texture, other.index);
    }

    std::vector<std::vector<DispatchMember>> findDispatchCandidates(const TrackerLog& log)
    {
        std::vector<std::vector<DispatchMember>> found;
        if (log.work.size() < 3)
        {
            return found;
        }
        std::vector<DispatchMember> members;
        std::vector<Footprint> footprints; // The members' uses, in order.
        std::vector<size_t> ends;          // Each member's uses end here in `footprints`.
        size_t judged = 0;
        bool awaiting = false; // The last member has no barrier call after it yet, so it is not a member.
        const auto restart = [&](size_t keep) {
            // Keeps the last `keep` members.
            members.erase(members.begin(), members.end() - static_cast<std::ptrdiff_t>(keep));
            const size_t dropped = ends.size() - keep;
            const size_t from = dropped == 0 ? 0 : ends[dropped - 1];
            footprints.erase(footprints.begin(), footprints.begin() + static_cast<std::ptrdiff_t>(from));
            ends.erase(ends.begin(), ends.begin() + static_cast<std::ptrdiff_t>(dropped));
            for (size_t& end : ends)
            {
                end -= from;
            }
        };
        const auto close = [&] {
            if (awaiting)
            {
                members.pop_back();
                footprints.resize(ends.size() < 2 ? 0 : ends[ends.size() - 2]);
                ends.pop_back();
                awaiting = false;
            }
            if (members.size() >= 3)
            {
                found.push_back(members);
            }
            restart(0);
        };
        // The last member a use of [first, last) conflicts with, counted from 1, or 0.
        const auto lastConflict = [&](size_t first, size_t last) {
            size_t conflicting = 0;
            for (size_t index = first; index < last; ++index)
            {
                const Footprint use = footprintOf(std::get<UseEvent>(log.events[index]));
                size_t member = 0;
                for (size_t other = 0; other < footprints.size(); ++other)
                {
                    while (other >= ends[member])
                    {
                        ++member;
                    }
                    if (conflicts(use, footprints[other]))
                    {
                        conflicting = std::max(conflicting, member + 1);
                    }
                }
            }
            return conflicting;
        };
        uint32_t dispatches = 0;
        size_t event = 0;
        size_t work = 0;
        while (event < log.events.size() || work < log.work.size())
        {
            // The next command in recording order, with the events it logged and its work record, if it ran a draw or dispatch.
            const uint64_t command = std::min(
                event < log.events.size() ? log.commands[event] : std::numeric_limits<uint64_t>::max(),
                work < log.work.size() ? log.work[work].command : std::numeric_limits<uint64_t>::max()
            );
            const size_t first = event;
            while (event < log.events.size() && log.commands[event] == command)
            {
                ++event;
            }
            const WorkRecord* record = work < log.work.size() && log.work[work].command == command ? &log.work[work++] : nullptr;
            if (record == nullptr)
            {
                // A barrier call confirms the member before it; a second one, or any other logging command, ends the run.
                if (awaiting && separates(log, first, event))
                {
                    awaiting = false;
                }
                else
                {
                    close();
                }
                continue;
            }
            dispatches += record->dispatch ? 1 : 0;
            if (!record->dispatch || !record->declared || awaiting)
            {
                close();
                if (!record->dispatch || !record->declared)
                {
                    continue;
                }
            }
            else if (const size_t conflicting = lastConflict(first, event); conflicting > 0)
            {
                if (members.size() >= 3)
                {
                    close();
                }
                else
                {
                    restart(members.size() - conflicting);
                }
            }
            judged += event - first;
            if (judged > SubmissionAdvice::kShadowCap)
            {
                // Past the bound the list is not judged.
                return {};
            }
            members.push_back(DispatchMember{ .number = dispatches, .first = first, .last = event });
            for (size_t index = first; index < event; ++index)
            {
                footprints.push_back(footprintOf(std::get<UseEvent>(log.events[index])));
            }
            ends.push_back(footprints.size());
            awaiting = true;
        }
        close();
        return found;
    }

    std::vector<AdviceMessage> adviceMessages(const SubmissionAdvice& advice, AdviceGate& gate, QueueType queue)
    {
        std::vector<AdviceMessage> messages;
        for (size_t slot = 0; slot < advice.lists.size(); ++slot)
        {
            // A label's lists in one submission are one finding: the first list of the label carries their counts, the first
            // record and run of the first list that has one.
            if (std::ranges::any_of(advice.lists.begin(), advice.lists.begin() + static_cast<std::ptrdiff_t>(slot), [&](const ListAdvice& earlier) {
                    return earlier.label == advice.lists[slot].label;
                }))
            {
                continue;
            }
            ListAdvice list = advice.lists[slot];
            for (size_t later = slot + 1; later < advice.lists.size(); ++later)
            {
                const ListAdvice& other = advice.lists[later];
                if (other.label != list.label)
                {
                    continue;
                }
                list.barrierRecords += other.barrierRecords;
                list.redundant += other.redundant;
                if (!list.first.has_value())
                {
                    list.first = other.first;
                }
                if (list.runs.runs == 0)
                {
                    list.runs.firstDispatch = other.runs.firstDispatch;
                    list.runs.firstLength = other.runs.firstLength;
                }
                list.runs.runs += other.runs.runs;
            }
            const std::string_view unnamed =
                list.label == kUnnamed ? "; every unlabeled list shares this label, so label lists to tell their advice apart" : "";
            if (list.redundant > 0)
            {
                switch (gate.admit(AdviceRule::Barrier, list.label))
                {
                case AdviceGate::Admit::Report: {
                    std::string text = std::format(
                        "tracker advice: in the list \"{}\" on the {} queue, {} of {} barrier records order no observed hazard; the first is {} barrier {} "
                        "of barrier call {}, {}{}{}",
                        list.label,
                        queueName(queue),
                        list.redundant,
                        list.barrierRecords,
                        list.first->texture ? "texture" : "buffer",
                        list.first->index,
                        list.first->call,
                        list.first->memory,
                        unnamed,
                        kReads
                    );
                    messages.push_back(AdviceMessage{ slot, std::move(text) });
                    break;
                }
                case AdviceGate::Admit::Bound: {
                    std::string text = std::format(
                        "tracker advice: {} list labels on this device have drawn advice on barrier records that order no observed hazard; lists of other "
                        "labels draw none from this rule",
                        AdviceGate::kLabels
                    );
                    messages.push_back(AdviceMessage{ slot, std::move(text) });
                    break;
                }
                case AdviceGate::Admit::Quiet: break;
                }
            }
            if (list.runs.runs > 0)
            {
                switch (gate.admit(AdviceRule::Batch, list.label))
                {
                case AdviceGate::Admit::Report: {
                    std::string text = std::format(
                        "tracker advice: in the list \"{}\" on the {} queue, {} {} of independent dispatches {} split by barriers; the first, from "
                        "dispatch {}, "
                        "has {} dispatches and {} barrier calls between them, where one batch before the first dependent use would do{}{}",
                        list.label,
                        queueName(queue),
                        list.runs.runs,
                        list.runs.runs == 1 ? "run" : "runs",
                        list.runs.runs == 1 ? "is" : "are",
                        list.runs.firstDispatch,
                        list.runs.firstLength,
                        list.runs.firstLength - 1,
                        unnamed,
                        kReads
                    );
                    messages.push_back(AdviceMessage{ slot, std::move(text) });
                    break;
                }
                case AdviceGate::Admit::Bound: {
                    std::string text = std::format(
                        "tracker advice: {} list labels on this device have drawn advice on independent dispatches split by "
                        "barriers; lists of other labels "
                        "draw none from this rule",
                        AdviceGate::kLabels
                    );
                    messages.push_back(AdviceMessage{ slot, std::move(text) });
                    break;
                }
                case AdviceGate::Admit::Quiet: break;
                }
            }
        }
        return messages;
    }

    //==================================================================================================================
    // Barrier verdicts
    void Tracker::beginAdvice([[maybe_unused]] const TrackerLock& held, size_t lists)
    {
        ROJORHI_INTERNAL_ASSERT(held.owns_lock() && held.mutex() == &m_mutex, "a submission's advice began without the tracker's lock");
        m_advice.clear(lists);
        m_pending.clear();
    }

    std::vector<AdviceMessage> Tracker::finishAdvice(const TrackerLock& held, QueueType queue)
    {
        ROJORHI_INTERNAL_ASSERT(held.owns_lock() && held.mutex() == &m_mutex, "a submission's advice finished without the tracker's lock");
        // Every command of the submission is replayed, so every position compares alike.
        const uint64_t floor = m_positions[static_cast<size_t>(queue)] + 1;
        for (uint32_t index = 0; index < m_advice.shadows.size(); ++index)
        {
            const AdviceShadow& shadow = m_advice.shadows[index];
            if (shadow.open && !m_advice.candidates[shadow.candidate].decided && alikeReal(held, shadow, queue, floor))
            {
                settle(index, false);
            }
        }
        // What is still open would order the next submission, or a use the tracker cannot see: it stays silent.
        for (const uint32_t candidate : m_pending)
        {
            decide(candidate);
        }
        std::vector<AdviceMessage> messages = adviceMessages(m_advice, m_gate, queue);
        m_advice.clear(0);
        m_pending.clear();
        return messages;
    }

    Tracker::BarrierTouch Tracker::touchOf(const GlobalBarrier& barrier)
    {
        return BarrierTouch{ .global = true,
                             .source = Scope{ .stage = barrier.srcStage, .access = barrier.srcAccess },
                             .destination = Scope{ .stage = barrier.dstStage, .access = barrier.dstAccess } };
    }

    Tracker::BarrierTouch Tracker::touchOf(const TrackerLock& held, const BufferBarrier& barrier)
    {
        const BufferState* buffer = locate(held, barrier.buffer);
        return BarrierTouch{ .bits = barrier.buffer.bits,
                             .begin = barrier.offset,
                             .end = buffer != nullptr ? rangeEnd(barrier.offset, barrier.size, buffer->size) : barrier.offset,
                             .source = Scope{ .stage = barrier.srcStage, .access = barrier.srcAccess },
                             .destination = Scope{ .stage = barrier.dstStage, .access = barrier.dstAccess },
                             .advised = true };
    }

    Tracker::BarrierTouch Tracker::touchOf(const TrackerLock& held, const TextureBarrier& barrier)
    {
        const TextureState* texture = locate(held, barrier.texture);
        const uint32_t mips = texture != nullptr ? texture->mips : 0;
        const uint32_t layers = texture != nullptr ? texture->layers : 0;
        const bool transition = barrier.oldLayout != barrier.newLayout || barrier.oldLayout == Layout::Undefined;
        return BarrierTouch{ .texture = true,
                             .bits = barrier.texture.bits,
                             .begin = barrier.range.baseMip,
                             .end = texture != nullptr ? barrier.range.baseMip + resolvedCount(barrier.range.baseMip, barrier.range.mipCount, mips) : 0,
                             .baseLayer = barrier.range.baseLayer,
                             .layerEnd =
                                 texture != nullptr ? barrier.range.baseLayer + resolvedCount(barrier.range.baseLayer, barrier.range.layerCount, layers) : 0,
                             .source = Scope{ .stage = barrier.srcStage, .access = barrier.srcAccess },
                             .destination = Scope{ .stage = barrier.dstStage, .access = barrier.dstAccess },
                             .transition = transition,
                             .discard = barrier.oldLayout == Layout::Undefined,
                             .advised = !transition };
    }

    void Tracker::adviseOpaque(QueueType queue, uint64_t position)
    {
        m_lastOpaque[static_cast<size_t>(queue)] = position;
        for (const uint32_t candidate : m_pending)
        {
            if (!m_advice.candidates[candidate].decided)
            {
                m_advice.candidates[candidate].tainted = true;
                decide(candidate);
            }
        }
        m_pending.clear();
    }

    std::vector<uint32_t> Tracker::bufferShadows(uint64_t bits, uint64_t begin, uint64_t end)
    {
        std::vector<uint32_t> inside;
        const auto found = m_advice.buffers.find(bits);
        if (found == m_advice.buffers.end())
        {
            return inside;
        }
        std::vector<uint32_t>& indices = found->second;
        // A split appends the part above its bound, which the loop then reaches too.
        for (size_t at = 0; at < indices.size(); ++at)
        {
            const uint32_t index = indices[at];
            AdviceShadow& shadow = m_advice.shadows[index];
            if (!shadow.open || m_advice.candidates[shadow.candidate].decided || shadow.end <= begin || shadow.begin >= end)
            {
                continue;
            }
            for (const uint64_t bound : { begin, end })
            {
                AdviceShadow& part = m_advice.shadows[index];
                if (part.begin < bound && bound < part.end && m_advice.created >= SubmissionAdvice::kShadowCap)
                {
                    // A split past the cap: the candidate is not judged.
                    m_advice.candidates[part.candidate].needed = true;
                    decide(part.candidate);
                    break;
                }
                if (part.begin < bound && bound < part.end)
                {
                    ++m_advice.created;
                    AdviceShadow upper = part;
                    upper.begin = bound;
                    part.end = bound;
                    ++m_advice.candidates[part.candidate].open;
                    indices.push_back(static_cast<uint32_t>(m_advice.shadows.size()));
                    m_advice.shadows.push_back(std::move(upper));
                }
            }
            const AdviceShadow& kept = m_advice.shadows[index];
            if (!m_advice.candidates[kept.candidate].decided && kept.begin >= begin && kept.end <= end)
            {
                inside.push_back(index);
            }
        }
        return inside;
    }

    std::vector<uint32_t> Tracker::textureShadows(uint64_t bits, uint32_t subresource)
    {
        std::vector<uint32_t> inside;
        const auto found = m_advice.textures.find(bits);
        if (found == m_advice.textures.end())
        {
            return inside;
        }
        for (const uint32_t index : found->second)
        {
            const AdviceShadow& shadow = m_advice.shadows[index];
            if (shadow.open && !m_advice.candidates[shadow.candidate].decided && shadow.subresource == subresource)
            {
                inside.push_back(index);
            }
        }
        return inside;
    }

    std::vector<uint32_t> Tracker::touchedShadows(const BarrierTouch& touch, uint32_t layers)
    {
        if (touch.global)
        {
            std::vector<uint32_t> all;
            for (uint32_t index = 0; index < m_advice.shadows.size(); ++index)
            {
                const AdviceShadow& shadow = m_advice.shadows[index];
                if (shadow.open && !m_advice.candidates[shadow.candidate].decided)
                {
                    all.push_back(index);
                }
            }
            return all;
        }
        if (!touch.texture)
        {
            return bufferShadows(touch.bits, touch.begin, touch.end);
        }
        std::vector<uint32_t> touched;
        for (uint64_t mip = touch.begin; mip < touch.end; ++mip)
        {
            for (uint32_t layer = touch.baseLayer; layer < touch.layerEnd; ++layer)
            {
                const std::vector<uint32_t> found = textureShadows(touch.bits, static_cast<uint32_t>(mip) * layers + layer);
                touched.insert(touched.end(), found.begin(), found.end());
            }
        }
        return touched;
    }

    bool Tracker::passesWithout(const TrackerLock& held, const UseEvent& use, QueueType queue, uint64_t position, uint64_t since)
    {
        const Scope scope{ .stage = use.stage, .access = use.access };
        const uint64_t fenced = orderedBefore(queue)[static_cast<size_t>(queue)];
        const bool indirect = use.rule >= UseRule::Indirect0005Records;
        const auto passes = [&](const UnitHazards& unit) {
            for (size_t other = 0; other < unit.queues.size(); ++other)
            {
                const QueueHazards& state = unit.queues[other];
                if (other != static_cast<size_t>(queue) && (state.write.has_value() || !state.reads.empty()))
                {
                    return false;
                }
            }
            QueueHazards state = unit.queues[static_cast<size_t>(queue)];
            if (state.write.has_value() && state.write->position >= since)
            {
                return false;
            }
            const auto strip = [since](TrackedUse& earlier) {
                std::erase_if(earlier.reaches, [since](const Reach& reach) { return reach.position >= since; });
            };
            if (state.write.has_value())
            {
                strip(*state.write);
            }
            std::ranges::for_each(state.reads, strip);
            return checkUse(state, position, scope, fenced).kind == HazardKind::None &&
                   !(indirect && core::lastWriteOrder(state, scope, fenced) == WriteOrder::Missing);
        };
        if (use.texture.bits == 0)
        {
            const BufferState* buffer = locate(held, use.buffer);
            if (buffer == nullptr || buffer->heap.bits != 0 || buffer->sparse)
            {
                return false;
            }
            const uint64_t end = rangeEnd(use.offset, use.size, buffer->size);
            return std::ranges::all_of(buffer->segments.segments(), [&](const ByteSegment& segment) {
                return segment.end <= use.offset || segment.begin >= end || passes(segment.hazards);
            });
        }
        const TextureState* texture = locate(held, use.texture);
        if (texture == nullptr || texture->heap.bits != 0 || !texture->tileUses.empty() || texture->acquired)
        {
            return false;
        }
        const uint32_t mipEnd = use.range.baseMip + resolvedCount(use.range.baseMip, use.range.mipCount, texture->mips);
        const uint32_t layerEnd = use.range.baseLayer + resolvedCount(use.range.baseLayer, use.range.layerCount, texture->layers);
        for (uint32_t mip = use.range.baseMip; mip < mipEnd; ++mip)
        {
            for (uint32_t layer = use.range.baseLayer; layer < layerEnd; ++layer)
            {
                if (!passes(texture->hazards[mip * texture->layers + layer]))
                {
                    return false;
                }
            }
        }
        return true;
    }

    bool Tracker::alikeReal(const TrackerLock& held, const AdviceShadow& shadow, QueueType queue, uint64_t floor)
    {
        if (shadow.texture)
        {
            TextureState* texture = locate(held, Texture{ shadow.resource });
            return texture != nullptr && mergeable(texture->hazards[shadow.subresource].on(queue), shadow.state, floor);
        }
        BufferState* buffer = locate(held, Buffer{ shadow.resource });
        if (buffer == nullptr)
        {
            return false;
        }
        const std::span<ByteSegment> segments = buffer->segments.segments();
        auto segment = std::ranges::partition_point(segments, [&](const ByteSegment& each) { return each.end <= shadow.begin; });
        for (; segment != segments.end() && segment->begin < shadow.end; ++segment)
        {
            if (!mergeable(segment->hazards.on(queue), shadow.state, floor))
            {
                return false;
            }
        }
        return true;
    }

    void Tracker::settle(uint32_t index, bool displaced)
    {
        AdviceShadow& shadow = m_advice.shadows[index];
        AdviceCandidate& candidate = m_advice.candidates[shadow.candidate];
        shadow.open = false;
        --candidate.open;
        candidate.displaced = candidate.displaced || displaced;
        if (candidate.open == 0 || candidate.displaced)
        {
            decide(shadow.candidate);
        }
    }

    void Tracker::decide(uint32_t index)
    {
        AdviceCandidate& candidate = m_advice.candidates[index];
        if (candidate.decided)
        {
            return;
        }
        candidate.decided = true;
        --m_advice.undecided;
        if (candidate.open != 0 || candidate.needed || candidate.displaced || candidate.tainted)
        {
            return;
        }
        ListAdvice& list = m_advice.lists[candidate.slot];
        ++list.redundant;
        if (!list.first.has_value() || candidate.site.before(*list.first))
        {
            list.first = std::move(candidate.site);
        }
    }

    void Tracker::adviseUse(const TrackerLock& held, const UseEvent& use, QueueType queue, uint64_t position)
    {
        if (m_advice.undecided == 0)
        {
            return;
        }
        const Scope scope{ .stage = use.stage, .access = use.access };
        const uint64_t fenced = orderedBefore(queue)[static_cast<size_t>(queue)];
        const bool indirect = use.rule >= UseRule::Indirect0005Records;
        const auto judge = [&](uint32_t index) {
            if (alikeReal(held, m_advice.shadows[index], queue, position))
            {
                settle(index, false);
                return;
            }
            AdviceShadow& shadow = m_advice.shadows[index];
            // The real state passed both checks, or replay ends the process before advice is emitted.
            const bool fails = checkUse(shadow.state, position, scope, fenced).kind != HazardKind::None ||
                               (indirect && core::lastWriteOrder(shadow.state, scope, fenced) == WriteOrder::Missing);
            if (fails)
            {
                m_advice.candidates[shadow.candidate].needed = true;
                decide(shadow.candidate);
                return;
            }
            recordUse(shadow.state, position, scope, fenced);
        };
        if (use.texture.bits == 0)
        {
            const BufferState* buffer = locate(held, use.buffer);
            if (buffer != nullptr)
            {
                for (const uint32_t index : bufferShadows(use.buffer.bits, use.offset, rangeEnd(use.offset, use.size, buffer->size)))
                {
                    judge(index);
                }
            }
            return;
        }
        const TextureState* texture = locate(held, use.texture);
        if (texture == nullptr || !m_advice.textures.contains(use.texture.bits))
        {
            return;
        }
        const uint32_t mipEnd = use.range.baseMip + resolvedCount(use.range.baseMip, use.range.mipCount, texture->mips);
        const uint32_t layerEnd = use.range.baseLayer + resolvedCount(use.range.baseLayer, use.range.layerCount, texture->layers);
        for (uint32_t mip = use.range.baseMip; mip < mipEnd; ++mip)
        {
            for (uint32_t layer = use.range.baseLayer; layer < layerEnd; ++layer)
            {
                for (const uint32_t index : textureShadows(use.texture.bits, mip * texture->layers + layer))
                {
                    judge(index);
                }
            }
        }
    }

    std::optional<std::vector<AdviceShadow>> Tracker::adviseBefore(const TrackerLock& held, const BarrierTouch& touch, QueueType queue, uint64_t position)
    {
        const TextureState* texture = touch.texture ? locate(held, Texture{ touch.bits }) : nullptr;
        const uint32_t layers = texture != nullptr ? texture->layers : 0;
        const uint64_t fenced = orderedBefore(queue)[static_cast<size_t>(queue)];
        if (m_advice.undecided > 0)
        {
            for (const uint32_t index : touchedShadows(touch, layers))
            {
                if (m_advice.candidates[m_advice.shadows[index].candidate].decided)
                {
                    continue;
                }
                if (alikeReal(held, m_advice.shadows[index], queue, position))
                {
                    settle(index, false);
                    continue;
                }
                AdviceShadow& shadow = m_advice.shadows[index];
                if (!touch.transition)
                {
                    recordBarrier(shadow.state, position, touch.source, touch.destination);
                }
                else if (checkTransition(shadow.state, position, touch.source, touch.discard, fenced).kind != HazardKind::None)
                {
                    m_advice.candidates[shadow.candidate].needed = true;
                    decide(shadow.candidate);
                }
                else
                {
                    recordTransition(shadow.state, position, touch.destination);
                }
            }
        }
        if (!touch.advised || m_advice.created >= SubmissionAdvice::kShadowCap)
        {
            return std::nullopt;
        }
        // Silent where the tracker cannot judge: a resource it does not follow, a placed or sparse one, whose state other
        // resources' uses and mapping changes also move, memory another queue used, and past the cap. Memory no earlier event
        // of this submission named is silent too: the record then orders work of another submission, which may vary from one
        // frame to the next, as a warm-up frame's does. Work that declared no access since any unit's last observed write may
        // have written that unit, and a later read replaces no write, so the oldest of those writes, 0 where a unit has none, is
        // the one opaque work is compared with.
        std::vector<AdviceShadow> own;
        uint64_t oldestWrite = std::numeric_limits<uint64_t>::max();
        const auto unjudged = [&](const UnitHazards& unit) {
            for (size_t other = 0; other < unit.queues.size(); ++other)
            {
                const QueueHazards& state = unit.queues[other];
                if (other != static_cast<size_t>(queue) && (state.write.has_value() || !state.reads.empty()))
                {
                    return true;
                }
            }
            const QueueHazards& state = unit.queues[static_cast<size_t>(queue)];
            oldestWrite = std::min(oldestWrite, state.write.has_value() ? state.write->position : 0);
            // Past the cap the record is not judged, so its units are not all copied first.
            return m_advice.created + own.size() >= SubmissionAdvice::kShadowCap;
        };
        if (touch.texture)
        {
            if (texture == nullptr || texture->heap.bits != 0 || !texture->tileUses.empty() || texture->acquired)
            {
                return std::nullopt;
            }
            for (uint64_t mip = touch.begin; mip < touch.end; ++mip)
            {
                for (uint32_t layer = touch.baseLayer; layer < touch.layerEnd; ++layer)
                {
                    const uint32_t subresource = static_cast<uint32_t>(mip) * layers + layer;
                    if (!m_advice.saw(Texture{ touch.bits }, static_cast<uint32_t>(mip), layer, position) || unjudged(texture->hazards[subresource]))
                    {
                        return std::nullopt;
                    }
                    const QueueHazards& state = texture->hazards[subresource].queues[static_cast<size_t>(queue)];
                    own.push_back(AdviceShadow{ .texture = true, .resource = touch.bits, .subresource = subresource, .state = state });
                }
            }
        }
        else
        {
            BufferState* buffer = locate(held, Buffer{ touch.bits });
            if (buffer == nullptr || buffer->heap.bits != 0 || buffer->sparse || touch.begin >= touch.end ||
                !m_advice.saw(Buffer{ touch.bits }, touch.begin, touch.end, position))
            {
                return std::nullopt;
            }
            for (const ByteSegment& segment : buffer->segments.segments())
            {
                if (segment.end <= touch.begin || segment.begin >= touch.end)
                {
                    continue;
                }
                if (unjudged(segment.hazards))
                {
                    return std::nullopt;
                }
                const uint64_t begin = std::max(segment.begin, touch.begin);
                const uint64_t end = std::min(segment.end, touch.end);
                const QueueHazards& state = segment.hazards.queues[static_cast<size_t>(queue)];
                own.push_back(AdviceShadow{ .resource = touch.bits, .begin = begin, .end = end, .state = state });
            }
        }
        const std::optional<uint64_t> opaque = m_lastOpaque[static_cast<size_t>(queue)];
        if (opaque.has_value() && *opaque >= oldestWrite)
        {
            return std::nullopt;
        }
        return own;
    }

    void Tracker::adviseAfter(
        const TrackerLock& held,
        const BarrierTouch& touch,
        QueueType queue,
        uint64_t position,
        std::optional<std::vector<AdviceShadow>> own,
        BarrierSite site,
        size_t slot
    )
    {
        // The records of one barrier call share its position, and none orders another. A record of rule 1's kind that leaves a
        // shadow alike the real state below the next position displaces the candidate, which then stays silent whatever the
        // call's later records do. Any other record compares this call's reaches apart from earlier ones, since a later record of
        // the call may chain from an earlier call's reach and never from this call's: a global record repeating a candidate
        // does not settle it until a later use or the submission's end.
        const uint64_t floor = touch.advised ? position + 1 : position;
        if (m_advice.undecided > 0)
        {
            const TextureState* texture = touch.texture ? locate(held, Texture{ touch.bits }) : nullptr;
            for (const uint32_t index : touchedShadows(touch, texture != nullptr ? texture->layers : 0))
            {
                if (!m_advice.candidates[m_advice.shadows[index].candidate].decided && alikeReal(held, m_advice.shadows[index], queue, floor))
                {
                    settle(index, touch.advised);
                }
            }
        }
        if (!own.has_value())
        {
            return;
        }
        const uint32_t candidate = static_cast<uint32_t>(m_advice.candidates.size());
        const uint32_t open = static_cast<uint32_t>(own->size());
        m_advice.candidates.push_back(AdviceCandidate{ .slot = static_cast<uint32_t>(slot), .site = std::move(site), .open = open });
        m_pending.push_back(candidate);
        ++m_advice.undecided;
        m_advice.created += own->size();
        const uint32_t first = static_cast<uint32_t>(m_advice.shadows.size());
        for (AdviceShadow& shadow : *own)
        {
            shadow.candidate = candidate;
            const uint32_t index = static_cast<uint32_t>(m_advice.shadows.size());
            (shadow.texture ? m_advice.textures : m_advice.buffers)[shadow.resource].push_back(index);
            m_advice.shadows.push_back(std::move(shadow));
        }
        if (own->empty())
        {
            // A record over no memory orders nothing.
            decide(candidate);
            return;
        }
        // A record that changed nothing is settled at once.
        for (uint32_t index = first; index < m_advice.shadows.size() && !m_advice.candidates[candidate].decided; ++index)
        {
            if (m_advice.shadows[index].open && alikeReal(held, m_advice.shadows[index], queue, floor))
            {
                settle(index, false);
            }
        }
    }
} // namespace rojoRHI::core
#endif
