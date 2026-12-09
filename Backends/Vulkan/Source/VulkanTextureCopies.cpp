//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanTextureCopies.cpp
/// @brief Implements Vulkan texture copy and clear commands: buffer-texture copies, image copies and image clears.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanTextures.h"

#include <rojoRHI/RHI.h>

#include "Core/CommandLists.h"
#include "Core/Copies.h"
#include "Core/Formats.h"
#include "Core/FrameArena.h"
#include "VulkanBuffers.h"
#include "VulkanDevice.h"
#include "VulkanLists.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace rojoRHI {
    namespace {
        // VkBufferImageCopy2 shares the same texel-unit stride rules (VUID-VkBufferImageCopy2-bufferRowLength-09101,
        // VUID-VkBufferImageCopy2-bufferImageHeight-09102, VUID-VkCopyImageToBufferInfo2-bufferRowLength-09106,
        // VUID-VkCopyImageToBufferInfo2-bufferImageHeight-09107, VUID-VkCopyImageToBufferInfo2-bufferRowLength-09108).
        VkBufferImageCopy2 bufferImageRegion(VkDeviceAddress bufferBase, const VkDeviceMemoryImageCopyKHR& region)
        {
            VkBufferImageCopy2 copy{ VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2 };
            copy.bufferOffset = region.addressRange.address - bufferBase;
            copy.bufferRowLength = region.addressRowLength;
            copy.bufferImageHeight = region.addressImageHeight;
            copy.imageSubresource = region.imageSubresource;
            copy.imageOffset = region.imageOffset;
            copy.imageExtent = region.imageExtent;
            return copy;
        }

        void recordBufferToTextureRegion(
            CommandListImpl& list,
            DeviceImpl& impl,
            const vulkan::NativeTexture& texture,
            const vulkan::NativeBuffer& buffer,
            const VkDeviceMemoryImageCopyKHR& copyRegion
        )
        {
            if (impl.bufferUpload || !vulkan::isImageCopyAddressAligned(copyRegion.addressRange.address, texture.format))
            {
                const VkBufferImageCopy2 region = bufferImageRegion(buffer.address, copyRegion);
                VkCopyBufferToImageInfo2 info{ VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2 };
                info.srcBuffer = buffer.buffer;
                info.dstImage = texture.image;
                info.dstImageLayout = copyRegion.imageLayout;
                info.regionCount = 1;
                info.pRegions = &region;
                impl.vkd.vkCmdCopyBufferToImage2(list.native.commands, &info);
            }
            else
            {
                VkCopyDeviceMemoryImageInfoKHR info{ VK_STRUCTURE_TYPE_COPY_DEVICE_MEMORY_IMAGE_INFO_KHR };
                info.image = texture.image;
                info.regionCount = 1;
                info.pRegions = &copyRegion;
                impl.vkd.vkCmdCopyMemoryToImageKHR(list.native.commands, &info);
            }
            core::noteNativeCall(list.core);
        }

        void recordTextureToBufferRegion(
            CommandListImpl& list,
            DeviceImpl& impl,
            const vulkan::NativeTexture& texture,
            const vulkan::NativeBuffer& buffer,
            const VkDeviceMemoryImageCopyKHR& copyRegion
        )
        {
            // The read is vkCmdCopyImageToBuffer2: on NVIDIA driver 621.14, within one command buffer, no barrier scoped
            // to copies holds vkCmdCopyImageToMemoryKHR back behind an earlier write of its image. The address form is
            // the `ForceAddressRead` test seam's alone (vulkan-backend.md, "Recording").
            if (impl.addressRead && vulkan::isImageCopyAddressAligned(copyRegion.addressRange.address, texture.format))
            {
                VkCopyDeviceMemoryImageInfoKHR info{ VK_STRUCTURE_TYPE_COPY_DEVICE_MEMORY_IMAGE_INFO_KHR };
                info.image = texture.image;
                info.regionCount = 1;
                info.pRegions = &copyRegion;
                impl.vkd.vkCmdCopyImageToMemoryKHR(list.native.commands, &info);
            }
            else
            {
                const VkBufferImageCopy2 region = bufferImageRegion(buffer.address, copyRegion);
                VkCopyImageToBufferInfo2 info{ VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2 };
                info.srcImage = texture.image;
                info.srcImageLayout = copyRegion.imageLayout;
                info.dstBuffer = buffer.buffer;
                info.regionCount = 1;
                info.pRegions = &region;
                impl.vkd.vkCmdCopyImageToBuffer2(list.native.commands, &info);
            }
            core::noteNativeCall(list.core);
        }
    } // namespace

    void CommandList::copyBufferToTexture(Buffer src, const BufferTextureLayout& layout, Texture dst, const TextureRegion& region) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::copyBufferToTexture(list.core, src, layout, dst, region);
        DeviceImpl& impl = vulkan::deviceOf(list);
        const vulkan::NativeBuffer* buffer = vulkan::bufferPayload(*list.core.device, src);
        const vulkan::NativeTexture* texture = vulkan::texturePayload(*list.core.device, dst);
        // Every copy and clear names GENERAL, the layout of CopyDst, CopySrc and General alike.
        if (vulkan::memoryImageCopySplit(texture->format, layout, region) == vulkan::CopySplitKind::None)
        {
            const VkDeviceMemoryImageCopyKHR copyRegion = vulkan::memoryImageCopy(buffer->address, texture->format, layout, region, VK_IMAGE_LAYOUT_GENERAL);
            recordBufferToTextureRegion(list, impl, *texture, *buffer, copyRegion);
            return;
        }
        const std::vector<VkDeviceMemoryImageCopyKHR> regions =
            vulkan::splitMemoryImageCopies(buffer->address, texture->format, layout, region, VK_IMAGE_LAYOUT_GENERAL);
        for (const VkDeviceMemoryImageCopyKHR& copyRegion : regions)
        {
            recordBufferToTextureRegion(list, impl, *texture, *buffer, copyRegion);
        }
    }

    void CommandList::copyTextureToBuffer(Texture src, const TextureRegion& region, Buffer dst, const BufferTextureLayout& layout) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::copyTextureToBuffer(list.core, src, region, dst, layout);
        DeviceImpl& impl = vulkan::deviceOf(list);
        const vulkan::NativeTexture* texture = vulkan::texturePayload(*list.core.device, src);
        const vulkan::NativeBuffer* buffer = vulkan::bufferPayload(*list.core.device, dst);
        if (vulkan::memoryImageCopySplit(texture->format, layout, region) == vulkan::CopySplitKind::None)
        {
            const VkDeviceMemoryImageCopyKHR copyRegion = vulkan::memoryImageCopy(buffer->address, texture->format, layout, region, VK_IMAGE_LAYOUT_GENERAL);
            recordTextureToBufferRegion(list, impl, *texture, *buffer, copyRegion);
            return;
        }
        const std::vector<VkDeviceMemoryImageCopyKHR> regions =
            vulkan::splitMemoryImageCopies(buffer->address, texture->format, layout, region, VK_IMAGE_LAYOUT_GENERAL);
        for (const VkDeviceMemoryImageCopyKHR& copyRegion : regions)
        {
            recordTextureToBufferRegion(list, impl, *texture, *buffer, copyRegion);
        }
    }

    void CommandList::copyTexture(Texture src, const TextureRegion& srcRegion, Texture dst, const TextureRegion& dstRegion) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::copyTexture(list.core, src, srcRegion, dst, dstRegion);
        DeviceImpl& impl = vulkan::deviceOf(list);
        const vulkan::NativeTexture* source = vulkan::texturePayload(*list.core.device, src);
        const vulkan::NativeTexture* target = vulkan::texturePayload(*list.core.device, dst);
        constexpr VkImageLayout srcLayout = VK_IMAGE_LAYOUT_GENERAL;
        constexpr VkImageLayout dstLayout = VK_IMAGE_LAYOUT_GENERAL;
        if (srcRegion.extent.width != dstRegion.extent.width || srcRegion.extent.height != dstRegion.extent.height)
        {
            // A block-compressed copy between an interior region and a mip-edge region has equal block counts but
            // unequal texel extents. `vkCmdCopyImage2` takes one shared extent that cannot satisfy both images' block
            // and bounds rules at once, so copy the compressed blocks tightly through frame-arena scratch ranges sized
            // to fit one standard arena page each.
            // Both copies use VkBuffer commands because on NVIDIA driver 621.14 a copy-only memory barrier does not
            // order an address copy after a VkBuffer copy's write.
            const uint64_t maxScratchBytes = std::min(core::kFrameArenaPageBytes, list.core.device->capabilities().limits.maxAddrOffset);
            const std::vector<vulkan::BlockCopyGroup> groups = vulkan::planBlockCopyScratchGroups(source->format, srcRegion, dstRegion, maxScratchBytes);
            for (const vulkan::BlockCopyGroup& group : groups)
            {
                const core::ArenaAllocation scratch =
                    core::bumpArenaPage(*list.core.device, list.core, group.bytes, 16, vulkan::createArenaPage, list.core.device);
                const vulkan::NativeBuffer* scratchBuffer = vulkan::bufferPayload(*list.core.device, scratch.page);

                const VkBufferImageCopy2 readRegion = vulkan::tightBufferImageCopy(scratch.offset, source->aspect, group.src);
                VkCopyImageToBufferInfo2 readInfo{ VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2 };
                readInfo.srcImage = source->image;
                readInfo.srcImageLayout = srcLayout;
                readInfo.dstBuffer = scratchBuffer->buffer;
                readInfo.regionCount = 1;
                readInfo.pRegions = &readRegion;
                impl.vkd.vkCmdCopyImageToBuffer2(list.native.commands, &readInfo);
                core::noteNativeCall(list.core);

                const VkMemoryBarrier2 barrier{ .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                                .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
                                                .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
                                                .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT };
                VkDependencyInfo dependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
                dependency.memoryBarrierCount = 1;
                dependency.pMemoryBarriers = &barrier;
                impl.vkd.vkCmdPipelineBarrier2(list.native.commands, &dependency);
                core::noteNativeCall(list.core);
                ++list.core.counts.nativeBarriers;

                const VkBufferImageCopy2 writeRegion = vulkan::tightBufferImageCopy(scratch.offset, target->aspect, group.dst);
                VkCopyBufferToImageInfo2 writeInfo{ VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2 };
                writeInfo.srcBuffer = scratchBuffer->buffer;
                writeInfo.dstImage = target->image;
                writeInfo.dstImageLayout = dstLayout;
                writeInfo.regionCount = 1;
                writeInfo.pRegions = &writeRegion;
                impl.vkd.vkCmdCopyBufferToImage2(list.native.commands, &writeInfo);
                core::noteNativeCall(list.core);
            }
            return;
        }
        const VkImageCopy2 copyRegion = vulkan::imageCopy(source->format, srcRegion, dstRegion);
        VkCopyImageInfo2 info{ VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2 };
        info.srcImage = source->image;
        info.srcImageLayout = srcLayout;
        info.dstImage = target->image;
        info.dstImageLayout = dstLayout;
        info.regionCount = 1;
        info.pRegions = &copyRegion;
        impl.vkd.vkCmdCopyImage2(list.native.commands, &info);
        core::noteNativeCall(list.core);
    }

    void CommandList::clearTexture(Texture texture, const SubresourceRange& range, const ClearValue& value) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::clearTexture(list.core, texture, range, value);
        DeviceImpl& impl = vulkan::deviceOf(list);
        const vulkan::NativeTexture* target = vulkan::texturePayload(*list.core.device, texture);
        constexpr VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL;
        const VkImageSubresourceRange subresource = vulkan::subresourceRange(target->aspect, range);
        if (core::isDepthFormat(target->format))
        {
            const VkClearDepthStencilValue clear{ value.depth, value.stencil };
            impl.vkd.vkCmdClearDepthStencilImage(list.native.commands, target->image, layout, &clear, 1, &subresource);
        }
        else
        {
            const VkClearColorValue clear = vulkan::colorClearValue(target->format, value.color, value.colorUint);
            impl.vkd.vkCmdClearColorImage(list.native.commands, target->image, layout, &clear, 1, &subresource);
        }
        core::noteNativeCall(list.core);
    }
} // namespace rojoRHI
