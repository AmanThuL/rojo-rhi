//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Timestamps.cpp
/// @brief Implements D3D12 timestamp queries and the scope durations read back at the frame wait, and the scope entries with PIX events and their timestamps.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Recording.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "D3D12Common.h"
#include "D3D12Device.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>

namespace rojoRHI::d3d12 {
    namespace {
        constexpr std::array<std::string_view, 3> kTypeNames = { "graphics", "compute", "copy" };

        // Every Graphics and Compute list, and a Copy list when the device reports copy-queue timestamps.
        bool writesTimestamps(const DeviceImpl& impl, QueueType type)
        {
            return type != QueueType::Copy || impl.features.copyQueueTimestamps;
        }

        ListTimestamps::Heap createHeap(DeviceImpl& impl, const ListState& state, size_t number)
        {
            const std::string name =
                std::format("rojorhi.list.{}.{}.{}.timestamps.{}", state.frameSlot, kTypeNames[static_cast<size_t>(state.type)], state.ordinal, number);
            ListTimestamps::Heap heap;
            D3D12_QUERY_HEAP_DESC queries = {};
            queries.Type = state.type == QueueType::Copy ? D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP : D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
            queries.Count = state.timestamps.heapQueries();
            queries.NodeMask = 0;
            requireSucceeded(
                impl, impl.device()->CreateQueryHeap(&queries, IID_PPV_ARGS(heap.queries.put())), std::format("ID3D12Device::CreateQueryHeap for {}", name)
            );
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            setName(heap.queries.get(), name);
            D3D12_HEAP_PROPERTIES properties = {};
            properties.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC1 desc = {};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            desc.Width = uint64_t{ state.timestamps.heapQueries() } * sizeof(uint64_t);
            desc.Height = 1;
            desc.DepthOrArraySize = 1;
            desc.MipLevels = 1;
            desc.Format = DXGI_FORMAT_UNKNOWN;
            desc.SampleDesc.Count = 1;
            desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            const std::string readback = name + ".readback";
            requireSucceeded(
                impl,
                impl.device()->CreateCommittedResource3(
                    &properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(heap.readback.put())
                ),
                std::format("ID3D12Device10::CreateCommittedResource3 of {}", readback)
            );
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            core::DeviceCounts::add(impl.core.counts().gpuAllocations);
            setName(heap.readback.get(), readback);
            // The buffer stays mapped: the CPU reads it only at the frame wait, after the GPU's resolve into it completed.
            void* mapped = nullptr;
            requireSucceeded(impl, heap.readback->Map(0, nullptr, &mapped), std::format("ID3D12Resource::Map of {}", readback));
            core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
            heap.mapped = static_cast<const uint64_t*>(mapped);
            return heap;
        }
    } // namespace

    Result<void> Timestamps::create(DeviceImpl& impl)
    {
        for (size_t i = 0; i < m_frequency.size(); ++i)
        {
            if (!writesTimestamps(impl, static_cast<QueueType>(i)))
            {
                continue;
            }
            UINT64 ticks = 0;
            if (const HRESULT read = impl.queues[i].native->GetTimestampFrequency(&ticks); FAILED(read))
            {
                return std::unexpected(failure(impl, read, std::format("ID3D12CommandQueue::GetTimestampFrequency on the {} queue", kTypeNames[i])));
            }
            m_frequency[i] = static_cast<double>(ticks);
        }
        return {};
    }

    void Timestamps::release()
    {
    }

    double Timestamps::frequency(QueueType type) const
    {
        return m_frequency[static_cast<size_t>(type)];
    }

