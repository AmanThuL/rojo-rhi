//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanViews.cpp
/// @brief Writes texture and sampler descriptors directly into the mapped Vulkan heaps.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanViews.h"

#include "Core/Counters.h"
#include "Core/Ranges.h"
#include "Core/Samplers.h"
#include "Core/Textures.h"
#include "TestSeams.h"
#include "VulkanCommon.h"
#include "VulkanCompare.h"
#include "VulkanDescriptorHeaps.h"
#include "VulkanDevice.h"
#include "VulkanFloor.h"
#include "VulkanTextures.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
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

    VkHostAddressRangeEXT descriptorSlot(std::byte* host, const HeapLayout& layout, uint32_t slot)
    {
        return { host + slot * layout.stride, static_cast<size_t>(layout.stride) };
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
            // Shader reads and writes both use GENERAL (ADR 0061, VUID-VkImageDescriptorInfoEXT-layout-11219).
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
} // namespace rojoRHI::vulkan

namespace rojoRHI {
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
        const vulkan::HeapLayout layout = vulkan::resourceHeapLayout(impl.floor.properties.descriptorHeap);
        const VkHostAddressRangeEXT destination = vulkan::descriptorSlot(impl.heaps.resource.memory.host, layout, std::to_underlying(*slot));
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
            const vulkan::HeapLayout layout = vulkan::resourceHeapLayout(impl.floor.properties.descriptorHeap);
            const VkHostAddressRangeEXT destination = vulkan::descriptorSlot(impl.heaps.resource.memory.host, layout, range.base + index);
            if (const VkResult result = vulkan::writeTextureView(impl, destination, record, desc); result != VK_SUCCESS)
            {
                vulkan::requireSuccess(result, "vkWriteResourceDescriptorsEXT of view of texture \"{}\"", record.label);
            }
        }
    }

    void Device::destroy(ViewIndex view) noexcept
    {
        core::destroyView(DeviceImpl::of(*this).core, view);
    }

    Result<IndexRange> Device::reserveViews(uint32_t count) noexcept
    {
        return core::reserveViews(DeviceImpl::of(*this).core, count);
    }

    Result<SamplerIndex> Device::createSampler(const SamplerDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const std::string label = core::checkSampler(impl.core, desc);
        Result<SamplerIndex> slot = core::addSampler(impl.core, nullptr);
        if (!slot)
        {
            return slot;
        }
        const vulkan::HeapLayout layout = vulkan::samplerHeapLayout(impl.floor.properties.descriptorHeap);
        const VkHostAddressRangeEXT destination = vulkan::descriptorSlot(impl.heaps.sampler.memory.host, layout, std::to_underlying(*slot));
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
            const vulkan::HeapLayout layout = vulkan::samplerHeapLayout(impl.floor.properties.descriptorHeap);
            const VkHostAddressRangeEXT destination = vulkan::descriptorSlot(impl.heaps.sampler.memory.host, layout, range.base + index);
            if (const VkResult result = vulkan::writeSamplerDescriptor(impl, destination, desc, label); result != VK_SUCCESS)
            {
                vulkan::requireSuccess(result, "vkWriteSamplerDescriptorsEXT of sampler \"{}\"", label);
            }
        }
    }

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
