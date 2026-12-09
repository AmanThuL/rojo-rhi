//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanViews.h
/// @brief Declares device-free mapping helpers for descriptor heap writes.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "VulkanApi.h"

#include <cstddef>
#include <cstdint>

namespace rojoRHI::vulkan {
    struct HeapLayout;

    // The returned info chains the caller's usage structure, which must live through the descriptor write.
    VkImageViewCreateInfo imageViewInfo(VkImage image, Format format, const TextureViewDesc& desc, VkImageViewUsageCreateInfo& usage);
    VkSamplerCreateInfo samplerInfo(const SamplerDesc& desc);
    VkHostAddressRangeEXT descriptorSlot(std::byte* host, const HeapLayout& layout, uint32_t slot);
} // namespace rojoRHI::vulkan