    void Timestamps::resolve(DeviceImpl& impl, uint32_t slot, std::span<const core::ScopeRecord> records, std::span<ScopeTiming> report)
    {
        const QueueType queue = report.front().queue;
        const double ticksPerSecond = m_frequency[static_cast<size_t>(queue)];
        core::ScopeClock& clock = m_clocks[static_cast<size_t>(queue)];
        // A queue's records come list by list, so the pool, whose lookup takes its mutex, is asked once per list.
        const ListTimestamps* timestamps = nullptr;
        uint32_t ordinal = core::kNoTimestamp;
        const auto listOf = [&](uint32_t timestamp) -> const ListTimestamps& {
            if ((timestamp >> 16) != ordinal)
            {
                ordinal = timestamp >> 16;
                timestamps = &impl.lists.at(slot, queue, ordinal).state.timestamps;
            }
            return *timestamps;
        };
        // The queue's base is fixed at the first frame that reports a time, one tick before the earliest begin read so far,
        // a pair whose end precedes it included.
        if (!clock.fixed() && ticksPerSecond != 0.0)
        {
            for (const core::ScopeRecord& record : records)
            {
                if (record.timestamp != core::kNoTimestamp)
                {
                    if (const std::optional<uint64_t> begin = listOf(record.timestamp).begin(record.timestamp & 0xFFFF))
                    {
                        clock.observe(*begin);
                    }
                }
            }
        }
        uint64_t untimed = 0;
        for (size_t i = 0; i < records.size(); ++i)
        {
            const uint32_t timestamp = records[i].timestamp;
            if (timestamp == core::kNoTimestamp)
            {
                ++untimed;
                continue;
            }
            if (ticksPerSecond == 0.0)
            {
                continue;
            }
            // A pair the clock gives no time reports zero in both fields.
            if (const std::optional<core::ScopeTicks> pair = listOf(timestamp).ticks(timestamp & 0xFFFF))
            {
                clock.convert(*pair, ticksPerSecond, report[i]);
            }
        }
        const uint64_t frame = report.front().frame;
        clock.warnOutOfOrder(frame, queue);
        if (untimed == 0 || frame == m_warnedFrame)
        {
            return;
        }
        m_warnedFrame = frame;
        ROJORHI_LOG_WARN(
            "frame {}: {} scope(s) on the {} queue report no GPU time; {}",
            frame,
            untimed,
            kTypeNames[static_cast<size_t>(queue)],
            writesTimestamps(impl, queue) ? std::format(
                                                "a list claimed more than its {} timestamp queries or its pool held more than {} lists",
                                                ListTimestamps::kMaxQueries,
                                                ListTimestamps::kMaxOrdinal + 1
                                            )
                                          : std::string("the device writes no timestamps on its copy queue")
        );
    }

    uint32_t ListTimestamps::claimPair(CommandListImpl& list)
    {
        const ListState& state = list.state;
        if (gate == Gate::Unknown) [[unlikely]]
        {
            // A device created without scope timings claims nothing, so its lists make no query heap or readback buffer and
            // resolve nothing at `end`.
            DeviceImpl& device = deviceOf(list);
            const bool times = device.core.timesScopes() && state.ordinal <= kMaxOrdinal && writesTimestamps(device, state.type);
            gate = times ? Gate::Open : Gate::Closed;
            if (times && previous > heapQueries())
            {
                // The last recording resolved one heap per `heapQueries()` queries, each a native call at `end` that the
                // driver may make costly. Its ticks were read at the frame wait before this slot's reuse and the GPU is
                // done with its heaps, so they go, and the first pair below makes one heap that holds every query that
                // recording claimed; a recording that repeats it resolves once. A list never shrinks its heaps.
                core::DeviceCounts::add(device.core.counts().nativeCreateCalls, 2 * heaps.size());
                heaps.clear();
                heapShift = static_cast<uint32_t>(std::countr_zero(std::bit_ceil(previous)));
            }
        }
        if (gate == Gate::Closed || next + 2 > kMaxQueries)
        {
            return core::kNoTimestamp;
        }
        const uint32_t pair = next;
        if ((pair >> heapShift) == heaps.size())
        {
            // The heap is the list's own, so its creation takes no lock.
            heaps.push_back(createHeap(deviceOf(list), state, heaps.size()));
        }
        next += 2;
        return pair;
    }

    void ListTimestamps::reset()
    {
        previous = next;
        next = 0;
        // A closed gate was decided by what does not change for the list, so it is not decided again.
        if (gate != Gate::Closed)
        {
            gate = Gate::Unknown;
        }
        open.clear();
    }

    std::optional<uint64_t> ListTimestamps::begin(uint32_t pair) const
    {
        const size_t number = pair >> heapShift;
        if (number >= heaps.size())
        {
            return std::nullopt;
        }
        return heaps[number].mapped[indexOf(pair)];
    }

    std::optional<core::ScopeTicks> ListTimestamps::ticks(uint32_t pair) const
    {
        const size_t number = pair >> heapShift;
        if (number >= heaps.size())
        {
            return std::nullopt;
        }
        // READBACK memory is coherent for CPU reads once the frame fence shows the resolve complete.
        const uint64_t* ticks = heaps[number].mapped + indexOf(pair);
        const uint64_t begin = ticks[0];
        const uint64_t end = ticks[1];
        if (end < begin)
        {
            return std::nullopt;
        }
        return core::ScopeTicks{ .begin = begin, .end = end };
    }

