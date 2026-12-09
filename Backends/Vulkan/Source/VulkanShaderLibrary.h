//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanShaderLibrary.h
/// @brief Declares the Vulkan form of the RojoRHI shader library, the `.vklib`, and the shader modules a library keeps.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Records.h"
#include "Core/ShaderLibraryFormat.h"
#include "VulkanApi.h"

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace rojoRHI::vulkan {
    inline constexpr std::string_view kLibraryMagic = "rojorhi.vulkan.shaderlibrary";

    // `core::parseShaderLibrary` with the Vulkan form: the magic `kLibraryMagic`, the required `drawid` line, the `spirv`
    // payload line, and each entry's slice checked to be a SPIR-V module of whole words, starting with SPIR-V's magic
    // number, that holds one `OpEntryPoint`, of the entry's name and its stage's execution model (chapter 05 part 4).
    Result<core::LibraryHeader> parseShaderLibrary(std::span<const std::byte> blob);

    // One `VkShaderModule` per entry, in the order of `ShaderLibraryRecord::entries`.
    struct LibraryPayload
    {
        std::vector<VkShaderModule> modules;
    };

    // `context` is the DeviceImpl: destroys each module. Runs under the shader library pool's lock.
    void retireShaderLibrary(void* context, core::ShaderLibraryRecord& record);
} // namespace rojoRHI::vulkan
