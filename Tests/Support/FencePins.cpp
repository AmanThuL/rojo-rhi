//----------------------------------------------------------------------------------------------------------------------
/// @file FencePins.cpp
/// @brief Implements the fence pin seam through the core every backend keeps.
//----------------------------------------------------------------------------------------------------------------------
#include "Support/FencePins.h"

#include "Core/DeviceCore.h"

namespace rojoRHI::test {
    uint32_t fencePinCount(Device device, Fence fence)
    {
        core::DeviceCore& core = core::coreOf(device);
        return core.pool<Fence>().pinCount(core::HandlePool<Fence, core::FenceRecord>::slotIndex(fence));
    }
} // namespace rojoRHI::test
