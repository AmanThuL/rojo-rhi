//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Copies.cpp
/// @brief Implements the D3D12 copy entries for buffers and textures, texture clears and kernel-dispatched buffer fills.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Device.h"

#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/HandlePool.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "D3D12Common.h"
#include "D3D12Pipelines.h"
#include "D3D12Recording.h"
#include "D3D12Resources.h"

#include <algorithm>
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

        // The payload is fixed from creation to retirement, so it is read with acquire loads and no lock.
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

namespace rojoRHI {
    namespace {
        struct ClearPath
        {
            D3D12_BARRIER_SYNC sync = D3D12_BARRIER_SYNC_NONE;
            D3D12_BARRIER_ACCESS access = D3D12_BARRIER_ACCESS_NO_ACCESS;
            D3D12_BARRIER_LAYOUT layout = D3D12_BARRIER_LAYOUT_UNDEFINED;
        };

        constexpr ClearPath kRenderTargetPath = { D3D12_BARRIER_SYNC_RENDER_TARGET, D3D12_BARRIER_ACCESS_RENDER_TARGET, D3D12_BARRIER_LAYOUT_RENDER_TARGET };

        constexpr ClearPath kDepthStencilPath = { D3D12_BARRIER_SYNC_DEPTH_STENCIL,
                                                  D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE,
                                                  D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE };

        constexpr ClearPath kUnorderedAccessPath = { D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW,
                                                     D3D12_BARRIER_ACCESS_UNORDERED_ACCESS,
                                                     D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS };

        uint32_t slicesOf(uint32_t depth, uint32_t mip)
        {
            return std::max(depth >> mip, 1u);
        }

        void transition(
            CommandListImpl& list, ID3D12Resource* resource, const D3D12_BARRIER_SUBRESOURCE_RANGE& range, const ClearPath& before, const ClearPath& after
        )
        {
            D3D12_TEXTURE_BARRIER barrier = {};
            barrier.SyncBefore = before.sync;
            barrier.SyncAfter = after.sync;
            barrier.AccessBefore = before.access;
            barrier.AccessAfter = after.access;
            barrier.LayoutBefore = before.layout;
            barrier.LayoutAfter = after.layout;
            barrier.pResource = resource;
            barrier.Subresources = range;
            barrier.Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE;
            D3D12_BARRIER_GROUP group = {};
            group.Type = D3D12_BARRIER_TYPE_TEXTURE;
            group.NumBarriers = 1;
            group.pTextureBarriers = &barrier;
            list.state.list->Barrier(1, &group);
            core::noteNativeCall(list.core);
            ++list.core.counts.nativeBarriers;
        }

        // A UAV has no cube dimension, so a cube is the 2D array of its faces; a 3D texture's view covers every depth
        // slice of the mip.
        D3D12_UNORDERED_ACCESS_VIEW_DESC clearView(const d3d12::TexturePayload& payload, uint32_t mip, const D3D12_BARRIER_SUBRESOURCE_RANGE& range)
        {
            D3D12_UNORDERED_ACCESS_VIEW_DESC view = {};
            view.Format = d3d12::viewFormat(payload.format, Format::Undefined, TextureAspect::Color, TextureUsage::Storage);
            switch (payload.type)
            {
            case TextureType::Tex1D:
            case TextureType::Tex1DArray:
                view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE1DARRAY;
                view.Texture1DArray.MipSlice = mip;
                view.Texture1DArray.FirstArraySlice = range.FirstArraySlice;
                view.Texture1DArray.ArraySize = range.NumArraySlices;
                break;
            case TextureType::Tex3D:
                view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
                view.Texture3D.MipSlice = mip;
                view.Texture3D.FirstWSlice = 0;
                view.Texture3D.WSize = slicesOf(payload.depth, mip);
                break;
            case TextureType::Tex2D:
            case TextureType::Tex2DArray:
            case TextureType::Cube:
            case TextureType::CubeArray:
                view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
                view.Texture2DArray.MipSlice = mip;
                view.Texture2DArray.FirstArraySlice = range.FirstArraySlice;
                view.Texture2DArray.ArraySize = range.NumArraySlices;
                view.Texture2DArray.PlaneSlice = 0;
                break;
            }
            return view;
        }
    } // namespace

