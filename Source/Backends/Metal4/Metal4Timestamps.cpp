//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Timestamps.cpp
/// @brief Implements a Metal 4 device's counter heaps and a list's timestamp writes, and the scope entries: debug groups and timestamps.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Recording.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "Metal4Device.h"

#include <Foundation/Foundation.hpp>
#include <Metal/Metal.hpp>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace rojoRHI::metal4 {
    namespace {
        constexpr uint32_t kSlotEntries = Timestamps::kSlotHeaps * Timestamps::kHeapEntries;

        uint32_t slotOf(const core::CommandListCore& list)
        {
            return static_cast<uint32_t>(list.frame % list.device->framesInFlight());
        }

        // The retire hooks' context, fixed from the device's creation to its destruction.
        DeviceImpl& deviceOf(const core::CommandListCore& list)
        {
            return *static_cast<DeviceImpl*>(list.device->retireHooks().context);
        }

        // A heap entry, as neither `core::kNoTimestamp` nor `kScopeInPass` is.
        bool isEntry(uint32_t index)
        {
            return index < kSlotEntries;
        }

        // Marks the begin entry written; `core::kNoTimestamp` when the pass owes none.
        uint32_t takePassBegin(CommandListImpl& list)
        {
            const uint32_t index = list.draw.passBegin;
            list.draw.passBegin = core::kNoTimestamp;
            return index;
        }
    } // namespace

    void Timestamps::create(MTL::Device* device)
    {
        m_device = device;
        m_frequency = device->queryTimestampFrequency();
    }

    uint32_t Timestamps::claim(uint32_t slot, core::DeviceCounts& counts)
    {
        Slot& state = m_slots[slot];
        // The relaxed add is the whole claim: each pair is one claim's alone, and the heap it lands in is published below.
        const uint32_t index = state.cursor.fetch_add(2, std::memory_order_relaxed);
        if (index >= kSlotEntries)
        {
            return core::kNoTimestamp;
        }
        const uint32_t number = index / kHeapEntries;
        if (state.heaps[number].load(std::memory_order_acquire) == nullptr && !createHeap(slot, number, counts))
        {
            return core::kNoTimestamp;
        }
        return index;
    }

    bool Timestamps::createHeap(uint32_t slot, uint32_t number, core::DeviceCounts& counts)
    {
        Slot& state = m_slots[slot];
        if (state.refused[number].load(std::memory_order_relaxed))
        {
            return false;
        }
        // The label and an error are autoreleased; a heap is created once per slot and number, so the pool is not per scope.
        const AutoreleasePool pool;
        MTL4::CounterHeapDescriptor* descriptor = MTL4::CounterHeapDescriptor::alloc()->init();
        descriptor->setType(MTL4::CounterHeapTypeTimestamp);
        descriptor->setCount(kHeapEntries);
        NS::Error* error = nullptr;
        MTL4::CounterHeap* created = m_device->newCounterHeap(descriptor, &error);
        descriptor->release();
        if (created == nullptr)
        {
            // Another claim may have published the heap while Metal refused this one; its pairs are timed in that heap.
            if (state.heaps[number].load(std::memory_order_acquire) != nullptr)
            {
                return true;
            }
            // Metal limits the counter heaps per process or on the system. The refusal holds until the slot's reuse, so a
            // frame asks Metal at most once per heap; the scopes that need this heap go untimed.
            state.refused[number].store(true, std::memory_order_relaxed);
            // Recording takes no lock outside a page claim and the message sink does, so only the device's first
            // refusal is noted here and `reportRefusal`, called by `Device::beginFrame`, warns.
            uint32_t none = kNone;
            if (m_refusal.compare_exchange_strong(none, kRecording, std::memory_order_relaxed))
            {
                m_refusalSlot = slot;
                m_refusalNumber = number;
                m_refusalError = describe(error);
                m_refusal.store(kRecorded, std::memory_order_release);
            }
            return false;
        }
        created->setLabel(makeString(std::format("rojorhi.timestamps.{}.{}", slot, number)));
        MTL4::CounterHeap* expected = nullptr;
        if (!state.heaps[number].compare_exchange_strong(expected, created, std::memory_order_acq_rel, std::memory_order_acquire))
        {
            // Another claim published its heap first; that one is kept.
            created->release();
            return true;
        }
        core::DeviceCounts::add(counts.nativeCreateCalls);
        return true;
    }

    void Timestamps::reportRefusal()
    {
        if (m_refusal.load(std::memory_order_acquire) != kRecorded)
        {
            return;
        }
        uint32_t recorded = kRecorded;
        if (m_refusal.compare_exchange_strong(recorded, kReported, std::memory_order_acquire))
        {
            ROJORHI_LOG_WARN("Metal refused timestamp heap {} of frame slot {}, so scopes go untimed: {}", m_refusalNumber, m_refusalSlot, m_refusalError);
        }
    }

    uint32_t Timestamps::used(const Slot& slot) const
    {
        return std::min(slot.cursor.load(std::memory_order_relaxed), kSlotEntries);
    }

    std::optional<uint64_t> Timestamps::tick(const Slot& slot, uint32_t index) const
    {
        const NS::Data* data = slot.resolved[index / kHeapEntries];
        const uint32_t entry = index % kHeapEntries;
        if (data == nullptr || (entry + 1) * sizeof(MTL4::TimestampHeapEntry) > data->length())
        {
            return std::nullopt;
        }
        const uint64_t value = static_cast<const MTL4::TimestampHeapEntry*>(data->bytes())[entry].timestamp;
        // Metal resolves an entry no timestamp wrote, in a new heap or after an invalidation, to zero; the error value is
        // what Metal documents for one, and is taken as unwritten too.
        if (value == 0 || value == MTL::CounterErrorValue)
        {
            return std::nullopt;
        }
        return value;
    }

    std::optional<core::ScopeTicks> Timestamps::ticks(const Slot& slot, uint32_t index) const
    {
        const std::optional<uint64_t> begin = tick(slot, index);
        const std::optional<uint64_t> end = tick(slot, index + 1);
        if (!begin || !end || *end < *begin)
        {
            return std::nullopt;
        }
        return core::ScopeTicks{ .begin = *begin, .end = *end };
    }

    void Timestamps::resolve(uint32_t slot, std::span<const core::ScopeRecord> records, std::span<ScopeTiming> report, core::DeviceCounts& counts)
    {
        Slot& state = m_slots[slot];
        const AutoreleasePool pool;
        if (!state.resolvedFrame)
        {
            // The frame wait proved every entry claimed for the retiring frame written, and nothing claims in this slot until
            // its reuse, so the cursor holds still.
            const uint32_t entries = used(state);
            for (uint32_t number = 0; number * kHeapEntries < entries; ++number)
            {
                MTL4::CounterHeap* heap = state.heaps[number].load(std::memory_order_acquire);
                if (heap == nullptr)
                {
                    continue;
                }
                const uint32_t count = std::min(entries - number * kHeapEntries, kHeapEntries);
                NS::Data* data = heap->resolveCounterRange(NS::Range::Make(0, count));
                core::DeviceCounts::add(counts.nativeHostCalls);
                state.resolved[number] = data != nullptr ? data->retain() : nullptr;
            }
            state.resolvedFrame = true;
            state.frame = report.empty() ? 0 : report.front().frame;
        }
        if (report.empty())
        {
            return;
        }
        core::ScopeClock& clock = m_clocks[static_cast<size_t>(report.front().queue)];
        // The queue's base is fixed at the first frame that reports a time, one tick before the earliest begin written so far,
        // a pair whose end went unwritten included.
        if (!clock.fixed() && m_frequency != 0)
        {
            for (const core::ScopeRecord& record : records)
            {
                if (isEntry(record.timestamp))
                {
                    if (const std::optional<uint64_t> begin = tick(state, record.timestamp))
                    {
                        clock.observe(*begin);
                    }
                }
            }
        }
        for (size_t i = 0; i < records.size(); ++i)
        {
            if (records[i].timestamp == kScopeInPass)
            {
                // Timed by its pass alone: no capacity or refusal lost its time, so it is not counted as untimed.
                report[i].gpuMilliseconds = 0.0;
                report[i].gpuBeginMilliseconds = 0.0;
                continue;
            }
            if (records[i].timestamp == core::kNoTimestamp)
            {
                ++state.untimed;
                continue;
            }
            // A device that reports no timestamp frequency converts no tick to a time: every pair reports zero, and none is
            // counted as unwritten, since the GPU may have written it.
            const std::optional<core::ScopeTicks> pair = m_frequency != 0 ? ticks(state, records[i].timestamp) : std::nullopt;
            if (!pair)
            {
                report[i].gpuMilliseconds = 0.0;
                report[i].gpuBeginMilliseconds = 0.0;
                state.unwritten += m_frequency != 0 ? 1 : 0;
                continue;
            }
            clock.convert(*pair, static_cast<double>(m_frequency), report[i]);
        }
        clock.warnOutOfOrder(report.front().frame, report.front().queue);
    }

    void Timestamps::reuse(uint32_t slot, core::DeviceCounts& counts)
    {
        Slot& state = m_slots[slot];
        const AutoreleasePool pool;
        const uint32_t entries = used(state);
        // An invalidated entry reads as unwritten until a timestamp overwrites it, so an entry the next frame leaves
        // unwritten is never read as a time.
        for (uint32_t number = 0; number * kHeapEntries < entries; ++number)
        {
            MTL4::CounterHeap* heap = state.heaps[number].load(std::memory_order_acquire);
            if (heap != nullptr)
            {
                heap->invalidateCounterRange(NS::Range::Make(0, std::min(entries - number * kHeapEntries, kHeapEntries)));
                core::DeviceCounts::add(counts.nativeHostCalls);
            }
        }
        for (NS::Data*& data : state.resolved)
        {
            if (data != nullptr)
            {
                data->release();
                data = nullptr;
            }
        }
        // A claimed pair the GPU never wrote is named apart from an untimed scope: it reports zero like one, but no capacity or
        // refusal explains it.
        const std::string unwritten = state.unwritten > 0 ? std::format("{} claimed timestamp pair(s) were never written", state.unwritten) : std::string();
        if (state.untimed > 0)
        {
            // Scopes go untimed past the slot's capacity and for a heap Metal refused; a scope inside a pass is no such scope.
            bool refusedUsed = false;
            for (uint32_t number = 0; number * kHeapEntries < entries; ++number)
            {
                refusedUsed = refusedUsed || state.refused[number].load(std::memory_order_relaxed);
            }
            const bool beyondCapacity = state.cursor.load(std::memory_order_relaxed) > kSlotEntries;
            ROJORHI_LOG_WARN(
                "frame {}: {} scope(s) report no GPU time{}{}{}",
                state.frame,
                state.untimed,
                beyondCapacity ? std::format("; the frame claimed more than the {} timestamp pairs of a frame slot", kSlotEntries / 2) : std::string(),
                refusedUsed ? "; Metal refused a counter heap the frame needed" : "",
                unwritten.empty() ? std::string() : "; " + unwritten
            );
        }
        else if (state.unwritten > 0)
        {
            ROJORHI_LOG_WARN("frame {}: {}", state.frame, unwritten);
        }
        state.cursor.store(0, std::memory_order_relaxed);
        // Another process may have released heaps by the next frame, so a refused heap is asked for again.
        for (std::atomic<bool>& refused : state.refused)
        {
            refused.store(false, std::memory_order_relaxed);
        }
        state.resolvedFrame = false;
        state.untimed = 0;
        state.unwritten = 0;
    }

    void Timestamps::release()
    {
        for (Slot& state : m_slots)
        {
            for (NS::Data*& data : state.resolved)
            {
                if (data != nullptr)
                {
                    data->release();
                    data = nullptr;
                }
            }
            for (std::atomic<MTL4::CounterHeap*>& heap : state.heaps)
            {
                if (MTL4::CounterHeap* owned = heap.exchange(nullptr, std::memory_order_acq_rel); owned != nullptr)
                {
                    owned->release();
                }
            }
        }
    }

    void scopeTimes(void* context, uint32_t slot, std::span<const core::ScopeRecord> records, std::span<ScopeTiming> report)
    {
        DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
        impl.timestamps.resolve(slot, records, report, impl.core.counts());
    }

    uint32_t claimPair(CommandListImpl& list)
    {
        DeviceImpl& device = deviceOf(list.core);
        // A device created without scope timings claims nothing, so it creates no heap, writes no timestamp and resolves
        // nothing; the record keeps `core::kNoTimestamp`.
        const uint32_t pair = device.core.timesScopes() ? device.timestamps.claim(slotOf(list.core), device.core.counts()) : core::kNoTimestamp;
        list.core.scopeLog.back().timestamp = pair;
        list.state.scopeTimestamps.push_back(pair);
        return pair;
    }

    void noteScopeInPass(CommandListImpl& list)
    {
        // A device that times no scope keeps `core::kNoTimestamp` in every record, as `claimPair` does.
        const uint32_t index = deviceOf(list.core).core.timesScopes() ? kScopeInPass : core::kNoTimestamp;
        list.core.scopeLog.back().timestamp = index;
        list.state.scopeTimestamps.push_back(index);
    }

    uint32_t popPairEnd(CommandListImpl& list)
    {
        const uint32_t pair = list.state.scopeTimestamps.back();
        list.state.scopeTimestamps.pop_back();
        return isEntry(pair) ? pair + 1 : core::kNoTimestamp;
    }

    void writeBetweenEncoders(CommandListImpl& list, uint32_t index)
    {
        if (index == core::kNoTimestamp)
        {
            return;
        }
        const Timestamps& timestamps = deviceOf(list.core).timestamps;
        const CommandPool pool(list.state.commandPools);
        list.state.commandBuffer->writeTimestampIntoHeap(timestamps.heapFor(slotOf(list.core), index), index % Timestamps::kHeapEntries);
        core::noteNativeCall(list.core);
    }

    void writeInPass(CommandListImpl& list, MTL4::RenderCommandEncoder* encoder, uint32_t index)
    {
        if (index == core::kNoTimestamp)
        {
            return;
        }
        const Timestamps& timestamps = deviceOf(list.core).timestamps;
        // Metal may never write a timestamp after the fragment stage of an encoder that draws nothing, so when the encoder
        // holds no draw the write follows its vertex stage, as the pass's begin does, and lands at the encoder's start.
        const MTL::RenderStages stage = list.encoders.holdsWork() ? MTL::RenderStageFragment : MTL::RenderStageVertex;
        // Unlike the command buffer's write, an encoder's autoreleases nothing, with or without the validation layer, so it
        // opens no pool.
        encoder->writeTimestamp(kEncoderGranularity, stage, timestamps.heapFor(slotOf(list.core), index), index % Timestamps::kHeapEntries);
        core::noteNativeCall(list.core);
    }

    void writePassBegin(CommandListImpl& list, MTL4::RenderCommandEncoder* encoder)
    {
        const uint32_t index = takePassBegin(list);
        if (index == core::kNoTimestamp)
        {
            return;
        }
        const Timestamps& timestamps = deviceOf(list.core).timestamps;
        encoder->writeTimestamp(kEncoderGranularity, MTL::RenderStageVertex, timestamps.heapFor(slotOf(list.core), index), index % Timestamps::kHeapEntries);
        core::noteNativeCall(list.core);
    }
} // namespace rojoRHI::metal4

