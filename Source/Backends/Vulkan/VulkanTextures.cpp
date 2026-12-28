//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanTextures.cpp
/// @brief Implements Vulkan texture creation, placement requirements, layouts, descriptor helpers and the retire hook; `VulkanResources.h` declares them.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanResources.h"

#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/Memory.h"
#include "Core/Records.h"
#include "Core/Textures.h"
#include "TestSeams.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rojoRHI {
    namespace {
        template<typename T> uint64_t handleBits(T handle)
        {
            return reinterpret_cast<uint64_t>(handle);
        }

        uint64_t alignUp(uint64_t value, uint64_t alignment)
        {
            return (value + alignment - 1) / alignment * alignment;
        }

        bool hasUsage(TextureUsage usage, TextureUsage bit)
        {
            return (usage & bit) == bit;
        }

        std::string_view formatName(Format format)
        {
            const size_t index = static_cast<size_t>(format);
            const std::span<const vulkan::FormatGuarantee> formats = vulkan::formatGuarantees();
            return index == 0 || index > formats.size() ? "Undefined" : formats[index - 1].name;
        }

        std::string_view typeName(TextureType type)
        {
            switch (type)
            {
            case TextureType::Tex1D: return "Tex1D";
            case TextureType::Tex1DArray: return "Tex1DArray";
            case TextureType::Tex2D: return "Tex2D";
            case TextureType::Tex2DArray: return "Tex2DArray";
            case TextureType::Tex3D: return "Tex3D";
            case TextureType::Cube: return "Cube";
            case TextureType::CubeArray: return "CubeArray";
            }
            return "Unknown";
        }

        VkImageType imageTypeOf(TextureType type)
        {
            switch (type)
            {
            case TextureType::Tex1D:
            case TextureType::Tex1DArray: return VK_IMAGE_TYPE_1D;
            case TextureType::Tex3D: return VK_IMAGE_TYPE_3D;
            case TextureType::Tex2D:
            case TextureType::Tex2DArray:
            case TextureType::Cube:
            case TextureType::CubeArray: return VK_IMAGE_TYPE_2D;
            }
            return VK_IMAGE_TYPE_2D;
        }

        VkSampleCountFlagBits sampleCountOf(uint32_t samples)
        {
            switch (samples)
            {
            case 2: return VK_SAMPLE_COUNT_2_BIT;
            case 4: return VK_SAMPLE_COUNT_4_BIT;
            case 8: return VK_SAMPLE_COUNT_8_BIT;
            default: return VK_SAMPLE_COUNT_1_BIT;
            }
        }

        enum class ImageRefusalReason : uint8_t
        {
            FormatUnsupported,
            MaxExtent,
            MaxMipLevels,
            MaxArrayLayers,
            SampleCounts,
            MaxResourceSize,
            DriverFailure,
        };

        struct ImageRefusal
        {
            ImageRefusalReason reason;
            VkResult result = VK_SUCCESS;
            VkExtent3D maxExtent = {};
            uint64_t limit = 0;
            uint64_t size = 0;
        };

        std::optional<ImageRefusal> imageFormatRefusal(const TextureDesc& desc, const VkImageFormatProperties& properties) noexcept
        {
            if (desc.extent.width > properties.maxExtent.width || desc.extent.height > properties.maxExtent.height ||
                desc.extent.depth > properties.maxExtent.depth)
            {
                return ImageRefusal{ .reason = ImageRefusalReason::MaxExtent, .maxExtent = properties.maxExtent };
            }
            if (desc.mips > properties.maxMipLevels)
            {
                return ImageRefusal{ .reason = ImageRefusalReason::MaxMipLevels, .limit = properties.maxMipLevels };
            }
            if (desc.layers > properties.maxArrayLayers)
            {
                return ImageRefusal{ .reason = ImageRefusalReason::MaxArrayLayers, .limit = properties.maxArrayLayers };
            }
            const VkSampleCountFlagBits samples = sampleCountOf(desc.samples);
            if ((properties.sampleCounts & samples) == 0)
            {
                return ImageRefusal{ .reason = ImageRefusalReason::SampleCounts, .limit = properties.sampleCounts };
            }
            return {};
        }

        std::optional<ImageRefusal> imageResourceSizeRefusal(uint64_t size, uint64_t limit) noexcept
        {
            if (size > limit)
            {
                return ImageRefusal{ .reason = ImageRefusalReason::MaxResourceSize, .limit = limit, .size = size };
            }
            return {};
        }

        Error formatImageRefusal(const TextureDesc& desc, const ImageRefusal& refusal, std::string_view label = {})
        {
            const std::string_view format = formatName(desc.format);
            const std::string_view type = typeName(desc.type);
            Error error{ ErrorCategory::Unsupported, {} };
            switch (refusal.reason)
            {
            case ImageRefusalReason::FormatUnsupported:
                error.message = std::format("texture format {} ({}) is not supported for the requested tiling, usage and flags", format, type);
                break;
            case ImageRefusalReason::MaxExtent:
                error.message = std::format(
                    "texture format {} ({}) extent {}x{}x{} exceeds maxExtent {}x{}x{}",
                    format,
                    type,
                    desc.extent.width,
                    desc.extent.height,
                    desc.extent.depth,
                    refusal.maxExtent.width,
                    refusal.maxExtent.height,
                    refusal.maxExtent.depth
                );
                break;
            case ImageRefusalReason::MaxMipLevels:
                error.message = std::format("texture format {} ({}) {} mip levels exceed maxMipLevels {}", format, type, desc.mips, refusal.limit);
                break;
            case ImageRefusalReason::MaxArrayLayers:
                error.message = std::format("texture format {} ({}) {} array layers exceed maxArrayLayers {}", format, type, desc.layers, refusal.limit);
                break;
            case ImageRefusalReason::SampleCounts:
                error.message =
                    std::format("texture format {} ({}) {} samples are not in supported sampleCounts {:#x}", format, type, desc.samples, refusal.limit);
                break;
            case ImageRefusalReason::MaxResourceSize:
                error.message = std::format("texture format {} ({}) size {} bytes exceeds maxResourceSize {} bytes", format, type, refusal.size, refusal.limit);
                break;
            case ImageRefusalReason::DriverFailure:
                error = vulkan::failure(refusal.result, std::format("vkGetPhysicalDeviceImageFormatProperties2 for {} ({})", format, type));
                break;
            }
            if (!label.empty())
            {
                error.message = std::format("texture \"{}\": {}", label, error.message);
            }
            return error;
        }

        struct ImageRequirements
        {
            VkMemoryRequirements memory;
            bool dedicated = false;
        };

        std::expected<ImageRequirements, ImageRefusal> checkedImageRequirements(
            const DeviceImpl& impl, const TextureDesc& desc, const vulkan::ImageCreateDesc& createDesc
        ) noexcept
        {
            const VkPhysicalDeviceImageFormatInfo2 info = vulkan::imageFormatInfo(createDesc);
            VkImageFormatProperties2 formatProperties{ VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 };
            const VkResult result = impl.vki.vkGetPhysicalDeviceImageFormatProperties2(impl.physical, &info, &formatProperties);
            if (result == VK_ERROR_FORMAT_NOT_SUPPORTED)
            {
                return std::unexpected(ImageRefusal{ .reason = ImageRefusalReason::FormatUnsupported });
            }
            if (result != VK_SUCCESS)
            {
                return std::unexpected(ImageRefusal{ .reason = ImageRefusalReason::DriverFailure, .result = result });
            }
            const VkImageFormatProperties& properties = formatProperties.imageFormatProperties;
            if (const auto refusal = imageFormatRefusal(desc, properties))
            {
                return std::unexpected(*refusal);
            }
            VkDeviceImageMemoryRequirements query{ VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS };
            query.pCreateInfo = &createDesc.info;
            VkMemoryDedicatedRequirements dedicated{ VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS };
            VkMemoryRequirements2 requirements{ VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
            requirements.pNext = &dedicated;
            impl.vkd.vkGetDeviceImageMemoryRequirements(impl.device, &query, &requirements);
            const VkMemoryRequirements& memory = requirements.memoryRequirements;
            if (const auto refusal = imageResourceSizeRefusal(memory.size, properties.maxResourceSize))
            {
                return std::unexpected(*refusal);
            }
            const bool dedicatedAllocation = dedicated.prefersDedicatedAllocation == VK_TRUE || dedicated.requiresDedicatedAllocation == VK_TRUE;
            return ImageRequirements{ memory, dedicatedAllocation };
        }

        // Round up to `bufferImageGranularity` so a non-overlapping buffer and texture in one `Gpu` heap never share a page.
        PlacementRequirements placedTextureRequirements(const DeviceImpl& impl, const VkMemoryRequirements& requirements)
        {
            const uint64_t granularity = impl.floor.properties.core.properties.limits.bufferImageGranularity;
            const uint64_t alignment = std::max(requirements.alignment, granularity);
            const uint64_t size = alignUp(requirements.size, granularity);
            return PlacementRequirements{ size, alignment };
        }

        PlacementRequirements placedTextureRequirements(const DeviceImpl& impl, const TextureDesc& desc)
        {
            vulkan::ImageCreateDesc createDesc = vulkan::imageCreateDesc(desc);
            createDesc.link();
            const auto requirements = checkedImageRequirements(impl, desc, createDesc);
            return requirements ? placedTextureRequirements(impl, requirements->memory) : PlacementRequirements{ 0, 0 };
        }
    } // namespace

    namespace vulkan {
        VkImageViewCreateInfo attachmentViewInfo(
            const NativeTexture& texture, uint32_t mip, uint32_t layer, VkImageAspectFlags aspect, VkImageViewUsageCreateInfo& usage
        )
        {
            // Restrict the view's format-feature checks to attachment usage even when the image is sampled or used for
            // storage (VUID-VkImageViewCreateInfo-usage-02274, VUID-VkImageViewCreateInfo-usage-02275). A texture with
            // AttachmentRead carries input-attachment usage on the same view so one view serves both roles.
            usage = { VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
            usage.usage = (aspect & VK_IMAGE_ASPECT_COLOR_BIT) != 0 ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
            if (texture.attachmentRead)
            {
                usage.usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
            }
            VkImageViewCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
            info.pNext = &usage;
            info.image = texture.image;
            info.viewType = imageTypeOf(texture.type) == VK_IMAGE_TYPE_1D ? VK_IMAGE_VIEW_TYPE_1D : VK_IMAGE_VIEW_TYPE_2D;
            info.format = nativeFormat(texture.format);
            info.subresourceRange = { aspect, mip, 1, layer, 1 };
            return info;
        }

        void ImageCreateDesc::link()
        {
            if (hasFormatList)
            {
                formatList.viewFormatCount = static_cast<uint32_t>(viewFormats.size());
                formatList.pViewFormats = viewFormats.data();
                info.pNext = &formatList;
            }
            else
            {
                info.pNext = nullptr;
            }
        }

        VkImageLayout imageLayout(Layout layout)
        {
            switch (layout)
            {
            // Shader and copy layouts map to GENERAL on every device; attachment, Present and Undefined keep
            // their own layouts whether or not unifiedImageLayouts is enabled.
            case Layout::General:
            case Layout::ShaderRead:
            case Layout::ShaderWrite:
            case Layout::DepthStencilRead:
            case Layout::CopySrc:
            case Layout::CopyDst: return VK_IMAGE_LAYOUT_GENERAL;
            case Layout::ColorAttachment: return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            case Layout::DepthStencilWrite: return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            case Layout::Undefined: return VK_IMAGE_LAYOUT_UNDEFINED;
            case Layout::Present: return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            case Layout::AttachmentRead: return VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ;
            }
            return VK_IMAGE_LAYOUT_GENERAL;
        }

        VkImageAspectFlags imageAspect(Format format)
        {
            if (!core::isDepthFormat(format))
            {
                return VK_IMAGE_ASPECT_COLOR_BIT;
            }
            const VkImageAspectFlags depth = VK_IMAGE_ASPECT_DEPTH_BIT;
            return core::hasStencilPlane(format) ? depth | VK_IMAGE_ASPECT_STENCIL_BIT : depth;
        }

        VkClearColorValue colorClearValue(Format format, const ClearColor& color, const ClearColorUint& colorUint)
        {
            if (core::isUnsignedInteger(format))
            {
                return VkClearColorValue{ .uint32 = { colorUint.r, colorUint.g, colorUint.b, colorUint.a } };
            }
            return VkClearColorValue{ .float32 = { color.r, color.g, color.b, color.a } };
        }

        ImageCreateDesc imageCreateDesc(const TextureDesc& desc)
        {
            ImageCreateDesc out;
            const bool transient = hasUsage(desc.usage, TextureUsage::Transient);
            VkImageCreateFlags flags = 0;
            if (desc.type == TextureType::Cube || desc.type == TextureType::CubeArray)
            {
                flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
            }
            // Only sampled and storage views reinterpret between sRGB partners; attachment views and copies use the image format.
            if (hasUsage(desc.usage, TextureUsage::Sampled) || hasUsage(desc.usage, TextureUsage::Storage))
            {
                if (const Format partner = core::srgbCounterpart(desc.format); partner != Format::Undefined)
                {
                    flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
                    out.viewFormats = { nativeFormat(desc.format), nativeFormat(partner) };
                    out.hasFormatList = true;
                }
            }
            // Transient images allow only attachment usages, never transfers or format reinterpretation.
            VkImageUsageFlags usage = transient ? VkImageUsageFlags{ VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT }
                                                : VkImageUsageFlags{ VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
            if (hasUsage(desc.usage, TextureUsage::Sampled))
            {
                usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
            }
            if (hasUsage(desc.usage, TextureUsage::Storage))
            {
                usage |= VK_IMAGE_USAGE_STORAGE_BIT;
            }
            if (hasUsage(desc.usage, TextureUsage::RenderTarget))
            {
                usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            }
            if (hasUsage(desc.usage, TextureUsage::DepthStencil))
            {
                usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
            }
            if (hasUsage(desc.usage, TextureUsage::AttachmentRead))
            {
                usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
            }
            out.info.flags = flags;
            out.info.imageType = imageTypeOf(desc.type);
            out.info.format = nativeFormat(desc.format);
            out.info.extent = { desc.extent.width, desc.extent.height, desc.extent.depth };
            out.info.mipLevels = desc.mips;
            out.info.arrayLayers = desc.layers;
            out.info.samples = sampleCountOf(desc.samples);
            out.info.tiling = VK_IMAGE_TILING_OPTIMAL;
            out.info.usage = usage;
            out.info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            out.info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            return out;
        }

        VkPhysicalDeviceImageFormatInfo2 imageFormatInfo(const ImageCreateDesc& desc)
        {
            VkPhysicalDeviceImageFormatInfo2 info{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2 };
            info.pNext = desc.info.pNext;
            info.format = desc.info.format;
            info.type = desc.info.imageType;
            info.tiling = desc.info.tiling;
            info.usage = desc.info.usage;
            info.flags = desc.info.flags;
            return info;
        }

        Result<void> checkImageFormatProperties(const TextureDesc& desc, const VkImageFormatProperties& properties)
        {
            if (const auto refusal = imageFormatRefusal(desc, properties))
            {
                return std::unexpected(formatImageRefusal(desc, *refusal));
            }
            return {};
        }

        Result<void> checkImageResourceSize(const TextureDesc& desc, uint64_t size, const VkImageFormatProperties& properties)
        {
            if (const auto refusal = imageResourceSizeRefusal(size, properties.maxResourceSize))
            {
                return std::unexpected(formatImageRefusal(desc, *refusal));
            }
            return {};
        }

        VkImageSubresourceRange subresourceRange(VkImageAspectFlags aspect, const SubresourceRange& range)
        {
            return VkImageSubresourceRange{
                .aspectMask = aspect,
                .baseMipLevel = range.baseMip,
                .levelCount = range.mipCount == kAllMips ? VK_REMAINING_MIP_LEVELS : range.mipCount,
                .baseArrayLayer = range.baseLayer,
                .layerCount = range.layerCount == kAllLayers ? VK_REMAINING_ARRAY_LAYERS : range.layerCount,
            };
        }

        Result<void> createAttachmentViews(DeviceImpl& impl, const TextureDesc& desc, std::string_view label, NativeTexture& texture)
        {
            // A cube face is an attachment layer under chapter 07, which excludes 3D textures from render passes.
            if (desc.type == TextureType::Tex3D || (!hasUsage(desc.usage, TextureUsage::RenderTarget) && !hasUsage(desc.usage, TextureUsage::DepthStencil)))
            {
                return {};
            }

            texture.attachmentLayers = desc.layers;
            texture.attachmentViews = std::make_unique_for_overwrite<VkImageView[]>(size_t{ desc.mips } * desc.layers);
            core::DeviceCounts& counts = impl.core.counts();
            core::DeviceCounts::add(counts.cpuAllocations);
            const bool nameViews = impl.vki.vkSetDebugUtilsObjectNameEXT != nullptr;
            std::string viewLabel;
            if (nameViews)
            {
                constexpr std::string_view suffix = ".attachment";
                const size_t size = label.size() + suffix.size();
                if (size > viewLabel.capacity())
                {
                    // Vulkan does not normally count string allocations. Count the shared attachment label here.
                    viewLabel.reserve(size);
                    core::DeviceCounts::add(counts.cpuAllocations);
                }
                viewLabel.append(label);
                viewLabel.append(suffix);
            }
            for (uint32_t mip = 0; mip < desc.mips; ++mip)
            {
                for (uint32_t layer = 0; layer < desc.layers; ++layer)
                {
                    VkImageViewUsageCreateInfo usage;
                    const VkImageViewCreateInfo info = attachmentViewInfo(texture, mip, layer, texture.aspect, usage);
                    VkImageView view = VK_NULL_HANDLE;
                    VkResult result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
                    if (!takeAttachmentViewFailure())
                    {
                        result = impl.vkd.vkCreateImageView(impl.device, &info, nullptr, &view);
                        core::DeviceCounts::add(counts.nativeCreateCalls);
                    }
                    if (result != VK_SUCCESS)
                    {
                        return std::unexpected(failure(result, std::format("vkCreateImageView of attachment \"{}\" at mip {} layer {}", label, mip, layer)));
                    }
                    texture.attachmentViews[texture.attachmentViewCount++] = view;
                    if (nameViews)
                    {
                        setName(impl.vki, impl.device, VK_OBJECT_TYPE_IMAGE_VIEW, handleBits(view), viewLabel.c_str());
                        core::DeviceCounts::add(counts.nativeHostCalls);
                    }
                }
            }
            return {};
        }

#if !defined(ROJORHI_VULKAN_SETS)
        Result<void> createColorReadDescriptors(DeviceImpl& impl, const TextureDesc& desc, std::string_view label, NativeTexture& texture)
        {
            if (!texture.attachmentRead || texture.attachmentViewCount == 0)
            {
                return {};
            }
            const uint32_t capacity = impl.heaps.resourceLayout.colorReadSlots;
            texture.colorReadSlots = std::make_unique_for_overwrite<uint32_t[]>(texture.attachmentViewCount);
            core::DeviceCounts::add(impl.core.counts().cpuAllocations);
            for (size_t i = 0; i < texture.attachmentViewCount; ++i)
            {
                const std::optional<uint32_t> slot = impl.heaps.colorReadSlots.allocate(capacity, 0);
                if (!slot)
                {
                    return std::unexpected(Error{ ErrorCategory::OutOfMemory, std::format("the color-read descriptor range of {} slots is full", capacity) });
                }
                texture.colorReadSlots[texture.colorReadSlotCount++] = *slot;
            }
            for (uint32_t mip = 0; mip < desc.mips; ++mip)
            {
                for (uint32_t layer = 0; layer < desc.layers; ++layer)
                {
                    const uint32_t slot = colorReadSlot(texture, mip, layer);
                    if (const VkResult result = writeColorReadDescriptor(impl, slot, texture, mip, layer, label); result != VK_SUCCESS)
                    {
                        return std::unexpected(
                            failure(result, std::format("vkWriteResourceDescriptorsEXT of color-read view of \"{}\" at mip {} layer {}", label, mip, layer))
                        );
                    }
                }
            }
            return {};
        }
#endif

        void destroyNativeTexture(DeviceImpl& impl, const NativeTexture& texture)
        {
#if !defined(ROJORHI_VULKAN_SETS)
            for (size_t i = 0; i < texture.colorReadSlotCount; ++i)
            {
                impl.heaps.colorReadSlots.abandon(texture.colorReadSlots[i], 0);
            }
#endif
            for (size_t i = 0; i < texture.attachmentViewCount; ++i)
            {
                impl.vkd.vkDestroyImageView(impl.device, texture.attachmentViews[i], nullptr);
                core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            }
            impl.vkd.vkDestroyImage(impl.device, texture.image, nullptr);
            if (texture.ownsMemory)
            {
                impl.memory.free(texture.memory);
            }
        }

        Result<void> createNativeTexture(
            DeviceImpl& impl,
            const VkImageCreateInfo& info,
            const ImageRequirements& requirements,
            const core::TextureRecord& record,
            const HeapPayload* heap,
            NativeTexture& native
        )
        {
            const std::string_view label = record.label;
            native.format = record.format;
            native.type = record.type;
            native.aspect = imageAspect(record.format);
            native.attachmentRead = hasUsage(record.usage, TextureUsage::AttachmentRead);
            if (const VkResult result = impl.vkd.vkCreateImage(impl.device, &info, nullptr, &native.image); result != VK_SUCCESS)
            {
                return std::unexpected(
                    failure(result, std::format("vkCreateImage of texture \"{}\" ({}x{}x{})", label, info.extent.width, info.extent.height, info.extent.depth))
                );
            }
            setName(impl.vki, impl.device, VK_OBJECT_TYPE_IMAGE, handleBits(native.image), label);

            if (heap != nullptr)
            {
                native.memory = heap->memory;
                native.memory.offset = record.heapOffset;
                native.memory.size = requirements.memory.size;
                native.memory.host = nullptr;
                native.placed = true;
            }
            else
            {
                const MemoryRequest request{
                    .use = hasUsage(record.usage, TextureUsage::Transient) ? MemoryUse::Transient : MemoryUse::Gpu,
                    .kind = BlockKind::Image,
                    .requirements = requirements.memory,
                    .dedicated = requirements.dedicated,
                    .dedicatedImage = native.image,
                    .label = label,
                };
                Result<MemoryRange> range = impl.memory.allocate(request);
                if (!range)
                {
                    impl.vkd.vkDestroyImage(impl.device, native.image, nullptr);
                    return std::unexpected(std::move(range.error()));
                }
                native.memory = *range;
                native.ownsMemory = true;
            }

            VkBindImageMemoryInfo bind{ VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO };
            bind.image = native.image;
            bind.memory = native.memory.memory;
            bind.memoryOffset = native.memory.offset;
            if (const VkResult result = impl.vkd.vkBindImageMemory2(impl.device, 1, &bind); result != VK_SUCCESS)
            {
                destroyNativeTexture(impl, native);
                return std::unexpected(failure(result, std::format("vkBindImageMemory2 of texture \"{}\"", label)));
            }
            return {};
        }

        void retireTexture(void* context, core::TextureRecord& record)
        {
            auto* payload = static_cast<NativeTexture*>(record.native);
            if (payload == nullptr || record.swapchainImage)
            {
                record.native = nullptr;
                return;
            }
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            destroyNativeTexture(impl, *payload);
            delete payload;
            record.native = nullptr;
        }
    } // namespace vulkan

    PlacementRequirements Device::placementRequirements(const TextureDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::checkTextureRequirementsQuery(impl.core, desc);
        return placedTextureRequirements(impl, desc);
    }

    Result<Texture> Device::createTexture(const TextureDesc& desc, std::span<const TextureData> initial, Placement placement) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        std::string label = core::checkTextureCreation(impl.core, desc, initial, placement);
        vulkan::ImageCreateDesc createDesc = vulkan::imageCreateDesc(desc);
        createDesc.link();
        const auto checked = checkedImageRequirements(impl, desc, createDesc);
        if (!checked)
        {
            return std::unexpected(formatImageRefusal(desc, checked.error(), label));
        }
        const bool placed = placement.heap.bits != 0;
        const PlacementRequirements requirements = placed ? placedTextureRequirements(impl, checked->memory) : PlacementRequirements{};
        core::TextureRecord record = core::prepareCheckedTexture(impl.core, desc, initial, placement, requirements, std::move(label));
        const auto* heap = placed ? static_cast<const vulkan::HeapPayload*>(core::checkedHeap(impl.core, placement.heap).native) : nullptr;
        auto native = std::make_unique<vulkan::NativeTexture>();
        core::DeviceCounts::add(impl.core.counts().cpuAllocations);
        if (Result<void> created = vulkan::createNativeTexture(impl, createDesc.info, *checked, record, heap, *native); !created)
        {
            return std::unexpected(std::move(created.error()));
        }
        if (!initial.empty())
        {
            if (vulkan::StagerWaitOutcome uploaded = impl.stager.uploadTexture(impl, *native, desc, initial); !uploaded.result)
            {
                if (uploaded.safeToFree)
                {
                    vulkan::destroyNativeTexture(impl, *native);
                }
                return std::unexpected(std::move(uploaded.result.error()));
            }
        }
        else if (!placed && !hasUsage(desc.usage, TextureUsage::Sparse) && !hasUsage(desc.usage, TextureUsage::Transient))
        {
            // Chapter 04: a dedicated non-sparse, non-transient texture without initial data starts in GENERAL so a Copy
            // list finds it there without a barrier on another queue first; a barrier from Undefined still discards it.
            if (vulkan::StagerWaitOutcome transitioned = impl.stager.transitionImage(impl, *native, VK_IMAGE_LAYOUT_GENERAL); !transitioned.result)
            {
                if (transitioned.safeToFree)
                {
                    vulkan::destroyNativeTexture(impl, *native);
                }
                return std::unexpected(std::move(transitioned.result.error()));
            }
        }
        // Create views after staging, which can retain the image and its memory if a failed wait leaves work in flight.
        if (Result<void> created = vulkan::createAttachmentViews(impl, desc, record.label, *native); !created)
        {
            vulkan::destroyNativeTexture(impl, *native);
            return std::unexpected(std::move(created.error()));
        }
#if !defined(ROJORHI_VULKAN_SETS)
        if (Result<void> created = vulkan::createColorReadDescriptors(impl, desc, record.label, *native); !created)
        {
            vulkan::destroyNativeTexture(impl, *native);
            return std::unexpected(std::move(created.error()));
        }
#endif
        record.native = native.get();
        Result<Texture> handle = core::addTexture(impl.core, std::move(record));
        if (!handle)
        {
            vulkan::destroyNativeTexture(impl, *native);
            return handle;
        }
#if !defined(ROJORHI_VULKAN_SETS)
        // Count color-read heap descriptors only once the texture is published, so any creation failure leaves descriptorWrites unchanged.
        if (native->colorReadSlotCount != 0)
        {
            core::DeviceCounts::add(impl.core.counts().descriptorWrites, native->colorReadSlotCount);
        }
#endif
        // The pool's record owns the payload now; the retire hook frees it.
        (void)native.release();
        return handle;
    }

    void Device::destroy(Texture texture) noexcept
    {
        core::destroyTexture(DeviceImpl::of(*this).core, texture);
    }
} // namespace rojoRHI