    void CommandList::clearTexture(Texture texture, const SubresourceRange& range, const ClearValue& value) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::clearTexture(list.core, texture, range, value);
        DeviceImpl& impl = d3d12::deviceOf(list);
        d3d12::ListState& state = list.state;
        // The payload is fixed from creation to retirement, so it is read with acquire loads and no lock.
        const auto& payload = *static_cast<const d3d12::TexturePayload*>(list.core.device->pool<Texture>().native(texture));
        const QueueType type = list.core.type;
        // A Graphics list clears a render target or depth-stencil texture through the views it was created with; anything
        // else, and every texture a Compute list clears (Storage alone, VU-rojo-cmd-0061), takes an unordered-access clear.
        const bool graphics = type == QueueType::Graphics;
        const bool renderTarget = graphics && (payload.usage & TextureUsage::RenderTarget) != TextureUsage::None;
        const bool depthStencil = graphics && !renderTarget && (payload.usage & TextureUsage::DepthStencil) != TextureUsage::None;
        const ClearPath& path = renderTarget ? kRenderTargetPath : depthStencil ? kDepthStencilPath : kUnorderedAccessPath;
        // The subresources are in CopyDst (VU-rojo-cmd-0072): the clear moves them out of it and back, both planes of a
        // depth-stencil format together. A copy write runs in the copy scope alone, which the caller's barriers into and
        // out of CopyDst name too, so the bracket chains with them.
        const ClearPath copyDst = { d3d12::narrowSync(d3d12::copyStageSync(type), D3D12_BARRIER_ACCESS_COPY_DEST),
                                    D3D12_BARRIER_ACCESS_COPY_DEST,
                                    D3D12_BARRIER_LAYOUT_COPY_DEST };
        const D3D12_BARRIER_SUBRESOURCE_RANGE subresources = d3d12::rangeOf(payload, range);
        transition(list, payload.resource, subresources, copyDst, path);
        const uint32_t mipEnd = subresources.IndexOrFirstMipLevel + subresources.NumMipLevels;
        const uint32_t layerEnd = subresources.FirstArraySlice + subresources.NumArraySlices;
        const bool volume = payload.type == TextureType::Tex3D;
        // An unsigned-integer texture takes colorUint: a render target through floats the runtime converts back, exact by
        // VU-rojo-cmd-0075, and an unordered-access clear through the integers themselves.
        const bool unsignedTexture = payload.unsignedInteger;
        const FLOAT color[4] = { unsignedTexture ? static_cast<FLOAT>(value.colorUint.r) : value.color.r,
                                 unsignedTexture ? static_cast<FLOAT>(value.colorUint.g) : value.color.g,
                                 unsignedTexture ? static_cast<FLOAT>(value.colorUint.b) : value.color.b,
                                 unsignedTexture ? static_cast<FLOAT>(value.colorUint.a) : value.color.a };
        const UINT colorUint[4] = { value.colorUint.r, value.colorUint.g, value.colorUint.b, value.colorUint.a };
        if (renderTarget || depthStencil)
        {
            D3D12_CLEAR_FLAGS flags = D3D12_CLEAR_FLAG_DEPTH;
            if (core::hasStencilPlane(payload.format))
            {
                flags |= D3D12_CLEAR_FLAG_STENCIL;
            }
            for (uint32_t mip = subresources.IndexOrFirstMipLevel; mip < mipEnd; ++mip)
            {
                // A 3D texture has one view per depth slice of each mip, any other texture one per layer.
                const uint32_t first = volume ? 0 : subresources.FirstArraySlice;
                const uint32_t end = volume ? slicesOf(payload.depth, mip) : layerEnd;
                for (uint32_t layer = first; layer < end; ++layer)
                {
                    const D3D12_CPU_DESCRIPTOR_HANDLE view = d3d12::targetView(payload, mip, layer);
                    if (renderTarget)
                    {
                        state.list->ClearRenderTargetView(view, color, 0, nullptr);
                    }
                    else
                    {
                        state.list->ClearDepthStencilView(view, flags, value.depth, value.stencil, 0, nullptr);
                    }
                    core::noteNativeCall(list.core);
                }
            }
        }
        else
        {
            // ClearUnorderedAccessViewFloat and ...Uint read their view from the shader-visible heap, which must be set on the list.
            if (!state.binding.heapsSet)
            {
                d3d12::setHeaps(list);
            }
            for (uint32_t mip = subresources.IndexOrFirstMipLevel; mip < mipEnd; ++mip)
            {
                // The clear reads the view from the shader-visible heap and from its CPU-only twin.
                const d3d12::TransientSlot slot = impl.descriptors.claimTransient(state.frameSlot);
                const D3D12_UNORDERED_ACCESS_VIEW_DESC view = clearView(payload, mip, subresources);
                impl.device()->CreateUnorderedAccessView(payload.resource, nullptr, &view, slot.cpu);
                core::DeviceCounts::add(impl.core.counts().descriptorWrites);
                impl.device()->CreateUnorderedAccessView(payload.resource, nullptr, &view, slot.cpuTwin);
                core::DeviceCounts::add(impl.core.counts().descriptorWrites);
                if (unsignedTexture)
                {
                    state.list->ClearUnorderedAccessViewUint(slot.gpu, slot.cpuTwin, payload.resource, colorUint, 0, nullptr);
                }
                else
                {
                    state.list->ClearUnorderedAccessViewFloat(slot.gpu, slot.cpuTwin, payload.resource, color, 0, nullptr);
                }
                core::noteNativeCall(list.core);
            }
        }
        transition(list, payload.resource, subresources, path, copyDst);
    }
} // namespace rojoRHI

