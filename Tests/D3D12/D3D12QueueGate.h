//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12QueueGate.h
/// @brief Declares native CPU-signalled gate helpers for ordering tests on D3D12 queues.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "D3D12Common.h"
#include "D3D12Device.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>

namespace rojoRHI::test {
    // A native fence at zero that only the CPU signals.
    inline d3d12::Com<ID3D12Fence> makeGate(Device device)
    {
        d3d12::Com<ID3D12Fence> gate;
        REQUIRE(SUCCEEDED(DeviceImpl::of(device).device()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(gate.put()))));
        d3d12::setName(gate.get(), "test.gate");
        return gate;
    }

    // Holds the queue's later work until the CPU opens `gate`.
    inline void holdQueue(Device device, QueueType type, ID3D12Fence* gate)
    {
        REQUIRE(SUCCEEDED(DeviceImpl::of(device).queues[static_cast<size_t>(type)].native->Wait(gate, 1)));
    }
} // namespace rojoRHI::test
