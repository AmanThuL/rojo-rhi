//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanTextureCopies.cpp
/// @brief Implements Vulkan texture copy planning, buffer-texture copies, image copies and image clears; `VulkanResources.h` declares the helpers.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanResources.h"

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/Recording.h"
#include "VulkanDevice.h"
#include "VulkanRecording.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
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

#if defined(ROJORHI_VULKAN_SETS)
        // Both copies name the block's buffer, so their offsets are from its base: the range's offset, a multiple of 16,
        // plus `BufferTextureLayout::offset`, a multiple of 512, keeps every texel-block and four-byte rule.
        void recordBufferToTextureRegion(
            CommandListImpl& list,
            DeviceImpl& impl,
            const vulkan::NativeTexture& texture,
            const vulkan::NativeBuffer& buffer,
            const VkDeviceMemoryImageCopyKHR& copyRegion
        )
        {
            const VkBufferImageCopy2 region = bufferImageRegion(buffer.address - buffer.offset, copyRegion);
            VkCopyBufferToImageInfo2 info{ VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2 };
            info.srcBuffer = buffer.buffer;
            info.dstImage = texture.image;
            info.dstImageLayout = copyRegion.imageLayout;
            info.regionCount = 1;
            info.pRegions = &region;
            impl.vkd.vkCmdCopyBufferToImage2(list.native.commands, &info);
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
            const VkBufferImageCopy2 region = bufferImageRegion(buffer.address - buffer.offset, copyRegion);
            VkCopyImageToBufferInfo2 info{ VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2 };
            info.srcImage = texture.image;
            info.srcImageLayout = copyRegion.imageLayout;
            info.dstBuffer = buffer.buffer;
            info.regionCount = 1;
            info.pRegions = &region;
            impl.vkd.vkCmdCopyImageToBuffer2(list.native.commands, &info);
            core::noteNativeCall(list.core);
        }
#else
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
            // the `ForceAddressRead` test seam's alone.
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
#endif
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

#if defined(ROJORHI_VULKAN_SETS)
                // The page is a range of its block's buffer, which both copies name.
                const VkBufferImageCopy2 readRegion = vulkan::tightBufferImageCopy(scratchBuffer->offset + scratch.offset, source->aspect, group.src);
#else
                const VkBufferImageCopy2 readRegion = vulkan::tightBufferImageCopy(scratch.offset, source->aspect, group.src);
#endif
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

#if defined(ROJORHI_VULKAN_SETS)
                const VkBufferImageCopy2 writeRegion = vulkan::tightBufferImageCopy(scratchBuffer->offset + scratch.offset, target->aspect, group.dst);
#else
                const VkBufferImageCopy2 writeRegion = vulkan::tightBufferImageCopy(scratch.offset, target->aspect, group.dst);
