//----------------------------------------------------------------------------------------------------------------------
/// @file Fences.cpp
/// @brief Implements the fence record operations and the checks of the queue and fence rules.
//----------------------------------------------------------------------------------------------------------------------

#include "Core/Fences.h"

#include "Base/Assert.h"
#include "Core/Label.h"
#include "Core/Tracker/Tracker.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace rojoRHI::core {
    namespace {
        // A copy taken under the pool's lock, so a free-threaded reader never sees a record a submission is changing.
        [[maybe_unused]] FenceRecord snapshot(DeviceCore& core, Fence fence)
        {
            [[maybe_unused]] FenceRecord* found = core.pool<Fence>().checked(fence, false);
            ROJORHI_INTERNAL_ASSERT(found != nullptr, "a checked lookup that does not allow null returned null");
            FenceRecord copy;
            core.pool<Fence>().update(fence, [&](FenceRecord& record) { copy = record; });
            return copy;
        }

        // Submitted values only grow, and start at the initial value, so every value up to the greatest one is reachable.
        [[maybe_unused]] bool reachable(const FenceRecord& record, uint64_t value)
        {
            return value <= record.submitted;
        }

#ifndef NDEBUG
        void validateSubmitRecords(DeviceCore& core, std::span<const FenceValue> wait, std::span<const FenceValue> signal)
        {
            // The records are read only for the checks, which Release leaves out, so Release takes no pool lock here (ADR 0041).
            for (const FenceValue& entry : wait)
            {
                [[maybe_unused]] const FenceRecord record = snapshot(core, entry.fence);
                ROJORHI_VU(
                    reachable(record, entry.value),
                    "VU-rojo-queue-0007",
                    "the wait on fence \"{}\" names value {}, above its initial value {} and every value submitted for signal ({})",
                    record.label,
                    entry.value,
                    record.initial,
                    record.submitted
                );
            }
            for (size_t i = 0; i < signal.size(); ++i)
            {
                [[maybe_unused]] const FenceRecord record = snapshot(core, signal[i].fence);
                ROJORHI_VU(
                    std::none_of(
                        signal.begin(),
                        signal.begin() + static_cast<std::ptrdiff_t>(i),
                        [&](const FenceValue& earlier) { return earlier.fence == signal[i].fence; }
                    ),
                    "VU-rojo-queue-0003",
                    "fence \"{}\" appears more than once in the signal list",
                    record.label
                );
                ROJORHI_VU(
                    signal[i].value > record.initial,
                    "VU-rojo-queue-0003",
                    "the signal of fence \"{}\" is value {}, not above its initial value {}",
                    record.label,
                    signal[i].value,
                    record.initial
                );
                ROJORHI_VU(
                    signal[i].value > record.submitted,
                    "VU-rojo-queue-0003",
                    "the signal of fence \"{}\" is value {}, not above the greatest value {} already submitted for signal on it",
                    record.label,
                    signal[i].value,
                    record.submitted
                );
            }
        }
#endif
    } // namespace

    FenceRecord prepareFence(uint64_t initial, std::string_view label)
    {
        FenceRecord record;
        record.label = resolveLabel(label, "rojorhi.fence.unnamed");
        record.initial = initial;
        record.submitted = initial;
        record.completed = initial;
        return record;
    }

    void checkSubmit(DeviceCore& core, std::span<const FenceValue> wait, std::span<const FenceValue> signal)
    {
        DeviceCounts::add(core.counts().nativeSubmitCalls, wait.size() + signal.size());
#ifndef NDEBUG
        validateSubmitRecords(core, wait, signal);
#endif
    }

    void checkSubmitRecords(
        [[maybe_unused]] DeviceCore& core, [[maybe_unused]] std::span<const FenceValue> wait, [[maybe_unused]] std::span<const FenceValue> signal
    )
    {
#ifndef NDEBUG
        validateSubmitRecords(core, wait, signal);
#endif
    }

    void recordSignals(DeviceCore& core, std::span<const FenceValue> signal, SignalCompletion completion)
    {
#ifdef NDEBUG
        // Only the checks read the submitted value, so Release records a signal only where it also completes it.
        if (completion == SignalCompletion::Later)
        {
            return;
        }
#endif
        for (const FenceValue& entry : signal)
        {
            // One update raises both values, so a concurrent wait never sees a value submitted but not yet completed.
            core.pool<Fence>().update(entry.fence, [&](FenceRecord& record) {
                record.submitted = std::max(record.submitted, entry.value);
                if (completion == SignalCompletion::Immediate)
                {
                    record.completed = std::max(record.completed, entry.value);
                }
            });
        }
    }

    void destroyFence(DeviceCore& core, Fence fence)
    {
        core.destroy(fence);
#ifndef NDEBUG
        core.forgetFenceAtRetire(fence);
#endif
    }

    FencePin::FencePin(DeviceCore& core, uint32_t index, void* native) : m_core(&core), m_index(index), m_native(native)
    {
    }

    FencePin::FencePin(FencePin&& other) noexcept
        : m_core(std::exchange(other.m_core, nullptr)), m_index(std::exchange(other.m_index, 0)), m_native(std::exchange(other.m_native, nullptr))
    {
    }

    FencePin& FencePin::operator=(FencePin&& other) noexcept
    {
        if (this != &other)
        {
            reset();
            m_core = std::exchange(other.m_core, nullptr);
            m_index = std::exchange(other.m_index, 0);
            m_native = std::exchange(other.m_native, nullptr);
        }
        return *this;
    }

    FencePin::~FencePin()
    {
        reset();
    }

    void FencePin::reset()
    {
        if (m_core != nullptr)
        {
            m_core->pool<Fence>().unpin(m_index);
            m_core = nullptr;
            m_native = nullptr;
        }
    }

    namespace {
        // The handle rules and the pin in one step under the pool's lock, so no destroy slips between them.
        FencePin pinFence(DeviceCore& core, Fence fence)
        {
            const PinnedSlot pinned = core.pool<Fence>().pin(fence);
            ROJORHI_VU(pinned.status != LookupStatus::Null, "VU-rojo-core-0001", "a null handle was passed where a live one is required");
            ROJORHI_VU(pinned.status != LookupStatus::StaleGeneration, "VU-rojo-core-0002", "handle {:#x} names a destroyed resource", fence.bits);
            ROJORHI_VU(pinned.status != LookupStatus::WrongType, "VU-rojo-core-0003", "handle {:#x} has the type tag of another resource type", fence.bits);
            if (pinned.status != LookupStatus::Ok)
            {
                return FencePin{};
            }
            return FencePin{ core, pinned.index, pinned.native };
        }

        void raiseThroughPin(DeviceCore& core, const FencePin& pin, uint64_t value)
        {
            core.pool<Fence>().updatePinned(pin.index(), [&](FenceRecord& record) { record.completed = std::max(record.completed, value); });
        }
    } // namespace

    AdmittedWait admitWait(DeviceCore& core, FenceValue value, [[maybe_unused]] uint64_t timeoutNs)
    {
        FencePin pin = pinFence(core, value.fence);
        if (!pin)
        {
            return AdmittedWait{};
        }
        FenceRecord record;
        core.pool<Fence>().updatePinned(pin.index(), [&](const FenceRecord& pinned) { record = pinned; });
        ROJORHI_VU(
            timeoutNs != UINT64_MAX || reachable(record, value.value),
            "VU-rojo-queue-0008",
            "an unlimited wait on fence \"{}\" names value {}, above its initial value {} and every value submitted for signal ({})",
            record.label,
            value.value,
            record.initial,
            record.submitted
        );
        if (record.completed >= value.value)
        {
            // The pool's lock is released: the tracker's lock is never taken under it. The pin is held through the
            // observation and dropped on return, so `forgetRetiredFences` cannot forget the fence before it observes.
            observeFence(core, value.fence, value.value);
            return AdmittedWait{ true, FencePin{} };
        }
        return AdmittedWait{ false, std::move(pin) };
    }

    void closeWait(DeviceCore& core, const FencePin& pin, FenceValue value)
    {
        raiseThroughPin(core, pin, value.value);
        // The pool's lock is released: the tracker's lock is never taken under it. A destroyed fence is unknown to the
        // tracker, which then ignores the value.
        observeFence(core, value.fence, value.value);
    }

    FencePin admitQuery(DeviceCore& core, Fence fence)
    {
        // The handle rules fire before the payload is read.
        return pinFence(core, fence);
    }

    uint64_t closeQuery(DeviceCore& core, const FencePin& pin, Fence fence, uint64_t completed)
    {
        DeviceCounts::add(core.counts().nativeHostCalls);
        uint64_t raised = completed;
        core.pool<Fence>().updatePinned(pin.index(), [&](FenceRecord& record) {
            record.completed = std::max(record.completed, completed);
            raised = record.completed;
        });
        observeFence(core, fence, raised);
        return raised;
    }
} // namespace rojoRHI::core
