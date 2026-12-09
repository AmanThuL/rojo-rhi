//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanTextures.h
/// @brief Declares Vulkan texture payloads, pure layout/descriptor/copy mapping helpers and the texture retire hook.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/Records.h"
#include "VulkanApi.h"
#include "VulkanMemory.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace rojoRHI::vulkan {
    struct ListNative;

    // The image, memory and attachment views are fixed once the texture is published and stay live until retirement.
    struct NativeTexture
    {
        VkImage image = VK_NULL_HANDLE;
        Format format = Format::Undefined;
        TextureType type = TextureType::Tex2D;
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        MemoryRange memory;
        bool ownsMemory = false; // False for a texture placed in a heap or owned by a swapchain.
        bool placed = false;     // True for a texture placed in a caller's heap, whose bytes may alias earlier resources.
        bool swapchainImage = false;
        std::unique_ptr<VkImageView[]> attachmentViews;
        uint32_t attachmentLayers = 0;
        // Only the initialized prefix is destroyed if view creation fails partway through.
        size_t attachmentViewCount = 0;
    };

    // The `VkImageCreateInfo` and optional `VkImageFormatListCreateInfo` for a `TextureDesc`. Call `link()` before
    // passing `&info` to Vulkan; never copy a linked instance.
    struct ImageCreateDesc
    {
        VkImageCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        VkImageFormatListCreateInfo formatList{ VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
        std::array<VkFormat, 2> viewFormats = {};
        bool hasFormatList = false;

        void link();
    };

    // Maps `Layout` to `VkImageLayout`. On every device, `ColorAttachment`, `DepthStencilWrite`, `Present` and
    // `Undefined` keep their own layouts and the other six lower to `VK_IMAGE_LAYOUT_GENERAL` (ADR 0061).
    VkImageLayout imageLayout(Layout layout);

    // `COLOR` for color formats, `DEPTH` for `D32Float`, `DEPTH | STENCIL` for `D32FloatS8`.
    VkImageAspectFlags imageAspect(Format format);

    VkClearColorValue colorClearValue(Format format, const ClearColor& color, const ClearColorUint& colorUint);

    // Maps `desc` to an unlinked `VkImageCreateInfo` (with `MUTABLE_FORMAT` and a two-format list for sRGB pairs).
    ImageCreateDesc imageCreateDesc(const TextureDesc& desc);

    // Builds the `VkPhysicalDeviceImageFormatInfo2` matching a linked `ImageCreateDesc`.
    VkPhysicalDeviceImageFormatInfo2 imageFormatInfo(const ImageCreateDesc& desc);

    // Checks the description limits reported by `vkGetPhysicalDeviceImageFormatProperties2`, returning
    // `ErrorCategory::Unsupported` naming the format, type and failing property when a limit is exceeded.
    Result<void> checkImageFormatProperties(const TextureDesc& desc, const VkImageFormatProperties& properties);

    // Checks the native memory requirement in bytes against `maxResourceSize`.
    Result<void> checkImageResourceSize(const TextureDesc& desc, uint64_t size, const VkImageFormatProperties& properties);

    // Translates `SubresourceRange`, mapping `kAllMips` and `kAllLayers` to Vulkan's remaining-subresource sentinels.
    VkImageSubresourceRange subresourceRange(VkImageAspectFlags aspect, const SubresourceRange& range);

    // Appends the image barrier and collects any prerequisite placed-discard availability barrier in `batch.aliasing`.
    void appendTextureBarrier(const TextureBarrier& barrier, const NativeTexture& texture, ListNative& batch);

    // VUID-VkCopyDeviceMemoryImageInfoKHR-image-13029 requires texel-block alignment on the absolute address, and
    // VUID-VkCopyDeviceMemoryImageInfoKHR-image-13031 requires a multiple of 4 for depth formats.
    inline bool isImageCopyAddressAligned(VkDeviceAddress address, Format format)
    {
        const uint64_t blockBytes = core::formatLayout(format).blockBytes;
        return blockBytes != 0 && address % blockBytes == 0 && (!core::isDepthFormat(format) || address % 4 == 0);
    }

    // Whether a buffer-texture copy fits in one native copy or must split to stay within Vulkan's stride limits
    // (VUID-VkCopyDeviceMemoryImageInfoKHR-addressRowLength-09108, VUID-VkCopyImageToBufferInfo2-bufferRowLength-09108
    // and uint32_t image height).
    enum class CopySplitKind : uint8_t
    {
        None,
        PerImage,
        PerRow,
    };

    CopySplitKind memoryImageCopySplit(Format format, const BufferTextureLayout& layout, const TextureRegion& region);

    // Builds the `VkDeviceMemoryImageCopyKHR` region for `copyBufferToTexture` or `copyTextureToBuffer`.
    // `bufferAddress` is the base GPU address of the buffer; `layout.offset` is added to it and `addressRange.size`
    // spans from `layout.offset` through the last accessed texel block. Row length and image height are in texels.
    VkDeviceMemoryImageCopyKHR memoryImageCopy(
        VkDeviceAddress bufferAddress, Format format, const BufferTextureLayout& layout, const TextureRegion& region, VkImageLayout layoutInCommand
    );

    // Splits a buffer-texture copy whose row stride or image height exceeds Vulkan's representable limits into
    // per-block-row or per-image `VkDeviceMemoryImageCopyKHR` regions.
    std::vector<VkDeviceMemoryImageCopyKHR> splitMemoryImageCopies(
        VkDeviceAddress bufferAddress, Format format, const BufferTextureLayout& layout, const TextureRegion& region, VkImageLayout layoutInCommand
    );

    // One scratch-staged slice of a block-compressed mip-edge `copyTexture` whose tightly packed bytes fit one page.
    struct BlockCopyGroup
    {
        TextureRegion src;
        TextureRegion dst;
        uint64_t bytes = 0;
    };

    std::vector<BlockCopyGroup> planBlockCopyScratchGroups(
        Format format, const TextureRegion& srcRegion, const TextureRegion& dstRegion, uint64_t maxGroupBytes
    );

    // Tightly packed buffer-image copy region for a scratch range at `bufferOffset`.
    VkBufferImageCopy2 tightBufferImageCopy(uint64_t bufferOffset, VkImageAspectFlags aspect, const TextureRegion& region);

    // Builds the `VkImageCopy2` region for `copyTexture` when source and destination have equal texel extents.
    VkImageCopy2 imageCopy(Format format, const TextureRegion& srcRegion, const TextureRegion& dstRegion);

    inline const NativeTexture* texturePayload(core::DeviceCore& core, Texture texture)
    {
        return static_cast<const NativeTexture*>(core.pool<Texture>().native(texture));
    }

    VkImageViewCreateInfo attachmentViewInfo(
        const NativeTexture& texture, uint32_t mip, uint32_t layer, VkImageAspectFlags aspect, VkImageViewUsageCreateInfo& usage
    );

    inline VkImageView attachmentView(const NativeTexture& texture, uint32_t mip, uint32_t layer)
    {
        return texture.attachmentViews[size_t{ mip } * texture.attachmentLayers + layer];
    }

    // `context` is the DeviceImpl; a null payload or swapchain image is skipped. Runs under the texture pool's lock.
    void retireTexture(void* context, core::TextureRecord& record);
} // namespace rojoRHI::vulkan
