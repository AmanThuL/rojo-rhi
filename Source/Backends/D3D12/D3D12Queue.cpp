//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Queue.cpp
/// @brief Implements D3D12 queue submission between fence waits and signals, and the private submission-timing seam.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Device.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Fences.h"
#include "Core/Recording.h"
#include "Core/Tracker/References.h"
#include "Core/Tracker/Tracker.h"
#include "D3D12Common.h"
#include "D3D12Recording.h"
#include "SubmitTiming.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace rojoRHI {
    void Queue::submit(std::span<const CommandList> lists, std::span<const FenceValue> wait, std::span<const FenceValue> signal) noexcept
    {
        QueueImpl& queue = QueueImpl::of(*this);
        DeviceImpl& device = *queue.device;
        core::DeviceCore& core = device.core;
        core::submitLists(core, queue.type, lists);
        {
            // A validating device judges the submission under its tracker's lock, held until the last native call, so a
            // submission on another queue sees the tracker state and the submitted fence values move together.
            const core::TrackerLock tracked = core::lockTracker(core);
            // It also counts one native queue call for each wait and signal below.
            core::checkSubmit(core, wait, signal);
            core::replayLists(core, queue.type, lists, wait, signal, tracked);
            // The signals are recorded before the queue can reach them, so a value completedValue observes is never above
            // the greatest value submitted for signal (VU-rojo-queue-0008 reads both).
            core::recordSignals(core, signal, core::SignalCompletion::Later);
            // checkSubmit has accepted every fence, so their native fences are read without a lock.
            for (const FenceValue& entry : wait)
            {
                // Every fence has reached zero, so a wait for it orders nothing and the debug layer warns about one: none is
                // issued. checkSubmit still counted it, so the count stays one queue call per wait value, as on every backend.
                if (entry.value == 0)
                {
                    continue;
                }
                auto* fence = static_cast<ID3D12Fence*>(core.pool<Fence>().native(entry.fence));
                d3d12::requireSucceeded(device, queue.native->Wait(fence, entry.value), "ID3D12CommandQueue::Wait in Queue::submit");
            }
            // Every list of the submission goes in one call, between the waits and the signals; the queue's vector keeps its
            // storage, and calls on one queue are serialized by the caller.
            if (!lists.empty())
            {
                queue.executing.clear();
                if (queue.type == QueueType::Compute)
                {
                    uint32_t swapchainNotes = 0;
                    for (const CommandList list : lists)
                    {
                        const d3d12::ListState& state = CommandListImpl::of(list).state;
                        queue.executing.push_back(state.list.get());
                        swapchainNotes |= state.swapchainInlineCount;
                    }
                    if (swapchainNotes != 0) [[unlikely]]
                    {
                        d3d12::orderPresentAcquires(device, queue, lists);
                    }
                }
                else
                {
                    for (const CommandList list : lists)
                    {
                        queue.executing.push_back(CommandListImpl::of(list).state.list.get());
                    }
                }
                queue.native->ExecuteCommandLists(static_cast<UINT>(queue.executing.size()), queue.executing.data());
                core::DeviceCounts::add(core.counts().nativeSubmitCalls);
                d3d12::noteSubmitTiming(queue, lists);
            }
            for (const FenceValue& entry : signal)
            {
                auto* fence = static_cast<ID3D12Fence*>(core.pool<Fence>().native(entry.fence));
                d3d12::requireSucceeded(device, queue.native->Signal(fence, entry.value), "ID3D12CommandQueue::Signal in Queue::submit");
            }
            // A frame's retirement covers every graphics submission made before its end and, as the frame joins them through a
            // signal (VU-rojo-device-0006), the compute and copy submissions with lists and at most one signal. A fence-only
            // compute or copy submission joins no frame, and a join through one of several signals leaves the later signals
            // unordered, so after either the queue signals its progress: a destroyed fence's native fence is kept until the
            // queue passes this point.
            const bool joined = !lists.empty() && signal.size() <= 1;
            if (queue.type != QueueType::Graphics && !joined && (!wait.empty() || !signal.empty()))
            {
                const uint64_t progress = queue.progress.value.load(std::memory_order_relaxed) + 1;
                queue.progress.value.store(progress, std::memory_order_relaxed);
                d3d12::requireSucceeded(
                    device, queue.native->Signal(queue.progress.fence.get(), progress), "ID3D12CommandQueue::Signal of the progress fence in Queue::submit"
                );
                core::DeviceCounts::add(core.counts().nativeSubmitCalls);
            }
        }
        // The objects the lists name stay counted until replay has read them; the counts go outside the tracker's lock.
        core::releaseSubmitted(lists);
    }
} // namespace rojoRHI

