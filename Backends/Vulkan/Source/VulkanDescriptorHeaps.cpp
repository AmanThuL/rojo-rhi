//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanDescriptorHeaps.cpp
/// @brief Implements the Vulkan device's two descriptor heaps, their layout and their binding at a list's acquisition.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanDescriptorHeaps.h"

#include "Core/Counters.h"
#include "VulkanDevice.h"
#include "VulkanFloor.h"
#include "VulkanLists.h"

#include <algorithm>
#include <initializer_list>
#include <string_view>

namespace rojoRHI::vulkan {
    namespace {
        uint64_t roundUp(uint64_t value, uint64_t alignment)
        {
            return alignment == 0 ? value : (value + alignment - 1) / alignment * alignment;
        }

        HeapLayout layoutOf(uint64_t slots, uint64_t stride, VkDeviceSize offsetAlignment, VkDeviceSize reserved, VkDeviceSize alignment)
        {
            HeapLayout layout;
            layout.slots = slots;
            layout.stride = stride;
            // An empty reservation has no place in the heap, and binds at 0 (VUID-vkCmdBindResourceHeapEXT-pBindInfo-12558).
            layout.reservedOffset = reserved != 0 ? roundUp(slots * stride, offsetAlignment) : 0;
            layout.reservedSize = reserved;
            layout.size = reserved != 0 ? layout.reservedOffset + reserved : slots * stride;
            layout.alignment = alignment;
            return layout;
        }

        Result<NativeBuffer> createHeap(DeviceImpl& impl, const HeapLayout& layout, std::string_view label)
        {
            Result<NativeBuffer> heap = createNativeBuffer(
                impl, layout.size, MemoryUse::DescriptorHeap, label, nullptr, 0, layout.alignment, VK_BUFFER_USAGE_2_DESCRIPTOR_HEAP_BIT_EXT
            );
            if (heap)
            {
                core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            }
            return heap;
        }

        VkBindHeapInfoEXT bindOf(const NativeBuffer& heap, const HeapLayout& layout)
        {
            VkBindHeapInfoEXT bind{ VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT };
            bind.heapRange = { heap.address, layout.size };
            bind.reservedRangeOffset = layout.reservedOffset;
            bind.reservedRangeSize = layout.reservedSize;
            return bind;
        }
    } // namespace

    HeapLayout resourceHeapLayout(const VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap)
    {
        return layoutOf(
            heapSlots(heap).views,
            roundUp(heap.imageDescriptorSize, heap.imageDescriptorAlignment),
            std::max(heap.imageDescriptorAlignment, heap.bufferDescriptorAlignment),
            heap.minResourceHeapReservedRange,
            heap.resourceHeapAlignment
        );
    }

    HeapLayout samplerHeapLayout(const VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap)
    {
        return layoutOf(
            heapSlots(heap).samplers,
            roundUp(heap.samplerDescriptorSize, heap.samplerDescriptorAlignment),
            heap.samplerDescriptorAlignment,
            heap.minSamplerHeapReservedRange,
            heap.samplerHeapAlignment
        );
    }

    Result<void> createDescriptorHeaps(DeviceImpl& impl)
    {
        const VkPhysicalDeviceDescriptorHeapPropertiesEXT& properties = impl.floor.properties.descriptorHeap;
        const HeapLayout resource = resourceHeapLayout(properties);
        const HeapLayout sampler = samplerHeapLayout(properties);
        Result<NativeBuffer> resourceHeap = createHeap(impl, resource, "rojorhi.resource-heap");
        if (!resourceHeap)
        {
            return std::unexpected(std::move(resourceHeap.error()));
        }
        impl.heaps.resource = *resourceHeap;
        Result<NativeBuffer> samplerHeap = createHeap(impl, sampler, "rojorhi.sampler-heap");
        if (!samplerHeap)
        {
            return std::unexpected(std::move(samplerHeap.error()));
        }
        impl.heaps.sampler = *samplerHeap;
        impl.heaps.resourceBind = bindOf(impl.heaps.resource, resource);
        impl.heaps.samplerBind = bindOf(impl.heaps.sampler, sampler);
        return {};
    }

    void destroyDescriptorHeaps(DeviceImpl& impl)
    {
        for (NativeBuffer* heap : { &impl.heaps.resource, &impl.heaps.sampler })
        {
            if (heap->buffer != VK_NULL_HANDLE)
            {
                destroyNativeBuffer(impl, *heap);
                *heap = {};
            }
        }
    }

    void bindDescriptorHeaps(DeviceImpl& impl, CommandListImpl& list)
    {
        impl.vkd.vkCmdBindResourceHeapEXT(list.native.commands, &impl.heaps.resourceBind);
        core::noteNativeCall(list.core);
        impl.vkd.vkCmdBindSamplerHeapEXT(list.native.commands, &impl.heaps.samplerBind);
        core::noteNativeCall(list.core);
    }
} // namespace rojoRHI::vulkan
