//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Textures.h
/// @brief Declares the D3D12 texture payload, its target views and retire hook, and the geometry of texture copies.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Formats.h"
#include "Core/Records.h"
#include "D3D12Common.h"

#include <cstdint>

namespace rojoRHI::d3d12 {
    // Fixed from creation to retirement, when the retire hook frees it: recording reads it without a lock.
    struct TexturePayload
    {
        ID3D12Resource* resource = nullptr; // One reference owned.
        Com<ID3D12DescriptorHeap> targets;  // One RTV or DSV per target subresource; null for neither.
        uint32_t targetCount = 0;
        DXGI_FORMAT resourceFormat = DXGI_FORMAT_UNKNOWN;
        D3D12_CPU_DESCRIPTOR_HANDLE targetStart = {};
        uint32_t targetIncrement = 0;
        uint32_t targetLayers = 1; // Faces for cube types; 1 for a 3D texture.
        uint32_t targetDepth = 1;  // Depth slices of mip 0 for a 3D texture; 1 otherwise.
        Format format = Format::Undefined;
        bool unsignedInteger = false; // The format is an unsigned-integer one, whose clears take the integer value.
        TextureType type = TextureType::Tex2D;
        TextureUsage usage = TextureUsage::None;
        uint32_t width = 1;
        uint32_t height = 1;
        uint32_t mips = 1;
        uint32_t layers = 1; // Faces for cube types; 1 for a 3D texture.
        uint32_t depth = 1;  // Depth slices of mip 0 for a 3D texture; 1 otherwise.
        uint32_t samples = 1;
        // Subresource 0's footprint format as `GetCopyableFootprints1` reports it, read once at creation so a copy
        // never queries the device while recording.
        DXGI_FORMAT copyFormat = DXGI_FORMAT_UNKNOWN;
    };

    // `layer` is the depth slice for a 3D texture. The views are ordered by mip, then by layer or depth slice within a
    // mip. A layer or slice the mip does not have, or a texture with no target views, is an internal error.
    D3D12_CPU_DESCRIPTOR_HANDLE targetView(const TexturePayload& payload, uint32_t mip, uint32_t layer);

    enum class BufferTextureCopyDirection
    {
        ToTexture,
        ToBuffer,
    };

    struct BufferTextureCopy
    {
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint;
        uint32_t textureSubresource;
        Offset3D destination;
        D3D12_BOX sourceBox;
    };

    inline Extent3D roundCopyExtent(Extent3D extent, const core::FormatLayout& packing)
    {
        return { (extent.width + packing.blockWidth - 1) / packing.blockWidth * packing.blockWidth,
                 (extent.height + packing.blockHeight - 1) / packing.blockHeight * packing.blockHeight,
                 extent.depth };
    }

    inline D3D12_BOX copyBox(Offset3D offset, Extent3D extent)
    {
        return { offset.x, offset.y, offset.z, offset.x + extent.width, offset.y + extent.height, offset.z + extent.depth };
    }

    template<typename RecordCopy>
    void forEachBufferTextureCopy(
        const TexturePayload& texture, const BufferTextureLayout& layout, const TextureRegion& region, BufferTextureCopyDirection direction, RecordCopy&& record
    )
    {
        const core::FormatLayout packing = core::formatLayout(texture.format);
        const Extent3D extent = roundCopyExtent(region.extent, packing);
        const uint32_t heightInBlocks = extent.height / packing.blockHeight;
        const uint32_t rowsPerImage = layout.rowsPerImage != 0 ? layout.rowsPerImage : heightInBlocks;
        const uint64_t imageBytes = uint64_t{ layout.rowPitch } * rowsPerImage;
        const bool volume = texture.type == TextureType::Tex3D;
        const bool upload = direction == BufferTextureCopyDirection::ToTexture;
        const auto copy = [&](uint32_t image, uint32_t footprintHeight, uint32_t depth) {
            const uint32_t layer = region.layer + (volume ? 0 : image);
            const Offset3D textureOffset{ region.offset.x, region.offset.y, region.offset.z + (volume ? image : 0) };
            record(
                BufferTextureCopy{
                    .footprint = { layout.offset + image * imageBytes, { texture.copyFormat, extent.width, footprintHeight, depth, layout.rowPitch } },
                    .textureSubresource = region.mip + layer * texture.mips,
                    .destination = upload ? textureOffset : Offset3D{},
                    .sourceBox = copyBox(upload ? Offset3D{} : textureOffset, { extent.width, extent.height, depth }),
                }
            );
        };

        if (!volume)
        {
            for (uint32_t layer = 0; layer < region.layers; ++layer)
            {
                copy(layer, extent.height, 1);
            }
            return;
        }

        if (extent.depth == 1 || rowsPerImage == heightInBlocks)
        {
            // The 3D texture bounds the region's width and height. Rounding to whole blocks stays within the footprint limit.
            copy(0, extent.height, extent.depth);
            return;
        }

        const uint64_t paddedHeight = uint64_t{ rowsPerImage } * packing.blockHeight;
        if (paddedHeight > D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION)
        {
            for (uint32_t slice = 0; slice < extent.depth; ++slice)
            {
                copy(slice, extent.height, 1);
            }
            return;
        }

        // D3D12 bounds the whole footprint. The buffer only needs to hold the region's rows after the last slice's offset.
        const uint32_t lastSlice = extent.depth - 1;
        copy(0, static_cast<uint32_t>(paddedHeight), lastSlice);
        copy(lastSlice, extent.height, 1);
    }

    // Counts one `nativeCreateCalls` for the target heap. `context` is the DeviceImpl; a null payload, and the borrowed
    // payload of a swapchain image, are skipped. Runs under the texture pool's lock.
    void retireTexture(void* context, core::TextureRecord& record);
} // namespace rojoRHI::d3d12