namespace rojoRHI {
    void CommandList::beginScope(std::string_view label) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::beginScope(list.core, label);
        metal4::ListState& state = list.state;
        if (list.draw.passOpen)
        {
            // A scope inside a pass is not timed: the pass keeps its pair. Without a debug marker it opens no encoder, flushes
            // no queued counted draw and sends Metal nothing.
            metal4::noteScopeInPass(list);
            if (!state.markers)
            {
                return;
            }
            // The group goes on the render encoder, which opens now if it has not, under the enclosing label.
            MTL4::RenderCommandEncoder* encoder = metal4::ensureRender(list);
            NS::String* string = state.makeGroupLabel(list.core.scopeLog.back().label, "rojorhi.scope.unnamed");
            {
                const metal4::AutoreleasePool pool;
                encoder->pushDebugGroup(string);
            }
            core::noteNativeCall(list.core);
            state.scopeLabels.push_back(string);
            return;
        }
        const uint32_t pair = metal4::claimPair(list);
        // A scope with no debug marker and no timestamp sends Metal nothing, and leaves the open encoder open.
        if (!state.markers && pair == core::kNoTimestamp)
        {
            return;
        }
        // The debug group and the timestamp go on the command buffer, which takes them only between encoders.
        list.encoders.close(list.core);
        if (state.markers)
        {
            // The string stays on the label stack for the encoders the scope encloses.
            NS::String* string = state.makeGroupLabel(list.core.scopeLog.back().label, "rojorhi.scope.unnamed");
            {
                const metal4::AutoreleasePool pool;
                state.commandBuffer->pushDebugGroup(string);
            }
            core::noteNativeCall(list.core);
            state.scopeLabels.push_back(string);
        }
        metal4::writeBetweenEncoders(list, pair);
    }

    void CommandList::endScope() noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::endScope(list.core);
        metal4::ListState& state = list.state;
        const uint32_t end = metal4::popPairEnd(list);
        // A scope ends on the side of the pass boundary it began on (VU-rojo-cmd-0033).
        if (list.draw.passOpen)
        {
            if (!state.markers)
            {
                return;
            }
            metal4::ensureRender(list)->popDebugGroup();
            core::noteNativeCall(list.core);
            state.scopeLabels.back()->release();
            state.scopeLabels.pop_back();
            return;
        }
        if (!state.markers && end == core::kNoTimestamp)
        {
            return;
        }
        list.encoders.close(list.core);
        metal4::writeBetweenEncoders(list, end);
        if (state.markers)
        {
            state.commandBuffer->popDebugGroup();
            core::noteNativeCall(list.core);
            state.scopeLabels.back()->release();
            state.scopeLabels.pop_back();
        }
    }
} // namespace rojoRHI