namespace rojoRHI {
    void CommandList::fillBuffer(Buffer dst, uint64_t offset, uint64_t size, uint32_t pattern) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::fillBuffer(list.core, dst, offset, size);
        DeviceImpl& impl = d3d12::deviceOf(list);
        d3d12::ListState& state = list.state;
        d3d12::Binding& binding = state.binding;
        ID3D12PipelineState* fill = impl.kernels.fill();
        // The payload is fixed from creation to retirement, so it is read with acquire loads and no lock.
        const auto& payload = *static_cast<const d3d12::BufferPayload*>(list.core.device->pool<Buffer>().native(dst));
        // A list's compute side keeps the kernel bound until a dispatch rebinds the caller's, so fills in a row bind it once.
        if (binding.computeRoot != d3d12::ComputeRoot::Kernel || binding.computePipeline != fill)
        {
            state.list->SetComputeRootSignature(impl.roots.kernel());
            core::noteNativeCall(list.core);
            state.list->SetPipelineState(fill);
            core::noteNativeCall(list.core);
            binding.computeRoot = d3d12::ComputeRoot::Kernel;
            binding.computePipeline = fill;
            // A list holds one pipeline for both sides, so the fill's replaces any graphics pipeline.
            binding.graphicsPipeline = nullptr;
            binding.graphicsDirty |= d3d12::kGraphicsPipelineDirty;
        }
        // The compute side holds the kernel root signature, so the next dispatch binds the global one and the root again.
        binding.computeRootDirty = true;
        // Each window of at most 2 GiB is a root view at its first byte, so a fill takes no descriptor.
        const uint64_t rangeEnd = offset + size;
        for (uint64_t start = offset; start < rangeEnd;)
        {
            const uint64_t windowEnd = std::min(rangeEnd, start + d3d12::kFillWindowBytes);
            const d3d12::FillConstants constants{ .pattern = pattern, .wordCount = static_cast<uint32_t>((windowEnd - start) / 4) };
            state.list->SetComputeRootUnorderedAccessView(1, payload.base + start);
            core::noteNativeCall(list.core);
            state.list->SetComputeRoot32BitConstants(0, sizeof(constants) / sizeof(uint32_t), &constants, 0);
            core::noteNativeCall(list.core);
            state.list->Dispatch(d3d12::fillGroups(constants.wordCount), 1, 1);
            core::noteNativeCall(list.core);
            start = windowEnd;
        }
    }
} // namespace rojoRHI
