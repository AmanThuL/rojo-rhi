//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanSets.h
/// @brief Declares, for a `sets` build, the device's descriptor set layouts, pipeline layouts, push-constant block and per-list color-read sets.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

// Only a build with `ROJORHI_VULKAN_SETS` compiles the backend's use of this file. The numbers are the ones the shader
// module's `sets` lowering declares (`Shaders/RojoRHI/RojoRHI.slang`), which `Tools/check_spirv_sets.py` holds every
// `.sets.spv` to, and this file is their one owner in C++.

#include <rojoRHI/RHI.h>

#include "VulkanApi.h"

#include <cstdint>
#include <mutex>

namespace rojoRHI {
    struct CommandListImpl;
    struct DeviceImpl;
} // namespace rojoRHI

namespace rojoRHI::vulkan {
    inline constexpr uint32_t kSetNumber = 0;
    inline constexpr uint32_t kColorReadSetNumber = 1;
    inline constexpr uint32_t kSampledImageBinding = 0;
    inline constexpr uint32_t kStorageImageBinding = 1;
    inline constexpr uint32_t kSamplerBinding = 2;

    // The push constants: the root address, the draw record's address and the record stride.
    inline constexpr uint32_t kPushRootOffset = 0;
    inline constexpr uint32_t kPushRecordOffset = 8;
    inline constexpr uint32_t kPushStrideOffset = 16;
    inline constexpr uint32_t kPushBytes = 20;

    // The stages that read the set and the push constants: the layout's, and every `vkCmdPushConstants`'.
    inline constexpr VkShaderStageFlags kShaderStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;

    // Made once at device creation and fixed until its destruction. A slot's index is its `ViewIndex`, in each image
    // array, or its sampler index. A slot never written, or written in one image array only, is left unwritten.
    struct GlobalSet
    {
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE; // Of every non-reading pipeline.
        // Set 1 for input attachments and the layout combining set 0, set 1 and the same push constants; created only
        // where `Capabilities::colorAttachmentRead` is true.
        VkDescriptorSetLayout colorReadSetLayout = VK_NULL_HANDLE;
        VkPipelineLayout colorReadPipelineLayout = VK_NULL_HANDLE;
        // Held across each `vkUpdateDescriptorSets` of `set`, and by `createSampler` and `writeSampler` from the native
        // create to the last destroy. Lock order: this, then the slot allocator's mutex, never the reverse; the retire
        // hooks run under that one and do not take this. No recording call takes it: a list binds `set` once.
        std::mutex writes;
    };

    // The layout, pool, set and pipeline layout of `global`, each labelled; `Unsupported` when the device cannot hold
    // the set. The device's own is `impl.globalSet`; a test times another.
    Result<void> createGlobalSet(DeviceImpl& impl, GlobalSet& global);

    // At device destruction, after the slots' views and samplers; what was never made is skipped.
    void destroyGlobalSet(DeviceImpl& impl, GlobalSet& global);

    // A `Graphics` or `Compute` list binds the set once, at its acquisition; a `Copy` list does not.
    void bindGlobalSet(DeviceImpl& impl, CommandListImpl& list, QueueType type);

    // Writes `view` at `slot` of the sampled-image array, the storage-image array or both, as `usage` names. Takes
    // `GlobalSet::writes`.
    void writeImageSlot(DeviceImpl& impl, uint32_t slot, VkImageView view, VkImageUsageFlags usage);

    // The core's retire hooks: `context` is the DeviceImpl, `native` the slot's `VkImageView` or `VkSampler`.
    void retireView(void* context, void* native);
    void retireSampler(void* context, void* native);
} // namespace rojoRHI::vulkan
