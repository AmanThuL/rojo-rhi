//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanViews.cpp
/// @brief Implements Vulkan texture and sampler descriptor writes and descriptor heap layout, creation and binding; `VulkanResources.h` declares them.
//----------------------------------------------------------------------------------------------------------------------

// A `sets` build keeps the view and sampler descriptions and the entries that only call the core; `VulkanSets.cpp`
// writes its slots.

#include "VulkanResources.h"

#include "Core/Counters.h"
#include "Core/Textures.h"
#include "TestSeams.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"
#include "VulkanRecording.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace rojoRHI::vulkan {
    VkImageViewCreateInfo imageViewInfo(VkImage image, Format format, const TextureViewDesc& desc, VkImageViewUsageCreateInfo& usage)
    {
        constexpr VkImageViewType types[] = {
            VK_IMAGE_VIEW_TYPE_1D, VK_IMAGE_VIEW_TYPE_1D_ARRAY, VK_IMAGE_VIEW_TYPE_2D,         VK_IMAGE_VIEW_TYPE_2D_ARRAY,
            VK_IMAGE_VIEW_TYPE_3D, VK_IMAGE_VIEW_TYPE_CUBE,     VK_IMAGE_VIEW_TYPE_CUBE_ARRAY,
        };
        // VUID-VkImageDescriptorInfoEXT-pView-11430 selects exactly one plane of a depth/stencil image.
        constexpr VkImageAspectFlags aspects[] = { VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT };
        // The descriptor requires matching effective usage (VUID-VkResourceDescriptorInfoEXT-type-11458,
        // VUID-VkResourceDescriptorInfoEXT-type-11459). Restrict format-feature checks to that usage, including for
        // sRGB pairs (VUID-VkImageViewCreateInfo-usage-02274, VUID-VkImageViewCreateInfo-usage-02275).
        usage = { VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
        usage.usage = desc.usage == TextureUsage::Storage ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT;
        VkImageViewCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        info.pNext = &usage;
        info.image = image;
        // Cube images carry CUBE_COMPATIBLE (VUID-VkImageViewCreateInfo-image-01003).
        info.viewType = types[std::to_underlying(desc.type)];
        // An immutable image keeps its format (VUID-VkImageViewCreateInfo-image-12397). A mutable image's sRGB
        // pair is format-compatible and both members are listed (VUID-VkImageViewCreateInfo-image-01761,
        // VUID-VkImageViewCreateInfo-pNext-01585).
        info.format = nativeFormat(desc.format == Format::Undefined ? format : desc.format);
        info.components = { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY };
        info.subresourceRange = subresourceRange(imageAspect(format) & aspects[std::to_underlying(desc.aspect)], desc.range);
        return info;
    }

    VkSamplerCreateInfo samplerInfo(const SamplerDesc& desc)
    {
        constexpr VkSamplerAddressMode addresses[] = {
            VK_SAMPLER_ADDRESS_MODE_REPEAT,
            VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
        };
        constexpr VkBorderColor borders[] = {
            VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
            VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
            VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
        };
        VkSamplerCreateInfo info{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        info.minFilter = desc.filter == SamplerFilter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        info.magFilter = core::samplerMagFilter(desc) == SamplerFilter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        info.mipmapMode = desc.mipFilter == SamplerFilter::Linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        info.addressModeU = addresses[std::to_underlying(desc.address)];
        info.addressModeV = addresses[std::to_underlying(core::samplerAddressV(desc))];
        info.addressModeW = addresses[std::to_underlying(core::samplerAddressW(desc))];
        info.anisotropyEnable = desc.maxAnisotropy > 1;
        info.maxAnisotropy = static_cast<float>(desc.maxAnisotropy);
        info.compareEnable = desc.compareEnable;
        // Chapter 04: compare applies only when compareEnable is set, so do not index the table otherwise.
        info.compareOp = desc.compareEnable ? nativeCompareOp(desc.compare) : VK_COMPARE_OP_NEVER;
        const bool noUpperLodClamp = desc.maxLod >= 1000.0f;
        // VUID-VkSamplerCreateInfo-maxLod-01973 requires maxLod >= minLod even with VK_LOD_CLAMP_NONE.
        info.minLod = noUpperLodClamp ? std::min(desc.minLod, VK_LOD_CLAMP_NONE) : desc.minLod;
        info.maxLod = noUpperLodClamp ? VK_LOD_CLAMP_NONE : desc.maxLod;
        // Chapter 04 uses border only when an axis clamps to the border.
        const bool clampToBorder = info.addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER ||
                                   info.addressModeV == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER || info.addressModeW == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        info.borderColor = clampToBorder ? borders[std::to_underlying(desc.border)] : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        return info;
    }

#if !defined(ROJORHI_VULKAN_SETS)
    VkHostAddressRangeEXT descriptorSlot(std::byte* host, const HeapLayout& layout, uint32_t slot)
    {
        return { host + slot * layout.stride, static_cast<size_t>(layout.stride) };
    }

    VkHostAddressRangeEXT colorReadDescriptorSlot(std::byte* host, const HeapLayout& layout, uint32_t slot)
    {
        return { host + layout.colorReadOffset + uint64_t{ slot } * layout.stride, static_cast<size_t>(layout.stride) };
    }

    namespace {
        VkDebugUtilsObjectNameInfoEXT descriptorDebugName(const char* name)
        {
            // VUID-vkWriteSamplerDescriptorsEXT-pNext-11400 and VUID-VkResourceDescriptorInfoEXT-pNext-11401 require
            // VK_OBJECT_TYPE_UNKNOWN; descriptors have no Vulkan object handle.
            VkDebugUtilsObjectNameInfoEXT info{ VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT };
            info.objectType = VK_OBJECT_TYPE_UNKNOWN;
            info.objectHandle = 0;
            info.pObjectName = name;
            return info;
        }

        VkResult writeTextureView(DeviceImpl& impl, VkHostAddressRangeEXT destination, const core::TextureRecord& texture, const TextureViewDesc& desc)
        {
            const auto& native = *static_cast<const NativeTexture*>(texture.native);
            VkImageViewUsageCreateInfo usage;
            const VkImageViewCreateInfo view = imageViewInfo(native.image, texture.format, desc, usage);
            VkImageDescriptorInfoEXT image{ VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT };
            image.pView = &view;
            // Shader reads and writes both use GENERAL (VUID-VkImageDescriptorInfoEXT-layout-11219).
            image.layout = VK_IMAGE_LAYOUT_GENERAL;
            VkResourceDescriptorInfoEXT descriptor{ VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT };
            descriptor.type = desc.usage == TextureUsage::Storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            descriptor.data.pImage = &image;
            std::optional<std::string> name;
            VkDebugUtilsObjectNameInfoEXT debugName{};
            if (impl.vki.vkSetDebugUtilsObjectNameEXT != nullptr)
            {
                name.emplace(std::format("{}.view", texture.label));
                debugName = descriptorDebugName(name->c_str());
                descriptor.pNext = &debugName;
            }
            return impl.vkd.vkWriteResourceDescriptorsEXT(impl.device, 1, &descriptor, &destination);
        }

        VkResult writeSamplerDescriptor(DeviceImpl& impl, VkHostAddressRangeEXT destination, const SamplerDesc& desc, const std::string& label)
        {
            VkSamplerCreateInfo sampler = samplerInfo(desc);
            VkDebugUtilsObjectNameInfoEXT debugName{};
            if (impl.vki.vkSetDebugUtilsObjectNameEXT != nullptr)
            {
                debugName = descriptorDebugName(label.c_str());
                sampler.pNext = &debugName;
            }
            return impl.vkd.vkWriteSamplerDescriptorsEXT(impl.device, 1, &sampler, &destination);
        }
    } // namespace

    VkResult writeColorReadDescriptor(DeviceImpl& impl, uint32_t slot, const NativeTexture& texture, uint32_t mip, uint32_t layer, std::string_view label)
    {
        VkImageViewUsageCreateInfo usage;
        const VkImageViewCreateInfo view = attachmentViewInfo(texture, mip, layer, texture.aspect, usage);
        usage.usage = VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
        VkImageDescriptorInfoEXT image{ VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT };
        image.pView = &view;
        image.layout = VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ;
        VkResourceDescriptorInfoEXT descriptor{ VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT };
        descriptor.type = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        descriptor.data.pImage = &image;
        std::optional<std::string> name;
        VkDebugUtilsObjectNameInfoEXT debugName{};
        if (impl.vki.vkSetDebugUtilsObjectNameEXT != nullptr)
        {
            name.emplace(std::format("{}.attachment-read", label));
            debugName = descriptorDebugName(name->c_str());
            descriptor.pNext = &debugName;
        }
        const VkHostAddressRangeEXT destination = colorReadDescriptorSlot(impl.heaps.resource.memory.host, impl.heaps.resourceLayout, slot);
        return impl.vkd.vkWriteResourceDescriptorsEXT(impl.device, 1, &descriptor, &destination);
    }
#endif
} // namespace rojoRHI::vulkan

namespace rojoRHI {
#if !defined(ROJORHI_VULKAN_SETS)
    Result<ViewIndex> Device::createView(Texture texture, const TextureViewDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const core::TextureRecord& record = core::checkView(impl.core, texture, desc);
        Result<ViewIndex> slot = core::addView(impl.core, texture, nullptr);
        if (!slot)
        {
            return slot;
        }
        // The core forbids destroying a still-viewed texture and defers the image's destruction to frame retirement.
        const VkHostAddressRangeEXT destination = vulkan::descriptorSlot(impl.heaps.resource.memory.host, impl.heaps.resourceLayout, std::to_underlying(*slot));
        const VkResult result = vulkan::takeDescriptorWriteFailure() ? VK_ERROR_OUT_OF_HOST_MEMORY : vulkan::writeTextureView(impl, destination, record, desc);
        if (result != VK_SUCCESS)
        {
            core::abandonView(impl.core, *slot);
            return std::unexpected(vulkan::failure(result, std::format("vkWriteResourceDescriptorsEXT of view of texture \"{}\"", record.label)));
        }
        return slot;
    }

    void Device::writeView(IndexRange range, uint32_t index, Texture texture, const TextureViewDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const core::TextureRecord& record = core::checkViewWrite(impl.core, range, index, texture, desc);
        if (core::placeView(impl.core, range, index, texture, nullptr))
        {
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            const VkHostAddressRangeEXT destination = vulkan::descriptorSlot(impl.heaps.resource.memory.host, impl.heaps.resourceLayout, range.base + index);
            if (const VkResult result = vulkan::writeTextureView(impl, destination, record, desc); result != VK_SUCCESS)
            {
                vulkan::requireSuccess(result, "vkWriteResourceDescriptorsEXT of view of texture \"{}\"", record.label);
            }
        }
    }

#endif

    void Device::destroy(ViewIndex view) noexcept
    {
        core::destroyView(DeviceImpl::of(*this).core, view);
    }

    Result<IndexRange> Device::reserveViews(uint32_t count) noexcept
    {
        return core::reserveViews(DeviceImpl::of(*this).core, count);
    }

#if !defined(ROJORHI_VULKAN_SETS)
    Result<SamplerIndex> Device::createSampler(const SamplerDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const std::string label = core::checkSampler(impl.core, desc);
        Result<SamplerIndex> slot = core::addSampler(impl.core, nullptr);
        if (!slot)
        {
            return slot;
        }
        const VkHostAddressRangeEXT destination = vulkan::descriptorSlot(impl.heaps.sampler.memory.host, impl.heaps.samplerLayout, std::to_underlying(*slot));
        const VkResult result =
            vulkan::takeDescriptorWriteFailure() ? VK_ERROR_OUT_OF_HOST_MEMORY : vulkan::writeSamplerDescriptor(impl, destination, desc, label);
        if (result != VK_SUCCESS)
        {
            core::abandonSampler(impl.core, *slot);
            return std::unexpected(vulkan::failure(result, std::format("vkWriteSamplerDescriptorsEXT of sampler \"{}\"", label)));
        }
        return slot;
    }

    void Device::writeSampler(IndexRange range, uint32_t index, const SamplerDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const std::string label = core::checkSamplerWrite(impl.core, range, index, desc);
        if (core::placeSampler(impl.core, range, index, nullptr))
        {
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            const VkHostAddressRangeEXT destination = vulkan::descriptorSlot(impl.heaps.sampler.memory.host, impl.heaps.samplerLayout, range.base + index);
            if (const VkResult result = vulkan::writeSamplerDescriptor(impl, destination, desc, label); result != VK_SUCCESS)
            {
                vulkan::requireSuccess(result, "vkWriteSamplerDescriptorsEXT of sampler \"{}\"", label);
            }
        }
    }

#endif

    void Device::destroy(SamplerIndex sampler) noexcept
    {
        core::destroySampler(DeviceImpl::of(*this).core, sampler);
    }

    Result<IndexRange> Device::reserveSamplers(uint32_t count) noexcept
    {
        return core::reserveSamplers(DeviceImpl::of(*this).core, count);
    }

    void Device::release(IndexRange range) noexcept
    {
        core::releaseRange(DeviceImpl::of(*this).core, range);
    }
} // namespace rojoRHI

#if !defined(ROJORHI_VULKAN_SETS)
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
            if (!heap)
            {
                return heap;
            }
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            // The memory's GPU base address can have a weaker alignment than the binding offset, and a heap binds at an
            // aligned address alone (VUID-vkCmdBindResourceHeapEXT-pBindInfo-11235, VUID-vkCmdBindSamplerHeapEXT-pBindInfo-11226).
            if (layout.alignment != 0 && heap->address % layout.alignment != 0)
            {
                const std::string reason =
                    std::format("descriptor heap \"{}\" has a GPU address off a {}-byte boundary ({:#x})", label, layout.alignment, heap->address);
                destroyNativeBuffer(impl, *heap);
                return std::unexpected(Error{ ErrorCategory::DriverFailure, reason });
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

    HeapLayout resourceHeapLayout(const VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap, bool localRead)
    {
        const HeapSlots slots = heapSlots(heap, localRead);
        const uint64_t stride = roundUp(heap.imageDescriptorSize, heap.imageDescriptorAlignment);
        const VkDeviceSize offsetAlignment = std::max(heap.imageDescriptorAlignment, heap.bufferDescriptorAlignment);
        HeapLayout layout =
            layoutOf(uint64_t{ slots.views } + slots.colorReads, stride, offsetAlignment, heap.minResourceHeapReservedRange, heap.resourceHeapAlignment);
        layout.slots = slots.views;
        layout.colorReadSlots = slots.colorReads;
        layout.colorReadOffset = slots.colorReads != 0 ? uint64_t{ slots.views } * stride : 0;
        return layout;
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
        const HeapLayout resource = resourceHeapLayout(properties, hasLocalRead(impl.floor));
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
        impl.heaps.resourceLayout = resource;
        impl.heaps.samplerLayout = sampler;
        impl.heaps.resourceBind = bindOf(impl.heaps.resource, resource);
        impl.heaps.samplerBind = bindOf(impl.heaps.sampler, sampler);
        return {};
    }

    void destroyDescriptorHeaps(DeviceImpl& impl)
    {
        impl.heaps.colorReadSlots.drain([](void*) {});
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
#endif
