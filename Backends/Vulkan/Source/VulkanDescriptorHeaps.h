//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanDescriptorHeaps.h
/// @brief Declares the Vulkan device's two descriptor heaps, their layout and their binding at a list's acquisition.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "VulkanApi.h"
#include "VulkanBuffers.h"

#include <cstdint>

namespace rojoRHI {
    struct DeviceImpl;
    struct CommandListImpl;
} // namespace rojoRHI

namespace rojoRHI::vulkan {
    // One heap's bytes: its slots from byte 0, `slots` of `stride` bytes, then the driver's reserved range.
    struct HeapLayout
    {
        uint64_t slots = 0;
        uint64_t stride = 0;
        VkDeviceSize reservedOffset = 0;
        VkDeviceSize reservedSize = 0;
        VkDeviceSize size = 0;      // `reservedOffset + reservedSize`.
        VkDeviceSize alignment = 0; // Of the heap's address.
    };

    // The resource heap holds `Limits::maxViews` image descriptors and the sampler heap `Limits::maxSamplers` sampler
    // descriptors (ADR 0051), as `heapSlots` counts them, so a slot's index is its `ViewIndex` or sampler index. The
    // reserved range follows the slots, at the first offset both descriptor alignments allow.
    HeapLayout resourceHeapLayout(const VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap);
    HeapLayout samplerHeapLayout(const VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap);

    // Made once at device creation, in `DescriptorHeap` memory, persistently mapped; fixed until device destruction, so a
    // list binds them with no lock (ADR 0041).
    struct DescriptorHeaps
    {
        NativeBuffer resource;
        NativeBuffer sampler;
        VkBindHeapInfoEXT resourceBind{ VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT };
        VkBindHeapInfoEXT samplerBind{ VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT };
    };

    // Each heap is one `vkCreateBuffer` with `VK_BUFFER_USAGE_2_DESCRIPTOR_HEAP_BIT_EXT`, labelled
    // `rojorhi.resource-heap` or `rojorhi.sampler-heap` and counted as one `nativeCreateCalls`.
    Result<void> createDescriptorHeaps(DeviceImpl& impl);

    // At device destruction, after the device idles; a heap never made is skipped.
    void destroyDescriptorHeaps(DeviceImpl& impl);

    // A `Graphics` or `Compute` list binds both heaps once, at its acquisition (chapter 07); a `Copy` list binds neither.
    void bindDescriptorHeaps(DeviceImpl& impl, CommandListImpl& list);
} // namespace rojoRHI::vulkan
