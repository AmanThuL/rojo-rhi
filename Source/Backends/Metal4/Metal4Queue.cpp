//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Queue.cpp
/// @brief Implements the Metal 4 public queue entries, the commit-timing seam of `CommitTiming.h` and the residency set of `Metal4Resources.h`.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Device.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "CommitTiming.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Fences.h"
#include "Core/Recording.h"
#include "Core/Tracker/References.h"
#include "Core/Tracker/Tracker.h"
#include "Metal4Resources.h"

#include <Metal/Metal.hpp>
#include <atomic>
#include <cstdint>
#include <format>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace rojoRHI {
    namespace {
#ifndef NDEBUG
        std::string_view queueTypeName(QueueType type)
        {
            switch (type)
            {
            case QueueType::Graphics: return "graphics";
            case QueueType::Compute: return "compute";
            case QueueType::Copy: return "copy";
            }
            return "unknown";
        }
#endif

        // The commit feedback handler's body. A block literal cannot be declared `noexcept`, so the block calls this,
        // which is: an exception from the callback or message formatting ends the process here, never unwinding through
        // Metal's frames.
        void reportCommit(
            metal4::CommitTimingCallback callback,
            void* user,
            QueueType type,
            uint64_t serial,
            bool reportFailure,
            MTL4::CommitFeedback* feedback,
            MTL4::CommitOptions* options
        ) noexcept
        {
            // Metal's notification thread holds no autorelease pool.
            const metal4::AutoreleasePool handlerPool;
#ifndef NDEBUG
            NS::Error* const error = feedback->error();
            std::string domain;
            std::string description;
            std::optional<metal4::CommitErrorParts> parts;
            // NSError getters autorelease and allocate copies, so read them only when the message will be emitted.
            if (reportFailure && error != nullptr)
            {
                domain = metal4::toStdString(error->domain());
                description = metal4::toStdString(error->localizedDescription());
                parts = metal4::CommitErrorParts{ domain, static_cast<int64_t>(error->code()), description };
            }
            const metal4::CommitTime time{
                type, serial, callback != nullptr ? feedback->GPUStartTime() : 0.0, callback != nullptr ? feedback->GPUEndTime() : 0.0, error != nullptr,
            };
            metal4::handleCommitFeedback(callback, user, time, reportFailure, parts);
#else
            // Release attaches the handler for a timing callback only, so there is one.
            (void)reportFailure;
            const metal4::CommitTime time{ type, serial, feedback->GPUStartTime(), feedback->GPUEndTime(), feedback->error() != nullptr };
            callback(user, time);
#endif
            options->release();
        }

        // With a commit timing callback set, or in Debug builds on a validating device, the commit carries feedback that
        // reports a failed submission and, with a callback, its GPU span, then releases the options; commit options count
        // nothing.
        void commit(QueueImpl& queue)
        {
            const metal4::CommitTimingCallback callback = queue.commitCallback;
#ifndef NDEBUG
            const bool reportFailure = queue.device->core.validation();
#else
            constexpr bool reportFailure = false;
#endif
            if (callback == nullptr && !reportFailure)
            {
                queue.native->commit(queue.commitBuffers.data(), queue.commitBuffers.size());
                return;
            }
            void* const user = queue.commitUser;
            const QueueType type = queue.type;
            const uint64_t serial = callback != nullptr ? ++queue.commitSerial : 0;
            MTL4::CommitOptions* options = MTL4::CommitOptions::alloc()->init();
            // A block literal, not metal-cpp's std::function overload, whose wrapper and __block copy allocate on every commit:
            // the overhead harness gives its native arm the same handler, so the seam adds no allocation that arm lacks. The
            // handler releases the options after its report, so the submission does not, as the native arm releases its
            // options after its frame wait: neither arm's timed span holds that release. No RojoRHI object pointer is
            // captured because the handler may run after device teardown.
            options->addFeedbackHandler(^(MTL4::CommitFeedback* feedback) {
              reportCommit(callback, user, type, serial, reportFailure, feedback, options);
            });
            queue.native->commit(queue.commitBuffers.data(), queue.commitBuffers.size(), options);
        }
    } // namespace

    QueueImpl& QueueImpl::of(Queue queue)
    {
        core::checkObject(queue.m_impl, "Queue");
        return *queue.m_impl;
    }

    Queue QueueImpl::wrap(QueueImpl* impl)
    {
        Queue queue;
        queue.m_impl = impl;
        return queue;
    }

    void Queue::submit(std::span<const CommandList> lists, std::span<const FenceValue> wait, std::span<const FenceValue> signal) noexcept
    {
        QueueImpl& queue = QueueImpl::of(*this);
        DeviceImpl& device = *queue.device;
        core::DeviceCore& core = device.core;
        core::submitLists(core, queue.type, lists);
        {
            // A validating device judges the submission under its tracker's lock, held until the signals are recorded, so a
            // submission on another queue sees the tracker state and the submitted fence values move together.
            const core::TrackerLock tracked = core::lockTracker(core);
            core::checkSubmit(core, wait, signal);
            core::replayLists(core, queue.type, lists, wait, signal, tracked);
            // The indirect command buffers the lists made join the device's set, and those they replaced leave it, before the
            // set is committed. A clean set is seen without a lock; a dirty one is committed under its mutex, which serialises
            // the queues that submit concurrently.
            for (const CommandList& list : lists)
            {
                // commitIfDirty below reads the set's own dirty flag.
                CommandListImpl::of(list).draw.icbs.handOver(device.residency);
            }
            if (device.residency.commitIfDirty())
            {
                core::DeviceCounts::add(core.counts().nativeHostCalls);
            }
            // The signals are recorded before the queue can reach them, so a value completedValue observes is never above
            // the greatest value submitted for signal (VU-rojo-queue-0008 reads both).
            core::recordSignals(core, signal, core::SignalCompletion::Later);
            // What swapchain creation and retirement left for the graphics queue is applied before any command buffer commits.
            metal4::flushPresentation(queue);
            // checkSubmit has accepted every fence, so their events are read without a lock.
            for (const FenceValue& entry : wait)
            {
                queue.native->wait(static_cast<const MTL::SharedEvent*>(core.pool<Fence>().native(entry.fence)), entry.value);
            }
            if (!lists.empty())
            {
                // One commit of every list's command buffer, in span order, from a vector only this queue's submissions touch.
                queue.commitBuffers.clear();
                for (const CommandList& list : lists)
                {
                    queue.commitBuffers.push_back(CommandListImpl::of(list).state.commandBuffer);
                }
                commit(queue);
                core::DeviceCounts::add(core.counts().nativeSubmitCalls);
            }
            for (const FenceValue& entry : signal)
            {
                queue.native->signalEvent(static_cast<const MTL::SharedEvent*>(core.pool<Fence>().native(entry.fence)), entry.value);
            }
            // A frame's retirement covers every graphics submission made before its end and, as the frame joins them through a
            // signal (VU-rojo-device-0006), the compute and copy submissions with lists and at most one signal, which only an
            // open frame makes: the join orders all of such a submission's native calls. A fence-only compute or copy
            // submission joins no frame, and a join through one of several signals leaves the later signals unordered, so
            // after either the queue signals its progress: a destroyed fence's event is kept until the queue passes this point.
            // The signal is a native queue call.
            const bool joined = !lists.empty() && signal.size() <= 1;
            if (queue.type != QueueType::Graphics && !joined && (!wait.empty() || !signal.empty()))
            {
                const uint64_t progress = queue.progressValue.load(std::memory_order_relaxed) + 1;
                queue.progressValue.store(progress, std::memory_order_relaxed);
                queue.native->signalEvent(queue.progress, progress);
                core::DeviceCounts::add(core.counts().nativeSubmitCalls);
            }
        }
        // The objects the lists name stay counted until replay has read them; the counts go outside the tracker's lock.
        core::releaseSubmitted(lists);
    }

    void Queue::present(Swapchain swapchain) noexcept
    {
        QueueImpl& queue = QueueImpl::of(*this);
        metal4::presentSwapchain(queue, SwapchainImpl::of(swapchain));
    }

    void Queue::mapTiles(std::span<const TileMapping> mappings) noexcept
    {
        metal4::mapTiles(QueueImpl::of(*this), mappings);
    }
} // namespace rojoRHI

