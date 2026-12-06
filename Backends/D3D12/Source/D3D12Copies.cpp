//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Copies.cpp
/// @brief Implements the D3D12 copy entries for buffer ranges and texture regions.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Device.h"

#include <rojoRHI/RHI.h>

#include "Core/CommandLists.h"
#include "Core/Copies.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/HandlePool.h"
#include "Core/Records.h"
#include "D3D12Addr.h"
#include "D3D12Common.h"
#include "D3D12ListState.h"
#include "D3D12Textures.h"

#include <cstdint>

namespace rojoRHI {
    namespace {
        D3D12_TEXTURE_COPY_LOCATION subresourceLocation(ID3D12Resource* resource, uint32_t subresource)
        {
            D3D12_TEXTURE_COPY_LOCATION location = {};
            location.pResource = resource;
            location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            location.SubresourceIndex = subresource;
            return location;
        }

        D3D12_TEXTURE_COPY_LOCATION footprintLocation(ID3D12Resource* resource, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint)
        {
            D3D12_TEXTURE_COPY_LOCATION location = {};
            location.pResource = resource;
            location.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            location.PlacedFootprint = footprint;
            return location;
        }

        // The payload is fixed from creation to retirement, so it is read with acquire loads and no lock (ADR 0041).
        const d3d12::TexturePayload& texturePayload(const core::CommandListCore& list, Texture texture)
        {
            return *static_cast<const d3d12::TexturePayload*>(list.device->pool<Texture>().native(texture));
        }

        ID3D12Resource* nativeBuffer(const core::CommandListCore& list, Buffer buffer)
        {
            return static_cast<const d3d12::BufferPayload*>(list.device->pool<Buffer>().native(buffer))->resource;
        }
    } // namespace

    void CommandList::copyBuffer(Buffer src, uint64_t srcOffset, Buffer dst, uint64_t dstOffset, uint64_t size) noexcept
    {
        CommandListImpl& impl = CommandListImpl::of(*this);
        core::CommandListCore& list = impl.core;
        core::copyBuffer(list, src, srcOffset, dst, dstOffset, size);
        impl.state.list->CopyBufferRegion(nativeBuffer(list, dst), dstOffset, nativeBuffer(list, src), srcOffset, size);
        core::noteNativeCall(list);
    }

    void CommandList::copyBufferToTexture(Buffer src, const BufferTextureLayout& layout, Texture dst, const TextureRegion& region) noexcept
    {
        CommandListImpl& impl = CommandListImpl::of(*this);
        core::CommandListCore& list = impl.core;
        core::copyBufferToTexture(list, src, layout, dst, region);
        ID3D12Resource* buffer = nativeBuffer(list, src);
        const d3d12::TexturePayload& texture = texturePayload(list, dst);
        d3d12::forEachBufferTextureCopy(texture, layout, region, d3d12::BufferTextureCopyDirection::ToTexture, [&](const d3d12::BufferTextureCopy& copy) {
            const D3D12_TEXTURE_COPY_LOCATION target = subresourceLocation(texture.resource, copy.textureSubresource);
            const D3D12_TEXTURE_COPY_LOCATION source = footprintLocation(buffer, copy.footprint);
            impl.state.list->CopyTextureRegion(&target, copy.destination.x, copy.destination.y, copy.destination.z, &source, &copy.sourceBox);
            core::noteNativeCall(list);
        });
    }

    void CommandList::copyTextureToBuffer(Texture src, const TextureRegion& region, Buffer dst, const BufferTextureLayout& layout) noexcept
    {
        CommandListImpl& impl = CommandListImpl::of(*this);
        core::CommandListCore& list = impl.core;
        core::copyTextureToBuffer(list, src, region, dst, layout);
        ID3D12Resource* buffer = nativeBuffer(list, dst);
        const d3d12::TexturePayload& texture = texturePayload(list, src);
        d3d12::forEachBufferTextureCopy(texture, layout, region, d3d12::BufferTextureCopyDirection::ToBuffer, [&](const d3d12::BufferTextureCopy& copy) {
            const D3D12_TEXTURE_COPY_LOCATION source = subresourceLocation(texture.resource, copy.textureSubresource);
            const D3D12_TEXTURE_COPY_LOCATION target = footprintLocation(buffer, copy.footprint);
            impl.state.list->CopyTextureRegion(&target, copy.destination.x, copy.destination.y, copy.destination.z, &source, &copy.sourceBox);
            core::noteNativeCall(list);
        });
    }

    void CommandList::copyTexture(Texture src, const TextureRegion& srcRegion, Texture dst, const TextureRegion& dstRegion) noexcept
    {
        CommandListImpl& impl = CommandListImpl::of(*this);
        core::CommandListCore& list = impl.core;
        core::copyTexture(list, src, srcRegion, dst, dstRegion);
        const d3d12::TexturePayload& source = texturePayload(list, src);
        const d3d12::TexturePayload& target = texturePayload(list, dst);
        const bool sourceVolume = source.type == TextureType::Tex3D;
        const bool destinationVolume = target.type == TextureType::Tex3D;
        // The regions have equal extents and layer counts, so a copy that names a 3D texture is one call over the depth.
        const bool volume = sourceVolume || destinationVolume;
        const uint32_t calls = volume ? 1 : srcRegion.layers;
        // The regions have equal extents in blocks, not in texels: a region reaching a block-compressed mip's edge may end in a
        // partial block, and the native box counts whole blocks.
        const core::FormatLayout packing = core::formatLayout(source.format);
        const D3D12_BOX box = d3d12::copyBox(srcRegion.offset, d3d12::roundCopyExtent(srcRegion.extent, packing));
        for (uint32_t layer = 0; layer < calls; ++layer)
        {
            const D3D12_TEXTURE_COPY_LOCATION from = subresourceLocation(source.resource, srcRegion.mip + (srcRegion.layer + layer) * source.mips);
            const D3D12_TEXTURE_COPY_LOCATION to = subresourceLocation(target.resource, dstRegion.mip + (dstRegion.layer + layer) * target.mips);
            impl.state.list->CopyTextureRegion(&to, dstRegion.offset.x, dstRegion.offset.y, destinationVolume ? dstRegion.offset.z : 0, &from, &box);
            core::noteNativeCall(list);
        }
    }
} // namespace rojoRHI
