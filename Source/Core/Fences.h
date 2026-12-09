//----------------------------------------------------------------------------------------------------------------------
/// @file Fences.h
/// @brief Declares the fence record operations and the queue and fence checks of chapter 10.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Records.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace rojoRHI::core {
    FenceRecord prepareFence(uint64_t initial, std::string_view label);

    // The D3D12, Metal 4 and Null backends call this from `Queue::submit`.
    // Counts one `nativeSubmitCalls` per wait and signal. Called after `submitLists`. Release reads no record, so it takes
    // no lock.
    void checkSubmit(DeviceCore& core, std::span<const FenceValue> wait, std::span<const FenceValue> signal);

    // The Vulkan backend calls this from `Queue::submit` instead. Vulkan batches the waits and signals into its native
    // submissions and counts one `nativeSubmitCalls` for each native submission it makes, regardless of how many waits
    // and signals it contains. This function runs the same Debug checks and counts nothing. Release reads no record and
    // takes no lock.
    void checkSubmitRecords(DeviceCore& core, std::span<const FenceValue> wait, std::span<const FenceValue> signal);

    enum class SignalCompletion
    {
        Immediate, // Every signal is reached before the submission returns.
        Later      // A host wait or query reads each signal from the native fence (`closeWait`, `closeQuery`).
    };

    void recordSignals(DeviceCore& core, std::span<const FenceValue> signal, SignalCompletion completion);

    void destroyFence(DeviceCore& core, Fence fence);

    // A host wait's or query's hold on a fence's slot. While it is held, retirement keeps the fence's record and native
    // payload, so a destroy on another thread, which chapter 01's free-threaded class allows, releases neither under the
    // call. Move-only; it unpins when it ends.
    class FencePin
    {
      public:
        FencePin() = default;
        FencePin(DeviceCore& core, uint32_t index, void* native);
        FencePin(FencePin&& other) noexcept;
        FencePin& operator=(FencePin&& other) noexcept;
        FencePin(const FencePin&) = delete;
        FencePin& operator=(const FencePin&) = delete;
        ~FencePin();

        // The native fence, kept until the pin ends; null on an empty pin.
        void* native() const
        {
            return m_native;
        }

        uint32_t index() const
        {
            return m_index;
        }

        explicit operator bool() const
        {
            return m_core != nullptr;
        }

      private:
        void reset();

        DeviceCore* m_core = nullptr;
        uint32_t m_index = 0;
        void* m_native = nullptr;
    };

    struct AdmittedWait
    {
        bool reached = false; // Reached already; `pin` is then empty and no native wait is needed.
        FencePin pin;
    };

    // The handle rules, the pin and `VU-rojo-queue-0008` in one step under the fence pool's lock, then the reached check:
    // a value not reached keeps the pin for the native wait, and a reached one tells the validation tracker and keeps
    // none. In a Release build a handle that is not live, which valid usage excludes, reads as not reached with an empty
    // pin.
    AdmittedWait admitWait(DeviceCore& core, FenceValue value, uint64_t timeoutNs);

    // After the native wait the pin held reached `value`: raises the record through the pin, never through the handle,
    // which a destroy since may have made stale, and tells the validation tracker, which forgot a destroyed fence.
    void closeWait(DeviceCore& core, const FencePin& pin, FenceValue value);

    // The handle rules, then the pin a native read of the fence's value holds.
    FencePin admitQuery(DeviceCore& core, Fence fence);

    // After the pin's native read returned `completed`: raises the record through the pin, counts the read, tells the
    // tracker and returns the record's completed value.
    uint64_t closeQuery(DeviceCore& core, const FencePin& pin, Fence fence, uint64_t completed);
} // namespace rojoRHI::core