namespace rojoRHI::d3d12 {
    namespace {
        constexpr std::array<std::string_view, 3> kTypeNames = { "graphics", "compute", "copy" };

        // Sixty seconds, the benchmark harness's frame wait; past it a drain reports the submission and every later one
        // `failed`.
        constexpr uint64_t kDrainTimeoutNs = 60'000'000'000;

        // Lazily creates a frame slot's direct allocator and list for present-order clears; each counts one
        // `nativeCreateCalls`, matching the command list pools.
        PresentOrderSlot& ensurePresentOrderSlot(DeviceImpl& impl, uint32_t slot)
        {
            PresentOrderSlot& entry = impl.presentOrder.slots[slot];
            if (entry.list)
            {
                return entry;
            }
            const std::string name = std::format("rojorhi.present.order.{}", slot);
            requireSucceeded(
                impl,
                impl.device()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(entry.allocator.put())),
                std::format("ID3D12Device::CreateCommandAllocator for \"{}\"", name)
            );
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            setName(entry.allocator.get(), name);
            requireSucceeded(
                impl,
                impl.device()->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_FLAG_NONE, IID_PPV_ARGS(entry.list.put())),
                std::format("ID3D12Device4::CreateCommandList1 for \"{}\"", name)
            );
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            setName(entry.list.get(), name);
            return entry;
        }

        // Transitions an acquired back buffer from UNDEFINED to RENDER_TARGET, clears it, and returns it to COMMON.
        // The clear lets DXGI attach its back-buffer wait to the direct queue before the Compute barrier runs.
        void recordPresentAcquireClear(ID3D12GraphicsCommandList9* list, const TexturePayload& image)
        {
            D3D12_TEXTURE_BARRIER barrier = {};
            barrier.SyncBefore = D3D12_BARRIER_SYNC_NONE;
            barrier.SyncAfter = D3D12_BARRIER_SYNC_RENDER_TARGET;
            barrier.AccessBefore = D3D12_BARRIER_ACCESS_NO_ACCESS;
            barrier.AccessAfter = D3D12_BARRIER_ACCESS_RENDER_TARGET;
            barrier.LayoutBefore = D3D12_BARRIER_LAYOUT_UNDEFINED;
            barrier.LayoutAfter = D3D12_BARRIER_LAYOUT_RENDER_TARGET;
            barrier.pResource = image.resource;
            barrier.Subresources.IndexOrFirstMipLevel = 0;
            barrier.Subresources.NumMipLevels = 1;
            barrier.Subresources.FirstArraySlice = 0;
            barrier.Subresources.NumArraySlices = 1;
            barrier.Subresources.FirstPlane = 0;
            barrier.Subresources.NumPlanes = 1;
            barrier.Flags = D3D12_TEXTURE_BARRIER_FLAG_DISCARD;
            D3D12_BARRIER_GROUP group = {};
            group.Type = D3D12_BARRIER_TYPE_TEXTURE;
            group.NumBarriers = 1;
            group.pTextureBarriers = &barrier;
            list->Barrier(1, &group);

            constexpr FLOAT kClearColor[4] = {};
            list->ClearRenderTargetView(targetView(image, 0, 0), kClearColor, 0, nullptr);

            barrier.SyncBefore = D3D12_BARRIER_SYNC_RENDER_TARGET;
            barrier.SyncAfter = D3D12_BARRIER_SYNC_NONE;
            barrier.AccessBefore = D3D12_BARRIER_ACCESS_RENDER_TARGET;
            barrier.AccessAfter = D3D12_BARRIER_ACCESS_NO_ACCESS;
            barrier.LayoutBefore = D3D12_BARRIER_LAYOUT_RENDER_TARGET;
            barrier.LayoutAfter = D3D12_BARRIER_LAYOUT_COMMON;
            barrier.Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE;
            list->Barrier(1, &group);
        }

        UINT firstQuery(uint64_t pair)
        {
            return static_cast<UINT>(pair % SubmitTimingState::kPairs) * 2;
        }

        // In seconds of the CPU's `QueryPerformanceCounter`: the CPU time of the calibration pair plus the GPU ticks
        // since its GPU time.
        double cpuSeconds(const SubmitTimingState& timing, uint64_t ticks)
        {
            const auto sinceCalibration = static_cast<int64_t>(ticks - timing.gpuCalibration);
            return static_cast<double>(timing.cpuCalibration) / timing.cpuTicksPerSecond + static_cast<double>(sinceCalibration) / timing.gpuTicksPerSecond;
        }

        // A Copy queue on a device without copy-queue timestamps gets no heap and no buffer. A refused call logs and
        // aborts, in every build. Counts nothing.
        std::unique_ptr<SubmitTimingState> createState(QueueImpl& queue, SubmitTimingCallback callback, void* user)
        {
            DeviceImpl& impl = *queue.device;
            auto timing = std::make_unique<SubmitTimingState>();
            timing->queue = queue.type;
            timing->callback = callback;
            timing->user = user;
            const std::string name = std::format("rojorhi.queue.{}.submitTiming", kTypeNames[static_cast<size_t>(queue.type)]);
            requireSucceeded(
                impl,
                impl.device()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(timing->fence.put())),
                std::format("ID3D12Device::CreateFence for {}", name)
            );
            setName(timing->fence.get(), name);
            if (queue.type == QueueType::Copy && !impl.features.copyQueueTimestamps)
            {
                return timing;
            }
            D3D12_QUERY_HEAP_DESC queries = {};
            queries.Type = queue.type == QueueType::Copy ? D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP : D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
            queries.Count = static_cast<UINT>(SubmitTimingState::kPairs * 2);
            queries.NodeMask = 0;
            requireSucceeded(
                impl, impl.device()->CreateQueryHeap(&queries, IID_PPV_ARGS(timing->queries.put())), std::format("ID3D12Device::CreateQueryHeap for {}", name)
            );
            setName(timing->queries.get(), name + ".queries");
            D3D12_HEAP_PROPERTIES properties = {};
            properties.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC1 desc = {};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            desc.Width = SubmitTimingState::kPairs * 2 * sizeof(uint64_t);
            desc.Height = 1;
            desc.DepthOrArraySize = 1;
            desc.MipLevels = 1;
            desc.Format = DXGI_FORMAT_UNKNOWN;
            desc.SampleDesc.Count = 1;
            desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            requireSucceeded(
                impl,
                impl.device()->CreateCommittedResource3(
                    &properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(timing->readback.put())
                ),
                std::format("ID3D12Device10::CreateCommittedResource3 of {}.readback", name)
            );
            setName(timing->readback.get(), name + ".readback");
            // The buffer stays mapped: the CPU reads a submission's ticks only after the seam's fence shows its lists complete.
            void* mapped = nullptr;
            requireSucceeded(impl, timing->readback->Map(0, nullptr, &mapped), std::format("ID3D12Resource::Map of {}.readback", name));
            timing->ticks = static_cast<const uint64_t*>(mapped);
            UINT64 frequency = 0;
            requireSucceeded(impl, queue.native->GetTimestampFrequency(&frequency), std::format("ID3D12CommandQueue::GetTimestampFrequency for {}", name));
            UINT64 gpuTimestamp = 0;
            UINT64 cpuTimestamp = 0;
            requireSucceeded(
                impl, queue.native->GetClockCalibration(&gpuTimestamp, &cpuTimestamp), std::format("ID3D12CommandQueue::GetClockCalibration for {}", name)
            );
            // QueryPerformanceFrequency cannot fail on Windows XP or later.
            LARGE_INTEGER cpuFrequency = {};
            QueryPerformanceFrequency(&cpuFrequency);
            timing->gpuTicksPerSecond = static_cast<double>(frequency);
            timing->cpuTicksPerSecond = static_cast<double>(cpuFrequency.QuadPart);
            timing->gpuCalibration = gpuTimestamp;
            timing->cpuCalibration = cpuTimestamp;
            return timing;
        }

        // Times in seconds when `reached`, the seam's fence having shown every pending submission complete, its lists
        // both wrote into this attachment and no later list has claimed their pairs again; otherwise `failed` with zero
        // times.
        void report(const SubmitTimingState& timing, const PendingSubmission& entry, bool reached)
        {
            SubmitTime time{ .queue = timing.queue, .serial = entry.serial, .gpuStartSeconds = 0.0, .gpuEndSeconds = 0.0, .failed = true };
            if (reached && entry.timed)
            {
                const uint64_t start = timing.ticks[firstQuery(entry.startPair)];
                const uint64_t end = timing.ticks[firstQuery(entry.endPair) + 1];
                // Read after the ticks: a pair claimed again before the read may have overwritten them, one claimed after cannot.
                const bool reclaimed = timing.claimed.load(std::memory_order_acquire) > std::min(entry.startPair, entry.endPair) + SubmitTimingState::kPairs;
                if (!reclaimed)
                {
                    time.gpuStartSeconds = cpuSeconds(timing, start);
                    time.gpuEndSeconds = cpuSeconds(timing, end);
                    time.failed = false;
                }
            }
            timing.callback(timing.user, time);
        }
    } // namespace

    void PresentOrder::reset(DeviceImpl& impl, uint32_t slot)
    {
        ROJORHI_INTERNAL_ASSERT(slot < slots.size(), "a frame slot beyond the three a device may use has no present-order slot");
        PresentOrderSlot& entry = slots[slot];
        if (!entry.used)
        {
            return;
        }
        requireSucceeded(impl, entry.allocator->Reset(), "ID3D12CommandAllocator::Reset for rojorhi.present.order");
        core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
        entry.used = false;
    }

    void orderPresentAcquires(DeviceImpl& device, QueueImpl& queue, std::span<const CommandList> lists)
    {
        PresentOrderSlot* slot = nullptr;
        core::DeviceCounts& counts = device.core.counts();
        const auto visit = [&](const SwapchainBarrierNote& note) {
            if (!note.payload->pendingAcquire.exchange(false, std::memory_order_acq_rel) || !note.fromUndefined)
            {
                return;
            }
            if (slot == nullptr)
            {
                // The frame slot matches ListPools; endFrame signals the frame fence on Graphics after this clear
                // executes there, so reuseSlot resets the allocator only after the clear completes.
                const uint32_t frameSlot = static_cast<uint32_t>(device.core.frameNumber() % device.core.framesInFlight());
                slot = &ensurePresentOrderSlot(device, frameSlot);
                // Re-opening the closed list leaves earlier commands of this frame live in the allocator.
                requireSucceeded(device, slot->list->Reset(slot->allocator.get(), nullptr), "ID3D12GraphicsCommandList::Reset for rojorhi.present.order");
                slot->used = true;
            }
            recordPresentAcquireClear(slot->list.get(), *note.payload);
        };
        for (const CommandList list : lists)
        {
            const ListState& state = CommandListImpl::of(list).state;
            const SwapchainBarrierNotes& notes = state.swapchainBarriers;
            for (uint32_t i = 0; i < state.swapchainInlineCount; ++i)
            {
                visit(notes.inlineEntries[i]);
            }
            for (const SwapchainBarrierNote& note : notes.overflow)
            {
                visit(note);
            }
        }
        if (slot == nullptr)
        {
            return;
        }
        requireSucceeded(device, slot->list->Close(), "ID3D12GraphicsCommandList::Close for rojorhi.present.order");
        ID3D12CommandList* const clearLists[] = { slot->list.get() };
        ID3D12CommandQueue* graphics = device.queues[static_cast<size_t>(QueueType::Graphics)].native.get();
        graphics->ExecuteCommandLists(1, clearLists);
        // Compute submits are serialized by the caller, so `value` needs no mutex.
        const uint64_t value = ++device.presentOrder.value;
        ID3D12Fence* fence = device.presentOrder.fence.get();
        requireSucceeded(device, graphics->Signal(fence, value), "ID3D12CommandQueue::Signal of rojorhi.present.order");
        requireSucceeded(device, queue.native->Wait(fence, value), "ID3D12CommandQueue::Wait for rojorhi.present.order");
        // One direct ExecuteCommandLists, one Signal and one Wait.
        core::DeviceCounts::add(counts.nativeSubmitCalls, 3);
    }

    void setSubmitTiming(Queue queue, SubmitTimingCallback callback, void* user)
    {
        QueueImpl& impl = QueueImpl::of(queue);
        // The previous attachment stays allocated in `timings`: a list acquired while it was attached may still write into it.
        impl.timing.store(nullptr, std::memory_order_relaxed);
        if (callback == nullptr)
        {
            return;
        }
        impl.timings.push_back(createState(impl, callback, user));
        impl.timing.store(impl.timings.back().get(), std::memory_order_release);
    }

    void drainSubmitTiming(Queue queue)
    {
        QueueImpl& impl = QueueImpl::of(queue);
        SubmitTimingState* timing = impl.timing.load(std::memory_order_acquire);
        if (timing == nullptr || (timing->count == 0 && timing->overflowFrom == 0))
        {
            return;
        }
        // One signal after every submission made so far: the queue runs its work in order, so once the fence holds the value
        // every pending submission has completed. A refused signal or a removed device makes every report `failed`.
        const uint64_t value = ++timing->signalled;
        bool reached = SUCCEEDED(impl.native->Signal(timing->fence.get(), value));
        if (reached)
        {
            const FenceWait wait = waitForFence(timing->fence.get(), value, kDrainTimeoutNs, "the submission timing fence");
            reached = wait.reached && wait.completed != UINT64_MAX;
        }
        while (timing->count > 0)
        {
            const PendingSubmission entry = timing->pending[timing->head];
            timing->head = (timing->head + 1) % SubmitTimingState::kPendingSubmissions;
            --timing->count;
            report(*timing, entry, reached);
        }
        // The submissions the full ring refused come after every entry it held, up to the last serial.
        for (uint64_t serial = std::exchange(timing->overflowFrom, 0); serial != 0 && serial <= timing->serial; ++serial)
        {
            report(*timing, PendingSubmission{ .serial = serial }, false);
        }
    }

    void beginSubmitTiming(CommandListImpl& list)
    {
        ListState& state = list.state;
        SubmitTimingState* timing = deviceOf(list).queues[static_cast<size_t>(state.type)].timing.load(std::memory_order_relaxed);
        state.submitTiming = nullptr;
        if (timing == nullptr)
        {
            return;
        }
        // Pairs with the release store of the attach, so the heap the load found is seen whole.
        std::atomic_thread_fence(std::memory_order_acquire);
        if (!timing->queries)
        {
            return;
        }
        state.submitTiming = timing;
        state.submitPair = timing->claimed.fetch_add(1, std::memory_order_relaxed);
        state.list->EndQuery(timing->queries.get(), D3D12_QUERY_TYPE_TIMESTAMP, firstQuery(state.submitPair));
    }

    void endSubmitTiming(CommandListImpl& list)
    {
        const ListState& state = list.state;
        const SubmitTimingState* timing = state.submitTiming;
        if (timing == nullptr)
        {
            return;
        }
        const UINT first = firstQuery(state.submitPair);
        state.list->EndQuery(timing->queries.get(), D3D12_QUERY_TYPE_TIMESTAMP, first + 1);
        state.list->ResolveQueryData(timing->queries.get(), D3D12_QUERY_TYPE_TIMESTAMP, first, 2, timing->readback.get(), uint64_t{ first } * sizeof(uint64_t));
    }

    void noteSubmitTiming(QueueImpl& queue, std::span<const CommandList> lists)
    {
        SubmitTimingState* timing = queue.timing.load(std::memory_order_relaxed);
        if (timing == nullptr)
        {
            return;
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t serial = ++timing->serial;
        if (timing->count == SubmitTimingState::kPendingSubmissions)
        {
            if (timing->overflowFrom == 0)
            {
                timing->overflowFrom = serial;
            }
            return;
        }
        const ListState& first = CommandListImpl::of(lists.front()).state;
        const ListState& last = CommandListImpl::of(lists.back()).state;
        timing->pending[(timing->head + timing->count) % SubmitTimingState::kPendingSubmissions] = PendingSubmission{
            .serial = serial,
            .startPair = first.submitPair,
            .endPair = last.submitPair,
            .timed = first.submitTiming == timing && last.submitTiming == timing,
        };
        ++timing->count;
    }
} // namespace rojoRHI::d3d12