namespace rojoRHI::metal4 {
#ifndef NDEBUG
    std::string formatCommitError(QueueType type, std::string_view domain, int64_t code, std::string_view description)
    {
        const std::string_view shownDomain = domain.empty() ? "unknown domain" : domain;
        const std::string_view shownDescription = description.empty() ? "no error description" : description;
        return std::format(
            "the GPU failed a submission on the {} queue; its results are undefined: {} ({} {})", queueTypeName(type), shownDescription, shownDomain, code
        );
    }

    void handleCommitFeedback(
        CommitTimingCallback callback, void* user, const CommitTime& time, bool reportFailure, const std::optional<CommitErrorParts>& error
    ) noexcept
    {
        if (reportFailure && error.has_value())
        {
            base::emitMessage(MessageSeverity::Error, formatCommitError(time.queue, error->domain, error->code, error->description));
        }
        if (callback != nullptr)
        {
            callback(user, time);
        }
    }
#endif

    void setCommitTiming(Queue queue, CommitTimingCallback callback, void* user)
    {
        QueueImpl& impl = QueueImpl::of(queue);
        impl.commitCallback = callback;
        impl.commitUser = user;
        impl.commitSerial = 0;
    }
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    Result<void> Residency::create(MTL::Device* device)
    {
        MTL::ResidencySetDescriptor* descriptor = MTL::ResidencySetDescriptor::alloc()->init();
        descriptor->setLabel(makeString("rojorhi.residency"));
        NS::Error* error = nullptr;
        m_set = device->newResidencySet(descriptor, &error);
        descriptor->release();
        if (m_set == nullptr)
        {
            return std::unexpected(Error{ ErrorCategory::DriverFailure, std::format("the residency set was not created: {}", describe(error)) });
        }
        return {};
    }

