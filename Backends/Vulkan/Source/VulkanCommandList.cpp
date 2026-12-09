//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanCommandList.cpp
/// @brief Defines the Vulkan upscaling stub, which aborts naming the entry.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanCommon.h"

#include <rojoRHI/RHI.h>

#include "Core/Upscalers.h"
#include "VulkanLists.h"

namespace rojoRHI {
    // Vulkan creates no upscaler, so valid recording cannot reach the abort.
    void CommandList::upscale(Upscaler upscaler, const UpscaleParams& params) noexcept
    {
        core::upscale(CommandListImpl::of(*this).core, upscaler, params);
        vulkan::notImplemented("CommandList::upscale");
    }
} // namespace rojoRHI