    void resolveTimestamps(CommandListImpl& list)
    {
        const ListTimestamps& timestamps = list.state.timestamps;
        const uint32_t heapQueries = timestamps.heapQueries();
        // Pairs fill the heaps in order, so every heap below the last claimed query was used, the last one up to it.
        for (uint32_t first = 0; first < timestamps.next; first += heapQueries)
        {
            const ListTimestamps::Heap& heap = timestamps.heapOf(first);
            const uint32_t used = std::min(timestamps.next - first, heapQueries);
            list.state.list->ResolveQueryData(heap.queries.get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, used, heap.readback.get(), 0);
            core::noteNativeCall(list.core);
        }
    }

    void scopeTimes(void* context, uint32_t slot, std::span<const core::ScopeRecord> records, std::span<ScopeTiming> report)
    {
        DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
        impl.timestamps.resolve(impl, slot, records, report);
    }
} // namespace rojoRHI::d3d12

namespace rojoRHI {
    namespace d3d12 {
        namespace {
            // PIX's legacy Unicode event metadata: the data is a NUL-terminated UTF-16 string.
            constexpr UINT kUnicodeEvent = 0;
        } // namespace

        void beginNativeScope(CommandListImpl& list, std::string_view label)
        {
            ListState& state = list.state;
            core::ScopeRecord& record = list.core.scopeLog.back();
            // The record's copy of a caller's label is in the frame arena, upload memory that a CPU read crosses uncached, so the
            // event widens the caller's label; an empty one takes the core's default, a static string. The list keeps its last
            // event's label, so a scope of the same text, as each pass of a loop has, widens nothing; the strings grow to the
            // longest label the list has held, so a label converts without allocating once they have.
            // A device without debug markers sends no event; the scope is still recorded and, with scope timings, timed.
            if (list.core.device->marksScopes())
            {
                const std::string_view text = label.empty() ? record.label : label;
                if (text != state.eventSource)
                {
                    widen(text, state.eventLabel);
                    state.eventSource.assign(text);
                }
                state.list->BeginEvent(kUnicodeEvent, state.eventLabel.c_str(), static_cast<UINT>((state.eventLabel.size() + 1) * sizeof(wchar_t)));
                core::noteNativeCall(list.core);
            }
            // A closed gate claims nothing and pushes nothing for the scope's end to pop, so a list that times no scope
            // pays a test of the gate and no more. The first claim of a recording decides an unknown gate.
            ListTimestamps& timestamps = state.timestamps;
            if (timestamps.gate == ListTimestamps::Gate::Closed)
            {
                return;
            }
            const uint32_t pair = timestamps.claimPair(list);
            if (timestamps.gate == ListTimestamps::Gate::Closed)
            {
                return;
            }
            timestamps.open.push_back(pair);
            if (pair == core::kNoTimestamp)
            {
                return;
            }
            state.list->EndQuery(timestamps.heapOf(pair).queries.get(), D3D12_QUERY_TYPE_TIMESTAMP, timestamps.indexOf(pair));
            core::noteNativeCall(list.core);
            // The frame wait finds the list by its ordinal and the ticks by the pair.
            record.timestamp = (state.ordinal << 16) | pair;
        }

        void endNativeScope(CommandListImpl& list)
        {
            ListState& state = list.state;
            ListTimestamps& timestamps = state.timestamps;
            // The gate cannot close while a scope is open, so a closed one here pushed nothing at the scope's begin.
            if (timestamps.gate != ListTimestamps::Gate::Closed)
            {
                const uint32_t pair = timestamps.open.back();
                timestamps.open.pop_back();
                if (pair != core::kNoTimestamp)
                {
                    state.list->EndQuery(timestamps.heapOf(pair).queries.get(), D3D12_QUERY_TYPE_TIMESTAMP, timestamps.indexOf(pair) + 1);
                    core::noteNativeCall(list.core);
                }
            }
            if (list.core.device->marksScopes())
            {
                state.list->EndEvent();
                core::noteNativeCall(list.core);
            }
        }
    } // namespace d3d12

    void CommandList::beginScope(std::string_view label) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        // The core records the scope with its label, or its default label, which the record keeps.
        core::beginScope(list.core, label);
        d3d12::beginNativeScope(list, label);
    }

    void CommandList::endScope() noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::endScope(list.core);
        d3d12::endNativeScope(list);
    }
} // namespace rojoRHI
