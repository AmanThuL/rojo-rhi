//----------------------------------------------------------------------------------------------------------------------
/// @file FencePins.h
/// @brief Declares the test seam that reads how many host waits and queries hold a fence (#576).
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <cstdint>

namespace rojoRHI::test {
    // The pins the core's fence pool holds on the fence's slot now, one for each `Device::wait` or
    // `Device::completedValue` on it that is past its handle check; a destroyed fence's slot keeps its count. Any backend.
    uint32_t fencePinCount(Device device, Fence fence);
} // namespace rojoRHI::test