#endif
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

    namespace {
        // VUID-VkCopyDeviceMemoryImageInfoKHR-addressRowLength-09108 and
        // VUID-VkCopyImageToBufferInfo2-bufferRowLength-09108: row stride in bytes cannot exceed 2^31 - 1.
        // Both VkDeviceMemoryImageCopyKHR::addressImageHeight and VkBufferImageCopy2::bufferImageHeight are uint32_t.
        constexpr uint64_t kMaxRowStrideBytes = 0x7FFF'FFFFull;

        uint64_t divCeil(uint64_t value, uint64_t divisor)
        {
            return (value + divisor - 1) / divisor;
        }
    } // namespace

    namespace vulkan {
        CopySplitKind memoryImageCopySplit(Format format, const BufferTextureLayout& layout, const TextureRegion& region)
        {
            const core::FormatLayout block = core::formatLayout(format);
            const uint64_t heightBlocks = divCeil(region.extent.height, block.blockHeight);
            const uint64_t images = uint64_t{ region.extent.depth } * region.layers;
            if (!(heightBlocks == 1 && images == 1))
            {
                const uint64_t rowLength = (uint64_t{ layout.rowPitch } / block.blockBytes) * block.blockWidth;
                const uint64_t rowStrideBytes = (rowLength / block.blockWidth) * block.blockBytes;
                if (rowLength > std::numeric_limits<uint32_t>::max() || rowStrideBytes > kMaxRowStrideBytes)
                {
                    return CopySplitKind::PerRow;
                }
            }
            if (images > 1 && layout.rowsPerImage != 0)
            {
                const uint64_t imageHeight = uint64_t{ layout.rowsPerImage } * block.blockHeight;
                if (imageHeight > std::numeric_limits<uint32_t>::max())
                {
                    return CopySplitKind::PerImage;
                }
            }
            return CopySplitKind::None;
        }

        VkDeviceMemoryImageCopyKHR memoryImageCopy(
            VkDeviceAddress bufferAddress, Format format, const BufferTextureLayout& layout, const TextureRegion& region, VkImageLayout layoutInCommand
        )
        {
            const core::FormatLayout block = core::formatLayout(format);
            const uint64_t widthBlocks = divCeil(region.extent.width, block.blockWidth);
            const uint64_t heightBlocks = divCeil(region.extent.height, block.blockHeight);
            const uint64_t rowsPerImage = layout.rowsPerImage != 0 ? uint64_t{ layout.rowsPerImage } : heightBlocks;
            const uint64_t images = uint64_t{ region.extent.depth } * region.layers;
            const uint64_t imageBytes = uint64_t{ layout.rowPitch } * rowsPerImage;
            const uint64_t spanBytes = (images - 1) * imageBytes + (heightBlocks - 1) * layout.rowPitch + widthBlocks * block.blockBytes;

            const uint64_t rowLength = (heightBlocks == 1 && images == 1) ? 0 : (uint64_t{ layout.rowPitch } / block.blockBytes) * block.blockWidth;
            const uint64_t imageHeight = (images == 1 || layout.rowsPerImage == 0) ? 0 : uint64_t{ layout.rowsPerImage } * block.blockHeight;

            VkDeviceMemoryImageCopyKHR copy{ VK_STRUCTURE_TYPE_DEVICE_MEMORY_IMAGE_COPY_KHR };
            copy.addressRange = { bufferAddress + layout.offset, spanBytes };
            copy.addressFlags = kBufferRangeFlags;
            copy.addressRowLength = static_cast<uint32_t>(rowLength);
            copy.addressImageHeight = static_cast<uint32_t>(imageHeight);
            copy.imageSubresource = { imageAspect(format), region.mip, region.layer, region.layers };
            copy.imageLayout = layoutInCommand;
            copy.imageOffset = { static_cast<int32_t>(region.offset.x), static_cast<int32_t>(region.offset.y), static_cast<int32_t>(region.offset.z) };
            copy.imageExtent = { region.extent.width, region.extent.height, region.extent.depth };
            return copy;
        }

        std::vector<VkDeviceMemoryImageCopyKHR> splitMemoryImageCopies(
            VkDeviceAddress bufferAddress, Format format, const BufferTextureLayout& layout, const TextureRegion& region, VkImageLayout layoutInCommand
        )
        {
            const CopySplitKind split = memoryImageCopySplit(format, layout, region);
            if (split == CopySplitKind::None)
            {
                return { memoryImageCopy(bufferAddress, format, layout, region, layoutInCommand) };
            }
            const core::FormatLayout block = core::formatLayout(format);
            const uint64_t widthBlocks = divCeil(region.extent.width, block.blockWidth);
            const uint64_t heightBlocks = divCeil(region.extent.height, block.blockHeight);
            const uint64_t rowsPerImage = layout.rowsPerImage != 0 ? uint64_t{ layout.rowsPerImage } : heightBlocks;
            const uint64_t imageBytes = uint64_t{ layout.rowPitch } * rowsPerImage;
            const uint64_t rowBytes = widthBlocks * block.blockBytes;
            const VkImageAspectFlags aspect = imageAspect(format);
            std::vector<VkDeviceMemoryImageCopyKHR> regions;

            if (split == CopySplitKind::PerRow)
            {
                regions.reserve(static_cast<size_t>(uint64_t{ region.layers } * region.extent.depth * heightBlocks));
                for (uint32_t layerOffset = 0; layerOffset < region.layers; ++layerOffset)
                {
                    for (uint32_t depthOffset = 0; depthOffset < region.extent.depth; ++depthOffset)
                    {
                        const uint64_t imageIndex = uint64_t{ layerOffset } * region.extent.depth + depthOffset;
                        for (uint64_t blockRow = 0; blockRow < heightBlocks; ++blockRow)
                        {
                            const uint64_t texelY = blockRow * block.blockHeight;
                            const uint32_t rowTexelHeight = static_cast<uint32_t>(std::min<uint64_t>(block.blockHeight, region.extent.height - texelY));
                            const uint64_t rowOffset = layout.offset + imageIndex * imageBytes + blockRow * layout.rowPitch;
                            VkDeviceMemoryImageCopyKHR copy{ VK_STRUCTURE_TYPE_DEVICE_MEMORY_IMAGE_COPY_KHR };
                            copy.addressRange = { bufferAddress + rowOffset, rowBytes };
                            copy.addressFlags = kBufferRangeFlags;
                            copy.addressRowLength = 0;
                            copy.addressImageHeight = 0;
                            copy.imageSubresource = { aspect, region.mip, region.layer + layerOffset, 1 };
                            copy.imageLayout = layoutInCommand;
                            copy.imageOffset = { static_cast<int32_t>(region.offset.x),
                                                 static_cast<int32_t>(region.offset.y + texelY),
                                                 static_cast<int32_t>(region.offset.z + depthOffset) };
                            copy.imageExtent = { region.extent.width, rowTexelHeight, 1 };
                            regions.push_back(copy);
                        }
                    }
                }
                return regions;
            }

            // PerImage: only the image height exceeds UINT32_MAX, so emit one copy per slice or layer.
            regions.reserve(static_cast<size_t>(uint64_t{ region.layers } * region.extent.depth));
            for (uint32_t layerOffset = 0; layerOffset < region.layers; ++layerOffset)
            {
                for (uint32_t depthOffset = 0; depthOffset < region.extent.depth; ++depthOffset)
                {
                    const uint64_t imageIndex = uint64_t{ layerOffset } * region.extent.depth + depthOffset;
                    const BufferTextureLayout subLayout{
                        .offset = layout.offset + imageIndex * imageBytes,
                        .rowPitch = layout.rowPitch,
                        .rowsPerImage = 0,
                    };
                    const TextureRegion subRegion{
                        .mip = region.mip,
                        .layer = region.layer + layerOffset,
                        .layers = 1,
                        .offset = { region.offset.x, region.offset.y, region.offset.z + depthOffset },
                        .extent = { region.extent.width, region.extent.height, 1 },
                    };
                    regions.push_back(memoryImageCopy(bufferAddress, format, subLayout, subRegion, layoutInCommand));
                }
            }
            return regions;
        }

        std::vector<BlockCopyGroup> planBlockCopyScratchGroups(
            Format format, const TextureRegion& srcRegion, const TextureRegion& dstRegion, uint64_t maxGroupBytes
        )
        {
            const core::FormatLayout block = core::formatLayout(format);
            const uint64_t blocksWide = divCeil(srcRegion.extent.width, block.blockWidth);
            const uint64_t blocksHigh = divCeil(srcRegion.extent.height, block.blockHeight);
            const uint64_t rowBytes = blocksWide * block.blockBytes;
            const uint64_t sliceBytes = rowBytes * blocksHigh;
            const uint64_t totalBytes = sliceBytes * srcRegion.extent.depth * srcRegion.layers;
            if (totalBytes <= maxGroupBytes)
            {
                return { BlockCopyGroup{ srcRegion, dstRegion, totalBytes } };
            }

            std::vector<BlockCopyGroup> groups;
            if (sliceBytes <= maxGroupBytes && srcRegion.extent.depth == 1 && srcRegion.layers > 1)
            {
                const uint32_t layersPerGroup = static_cast<uint32_t>(std::max<uint64_t>(1, maxGroupBytes / sliceBytes));
                for (uint32_t layerOffset = 0; layerOffset < srcRegion.layers; layerOffset += layersPerGroup)
                {
                    const uint32_t count = std::min(layersPerGroup, srcRegion.layers - layerOffset);
                    TextureRegion src = srcRegion;
                    src.layer += layerOffset;
                    src.layers = count;
                    TextureRegion dst = dstRegion;
                    dst.layer += layerOffset;
                    dst.layers = count;
                    groups.push_back(BlockCopyGroup{ src, dst, sliceBytes * count });
                }
                return groups;
            }
            if (sliceBytes <= maxGroupBytes && srcRegion.layers == 1 && srcRegion.extent.depth > 1)
            {
                const uint32_t slicesPerGroup = static_cast<uint32_t>(std::max<uint64_t>(1, maxGroupBytes / sliceBytes));
                for (uint32_t depthOffset = 0; depthOffset < srcRegion.extent.depth; depthOffset += slicesPerGroup)
                {
                    const uint32_t count = std::min(slicesPerGroup, srcRegion.extent.depth - depthOffset);
                    TextureRegion src = srcRegion;
                    src.offset.z += depthOffset;
                    src.extent.depth = count;
                    TextureRegion dst = dstRegion;
                    dst.offset.z += depthOffset;
                    dst.extent.depth = count;
                    groups.push_back(BlockCopyGroup{ src, dst, sliceBytes * count });
                }
                return groups;
            }

            const uint64_t rowsPerGroup = std::max<uint64_t>(1, maxGroupBytes / rowBytes);
            for (uint32_t layerOffset = 0; layerOffset < srcRegion.layers; ++layerOffset)
            {
                for (uint32_t depthOffset = 0; depthOffset < srcRegion.extent.depth; ++depthOffset)
                {
                    for (uint64_t blockRow = 0; blockRow < blocksHigh; blockRow += rowsPerGroup)
                    {
                        const uint64_t rows = std::min(rowsPerGroup, blocksHigh - blockRow);
                        const uint64_t texelY = blockRow * block.blockHeight;
                        const uint32_t srcHeight = static_cast<uint32_t>(std::min<uint64_t>(rows * block.blockHeight, srcRegion.extent.height - texelY));
                        const uint32_t dstHeight = static_cast<uint32_t>(std::min<uint64_t>(rows * block.blockHeight, dstRegion.extent.height - texelY));
                        const TextureRegion src{
                            .mip = srcRegion.mip,
                            .layer = srcRegion.layer + layerOffset,
                            .layers = 1,
                            .offset = { srcRegion.offset.x, static_cast<uint32_t>(srcRegion.offset.y + texelY), srcRegion.offset.z + depthOffset },
                            .extent = { srcRegion.extent.width, srcHeight, 1 },
                        };
                        const TextureRegion dst{
                            .mip = dstRegion.mip,
                            .layer = dstRegion.layer + layerOffset,
                            .layers = 1,
                            .offset = { dstRegion.offset.x, static_cast<uint32_t>(dstRegion.offset.y + texelY), dstRegion.offset.z + depthOffset },
                            .extent = { dstRegion.extent.width, dstHeight, 1 },
                        };
                        groups.push_back(BlockCopyGroup{ src, dst, rowBytes * rows });
                    }
                }
            }
            return groups;
        }

        VkBufferImageCopy2 tightBufferImageCopy(uint64_t bufferOffset, VkImageAspectFlags aspect, const TextureRegion& region)
        {
            VkBufferImageCopy2 copy{ VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2 };
            copy.bufferOffset = bufferOffset;
            copy.bufferRowLength = 0;
            copy.bufferImageHeight = 0;
            copy.imageSubresource = { aspect, region.mip, region.layer, region.layers };
            copy.imageOffset = { static_cast<int32_t>(region.offset.x), static_cast<int32_t>(region.offset.y), static_cast<int32_t>(region.offset.z) };
            copy.imageExtent = { region.extent.width, region.extent.height, region.extent.depth };
            return copy;
        }

        VkImageCopy2 imageCopy(Format format, const TextureRegion& srcRegion, const TextureRegion& dstRegion)
        {
            const VkImageAspectFlags aspect = imageAspect(format);
            VkImageCopy2 copy{ VK_STRUCTURE_TYPE_IMAGE_COPY_2 };
            copy.srcSubresource = { aspect, srcRegion.mip, srcRegion.layer, srcRegion.layers };
            copy.srcOffset = { static_cast<int32_t>(srcRegion.offset.x), static_cast<int32_t>(srcRegion.offset.y), static_cast<int32_t>(srcRegion.offset.z) };
            copy.dstSubresource = { aspect, dstRegion.mip, dstRegion.layer, dstRegion.layers };
            copy.dstOffset = { static_cast<int32_t>(dstRegion.offset.x), static_cast<int32_t>(dstRegion.offset.y), static_cast<int32_t>(dstRegion.offset.z) };
            copy.extent = { srcRegion.extent.width, srcRegion.extent.height, srcRegion.extent.depth };
            return copy;
        }
    } // namespace vulkan
} // namespace rojoRHI