    void Residency::attach(MTL4::CommandQueue* queue)
    {
        queue->addResidencySet(m_set);
    }

    void Residency::detach(MTL4::CommandQueue* queue)
    {
        queue->removeResidencySet(m_set);
    }

    void Residency::add(const MTL::Allocation* allocation)
    {
        std::lock_guard lock(m_mutex);
        m_set->addAllocation(allocation);
        m_changes.fetch_add(1, std::memory_order_release);
    }

    void Residency::addDeferred(const MTL::Allocation* allocation, Pending& node)
    {
        node.allocation = allocation;
        node.next = m_pending.load(std::memory_order_relaxed);
        // The release makes the node's fields visible to the drain's acquire exchange.
        while (!m_pending.compare_exchange_weak(node.next, &node, std::memory_order_release, std::memory_order_relaxed))
        {
        }
        // After the push: a commit that reads this count has the node on the list or already drained.
        m_changes.fetch_add(1, std::memory_order_release);
    }

    void Residency::joinPending()
    {
        // The exchange takes every node at once, so a node is joined once and a push racing it lands on the next list.
        for (Pending* node = m_pending.exchange(nullptr, std::memory_order_acquire); node != nullptr; node = node->next)
        {
            m_set->addAllocation(node->allocation);
        }
    }

    void Residency::remove(const MTL::Allocation* allocation)
    {
        std::lock_guard lock(m_mutex);
        // A page retired before any commit joins first, so its owner may free the node as soon as this returns.
        joinPending();
        m_set->removeAllocation(allocation);
        m_changes.fetch_add(1, std::memory_order_release);
    }

    bool Residency::contains(const MTL::Allocation* allocation)
    {
        std::lock_guard lock(m_mutex);
        return m_set->containsAllocation(allocation);
    }

    bool Residency::commitIfDirty()
    {
        // A change made before this call is seen here: it bumped `m_changes` before it, and `m_committed` reaches that
        // count only through a commit that joined it. One racing this call is committed by this call or by the next.
        const uint64_t changes = m_changes.load(std::memory_order_acquire);
        if (m_committed.load(std::memory_order_acquire) == changes)
        {
            return false;
        }
        std::lock_guard lock(m_mutex);
        // The count is read under the mutex and before the join: a change counted by `seen` pushed its node before it, so
        // the join below takes it.
        const uint64_t seen = m_changes.load(std::memory_order_acquire);
        if (m_committed.load(std::memory_order_relaxed) == seen)
        {
            return false;
        }
        // The commit autoreleases, and a submission holds no pool of its own.
        const AutoreleasePool pool;
        joinPending();
        m_set->commit();
        m_committed.store(seen, std::memory_order_release);
        return true;
    }

    void Residency::release()
    {
        std::lock_guard lock(m_mutex);
        if (m_set != nullptr)
        {
            m_set->release();
            m_set = nullptr;
        }
        // No queue is attached, so what is pending has nowhere to go; its owners free their nodes without it.
        m_pending.store(nullptr, std::memory_order_relaxed);
        m_committed.store(m_changes.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
} // namespace rojoRHI::metal4
