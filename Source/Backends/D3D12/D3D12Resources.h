//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Resources.h
/// @brief Declares D3D12 buffers, memory, address lowering, textures, views, shader-visible heaps, formats, sparse resources and the initial-data stager.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/Records.h"
#include "D3D12Common.h"

#include <dxgiformat.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string_view>
#include <vector>

namespace rojoRHI::d3d12 {
    // `context` is the DeviceImpl; a null payload is skipped. Runs under the buffer pool's lock.
    void retireBuffer(void* context, core::BufferRecord& record);

    // `context` is the DeviceImpl; a null payload is skipped. Runs under the heap pool's lock.
    void retireHeap(void* context, core::HeapRecord& record);

    // An Upload buffer with one raw SRV. `context` is the DeviceCore, whose retire hooks' context is the DeviceImpl.
    // The arena calls it under its lock while it claims a page.
    Result<core::ArenaPage> createArenaPage(void* context, uint64_t size);
} // namespace rojoRHI::d3d12

namespace rojoRHI::d3d12 {
    // `Upload` is GPU_UPLOAD when the device reports `gpuUploadHeap`, UPLOAD otherwise.
    D3D12_HEAP_TYPE heapType(Memory memory, bool gpuUploadHeap);
} // namespace rojoRHI::d3d12

namespace rojoRHI::d3d12 {
    // A raw view holds at most 2^27 four-byte elements.
    inline constexpr uint64_t kMaxAddrOffset = (1ull << 29) - 1;

    // Fixed from creation to retirement, when the buffer's retire hook frees it.
    struct BufferPayload
    {
        ID3D12Resource* resource = nullptr; // One reference owned.
        D3D12_GPU_VIRTUAL_ADDRESS base = 0;
        uint64_t size = 0; // In bytes, as the caller asked; the resource's width is rounded up to a multiple of 4.
        uint64_t bufferBits = 0;
        uint32_t viewIndex = 0;    // The raw SRV's view-heap index: the `lo` of every address of the buffer.
        uint32_t viewCount = 0;    // 0, 1 (SRV) or 2 (SRV, then the UAV at `viewIndex + 1`).
        std::byte* host = nullptr; // Upload or Readback memory only.
    };

    // The caller has checked `offset` against the buffer and `kMaxAddrOffset`.
    Addr encodeAddr(const BufferPayload& payload, uint64_t offset);

    // As `encodeAddr`, for the buffer whose raw SRV sits at `viewIndex`; inline, for the upload path. Slot 0 of the view
    // heap is reserved, so a buffer with no raw view, whose payload keeps `viewIndex` 0, fails the first check.
    inline Addr encodeAddr(uint32_t viewIndex, uint64_t offset)
    {
        ROJORHI_INTERNAL_ASSERT(viewIndex != 0, "an address of a buffer with no raw view");
        ROJORHI_INTERNAL_ASSERT(offset < kMaxAddrOffset, "an address offset past maxAddrOffset");
        return Addr{ viewIndex, static_cast<uint32_t>(offset) };
    }

    // Whether `addr` points into the buffer whose raw SRV sits at `viewIndex`; the null address names none.
    inline bool addrInBuffer(Addr addr, uint32_t viewIndex)
    {
        return viewIndex != 0 && addr.lo == viewIndex;
    }

    // The GPU address `addr` names in the buffer whose GPU base is `base`, when `addrInBuffer` holds for it.
    inline D3D12_GPU_VIRTUAL_ADDRESS gpuAddress(D3D12_GPU_VIRTUAL_ADDRESS base, Addr addr)
    {
        return base + addr.hi;
    }

    // Maps a view-heap index to the buffer whose raw SRV sits there, so an address decodes without a lock. An entry is
    // published before the buffer's handle is returned and cleared by its retire hook before the payload is freed.
    // `publish` and `clear` take a leaf mutex no other lock is taken under; `find` is two acquire loads, no lock.
    class HeapDirectory
    {
      public:
        // `capacity` is at most `core::NativeTable::kCapacity`.
        void create(uint32_t capacity);

        void publish(uint32_t index, const BufferPayload* payload);

        void clear(uint32_t index);

        const BufferPayload* find(uint32_t index) const;

      private:
        std::unique_ptr<core::NativeTable> m_table;
        std::mutex m_mutex;
    };

    // 0 when no buffer's raw SRV sits at `addr.lo`.
    D3D12_GPU_VIRTUAL_ADDRESS rootAddress(const HeapDirectory& directory, Addr addr);
} // namespace rojoRHI::d3d12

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
        bool swapchainImage = false;
        // Set by `Swapchain::acquire` and cleared by the first Compute `Queue::submit` that notes the image.
        // Atomic because `acquire` and a Compute `submit` hold no common lock.
        std::atomic<bool> pendingAcquire = false;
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

namespace rojoRHI::d3d12 {
    // The component mapping of a stencil view: the stencil plane's value, which `DXGI_FORMAT_X32_TYPELESS_G8X24_UINT` holds
    // in its second component, is read in the first, with 0 in the second and third and 1 in the fourth.
    inline constexpr UINT kStencilMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
        D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_1,
        D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
        D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
        D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1
    );

    // A single-layer `Tex1D` or `Tex2D` view of layer 0 takes the non-array dimension, which views slice 0 of any
    // resource; of a later layer of a multi-layer resource, the array dimension with one layer. A `Cube` view of a
    // later cube is a cube array of one cube. A stencil view reads plane 1 of a depth-stencil format through
    // `kStencilMapping`.
    D3D12_SHADER_RESOURCE_VIEW_DESC shaderResourceDesc(const core::TextureRecord& texture, const TextureViewDesc& desc);

    // `desc` is a `Storage` view of one mip. A UAV has no cube dimension, so a cube view is the 2D array of its faces;
    // an sRGB format is written through its linear partner.
    D3D12_UNORDERED_ACCESS_VIEW_DESC unorderedAccessDesc(const core::TextureRecord& texture, const TextureViewDesc& desc);

    D3D12_SAMPLER_DESC samplerDesc(const SamplerDesc& desc);

    // Releases the texture reference a view slot holds; `native` is that `ID3D12Resource`, `context` the DeviceImpl.
    void retireView(void* context, void* native);
} // namespace rojoRHI::d3d12

namespace rojoRHI {
    struct DeviceImpl;
}

namespace rojoRHI::d3d12 {
    // A descriptor of a frame slot's block of the transient ring, with its twin in the CPU-only heap.
    struct TransientSlot
    {
        uint32_t index = 0;
        D3D12_GPU_DESCRIPTOR_HANDLE gpu = {};
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = {};
        D3D12_CPU_DESCRIPTOR_HANDLE cpuTwin = {};
    };

    // The resource binding tier 3 guarantee, reserved slots included.
    inline constexpr uint32_t kMinViewHeap = 1'000'000;

    // The largest view heap created, whatever the device reports.
    inline constexpr uint32_t kMaxViewHeap = 1u << 21;

    // The D3D12 `maxSamplers`.
    inline constexpr uint32_t kSamplerHeap = 2'048;

    inline constexpr uint32_t kTransientPerSlot = 1'024;

    // VU-rojo-device-0001, so the most blocks the transient ring holds.
    inline constexpr uint32_t kMaxFrameSlots = 3;

    // Slot 0 holds a null raw SRV and slot 1 a null raw UAV, so a load or a store through the zero `Addr` reaches a
    // null descriptor. The transient ring starts after them, and the view allocator reserves both as its leading block.
    inline constexpr uint32_t kHeldViewSlots = 2;

    // The portable `maxViews` floor: the least view heap less the held slots and the largest ring.
    inline constexpr uint32_t kMinViews = kMinViewHeap - kHeldViewSlots - kMaxFrameSlots * kTransientPerSlot;
    static_assert(kMinViews == 996'926, "the reference states the maxViews floor as 996,926");

    // The core's view and sampler allocators hand out these heaps' slots, so a `ViewIndex` or `SamplerIndex` is the
    // heap index a shader reads.
    class DescriptorHeaps
    {
      public:
        // The view heap holds the OPTIONS19 maximum, capped at `kMaxViewHeap`, or `kMinViewHeap` when the device does
        // not report it. The held slots and `framesInFlight` blocks of the ring, each with a CPU-only twin, are the
        // view allocator's reserved leading block, so `viewSlots` is `maxViews`, at least `kMinViews`. A reported
        // maximum below `kMinViewHeap`, or an unreported one whose heap cannot be created, is `Unsupported`, naming
        // `maxViews`.
        Result<void> create(DeviceImpl& impl);

        uint32_t viewCapacity() const;

        // The slots after the reserved leading block: the device's `maxViews`, the capacity every allocating call on
        // the view allocator takes.
        uint32_t viewSlots() const;

        uint32_t samplerCapacity() const;

        ID3D12DescriptorHeap* views() const;

        ID3D12DescriptorHeap* samplers() const;

        D3D12_CPU_DESCRIPTOR_HANDLE viewCpu(uint32_t index) const;

        D3D12_GPU_DESCRIPTOR_HANDLE viewGpu(uint32_t index) const;

        D3D12_CPU_DESCRIPTOR_HANDLE samplerCpu(uint32_t index) const;

        // One atomic increment and no lock. Claiming more than `kTransientPerSlot` in one frame slot is a library
        // limit: it logs the count and aborts, in every build.
        TransientSlot claimTransient(uint32_t frameSlot);

        // Only once the slot's frame has retired.
        void resetTransient(uint32_t frameSlot);

      private:
        Com<ID3D12DescriptorHeap> m_views;
        Com<ID3D12DescriptorHeap> m_samplers;
        Com<ID3D12DescriptorHeap> m_twins;
        D3D12_CPU_DESCRIPTOR_HANDLE m_viewCpu = {};
        D3D12_GPU_DESCRIPTOR_HANDLE m_viewGpu = {};
        D3D12_CPU_DESCRIPTOR_HANDLE m_samplerCpu = {};
        D3D12_CPU_DESCRIPTOR_HANDLE m_twinCpu = {};
        uint32_t m_viewIncrement = 0;
        uint32_t m_samplerIncrement = 0;
        uint32_t m_viewSlots = 0;
        uint32_t m_viewCapacity = 0;
        uint32_t m_ringBase = 0;
        uint32_t m_ringBlocks = 0;
        std::array<std::atomic<uint32_t>, kMaxFrameSlots> m_ringClaims = {};
    };

    // `width` is a multiple of 4. The UAV, when `writable`, follows the SRV; returns the SRV's index. Each view counts
    // one descriptor write. A view heap with no free run of the slots needed is `OutOfMemory`, naming `maxViews`.
    Result<uint32_t> createRawViews(DeviceImpl& impl, ID3D12Resource* resource, uint64_t width, bool writable);

    // One raw view reaches at most 2^27 elements, so it covers the first 512 MiB of a larger buffer.
    uint64_t rawViewElements(uint64_t width);

    // Reusable once the releasing frame retires.
    void releaseRawViews(DeviceImpl& impl, uint32_t base, uint32_t count);
} // namespace rojoRHI::d3d12

namespace rojoRHI::d3d12 {
    inline constexpr uint8_t kTextureDim1D = 1u << 0;
    inline constexpr uint8_t kTextureDim2D = 1u << 1;
    inline constexpr uint8_t kTextureDim3D = 1u << 2;
    inline constexpr uint8_t kTextureDimCube = 1u << 3;

    using TextureDimensionTable = std::array<uint8_t, 2 * core::kFormatCount>;

    constexpr size_t textureDimensionIndex(Format format, bool sampled)
    {
        return (sampled ? core::kFormatCount : 0u) + static_cast<uint32_t>(format);
    }

    DXGI_FORMAT dxgiFormat(Format format);

    // A Sampled depth texture is created in the typeless family of its depth format, so its depth and stencil planes
    // get shader views. Without relaxed casting, a format with an sRGB counterpart is created in the typeless family of
    // both, so a view can use either; with it, as itself, and `castableFormats` lists what its views may use.
    DXGI_FORMAT resourceFormat(Format format, TextureUsage usage, bool relaxedCasting);

    // `format` and its sRGB counterpart, or nothing when it has none. The span views static storage.
    std::span<const DXGI_FORMAT> castableFormats(Format format);

    // `view` is `Format::Undefined` for the texture's own. A depth aspect uses its sampleable format, a stencil aspect the
    // stencil plane of a combined format. A `Storage` view of an sRGB format uses its linear counterpart: a typed UAV
    // has no sRGB form.
    DXGI_FORMAT viewFormat(Format texture, Format view, TextureAspect aspect, TextureUsage viewUsage);

    DXGI_FORMAT dsvFormat(Format format);

    // The core's ceiling narrowed by what the device reports; a sparse format has no stencil plane and reports
    // D3D12_FORMAT_SUPPORT2_TILED. A query the runtime fails is an error, never a narrower table.
    Result<core::FormatTable> queryFormatTable(ID3D12Device12* device);

    // One `kTextureDim*` bitmask per `(format, sampled)` pair, queried on `resourceFormat`; `Format::Undefined` stays 0.
    Result<TextureDimensionTable> queryTextureDimensions(ID3D12Device12* device, bool relaxedCasting);
} // namespace rojoRHI::d3d12

namespace rojoRHI {
    struct DeviceImpl;
}

namespace rojoRHI::d3d12 {
    // The heap range starts at `heapStart` and spans `size.NumTiles` tiles, walked in the region's x, then y, then z
    // order.
    struct TileRegion
    {
        D3D12_TILED_RESOURCE_COORDINATE start = {};
        D3D12_TILE_REGION_SIZE size = {}; // A box for a texture region, a count otherwise.
        UINT heapStart = 0;               // Zero for an unmap.
    };

    // In LAYOUT_UNDEFINED, its width rounded up to whole 64 KiB tiles so the last tile maps like any other. `label`
    // names the buffer in the error of a refused creation; the caller names the resource.
    Result<Com<ID3D12Resource>> createReservedBuffer(DeviceImpl& impl, const D3D12_RESOURCE_DESC1& desc, std::string_view label);

    // In LAYOUT_UNDEFINED with the 64 KiB undefined-swizzle layout. A one-dimensional type, a 3D texture below
    // tiled-resources tier 3 and a format the device does not report sparse are `Unsupported`; a creation the runtime
    // refuses fails with its HRESULT. `label` names the texture in the error; the caller names the resource.
    Result<Com<ID3D12Resource>> createReservedTexture(
        DeviceImpl& impl, const TextureDesc& desc, const D3D12_RESOURCE_DESC1& native, std::span<const DXGI_FORMAT> castable, std::string_view label
    );

    // From `GetResourceTiling`: the D3D12_TILE_SHAPE extents, 64 KiB tiles, the first packed mip as the first tail
    // level (`mips` when no mip is packed) and the packed mips' tiles of one layer as the tail's bytes.
    TileShape readTileShape(ID3D12Device12& device, ID3D12Resource& resource, uint32_t mips);

    // One per layer. A region's layer is the box of its tiles at subresource `mip + layer * mips`; a tail's layer is
    // its packed tiles, counted from x 0 of that layer's first packed mip. Each layer's heap range follows the previous
    // layer's tiles from `heapOffset`.
    std::vector<TileRegion> tileCoordinates(const core::TextureRecord& texture, const TileMapping& mapping);

    // Its tiles counted from the tile at `bufferOffset`, the last partial tile included, from the heap tile at
    // `heapOffset`.
    TileRegion tileCoordinates(const TileMapping& mapping);
} // namespace rojoRHI::d3d12

namespace rojoRHI {
    struct DeviceImpl;
}

namespace rojoRHI::d3d12 {
    // In D3D12 subresource order.
    struct SubresourceData
    {
        std::span<const std::byte> bytes; // Empty leaves the subresource's contents undefined.
        uint64_t bytesPerRow = 0;
        uint64_t bytesPerImage = 0; // For a 3D texture.
    };

    // The upload queue, `rojorhi.upload`, is a DIRECT queue no `QueueType` names: it never runs a caller's lists and
    // never signals a caller's fence. Each upload fills a committed UPLOAD staging buffer, records the copy into the
    // stager's one allocator and list, executes it, signals the stager's fence and waits for that value before it
    // returns, so the data is complete before any work any queue submits afterwards. Uploads run one at a time under a
    // leaf mutex.
    class Stager
    {
      public:
        Result<void> create(DeviceImpl& impl);

        // `bytes` is not empty. Counts the staging buffer as one `nativeCreateCalls`, its Map and each
        // GetCompletedValue and SetEventOnCompletion of the wait as one `nativeHostCalls`, and the execution and the
        // signal as one `nativeSubmitCalls` each.
        Result<void> uploadBuffer(DeviceImpl& impl, ID3D12Resource* destination, std::span<const std::byte> bytes);

        // `destination` was created in LAYOUT_COPY_DEST. One staging buffer holds every non-empty entry, its rows
        // repacked to the footprint's 256-byte pitch, and one texture barrier then moves every subresource, empty ones
        // included, to the generic LAYOUT_SHADER_RESOURCE, which direct and compute queues accept. With every entry
        // empty it records the barrier alone. Counts and fails as `uploadBuffer` does.
        Result<void> uploadTexture(DeviceImpl& impl, ID3D12Resource* destination, std::span<const SubresourceData> subresources);

        // Waits for the last upload; returns at once when nothing was uploaded. Device teardown calls it, so it counts
        // nothing.
        void idle();

      private:
        // The caller holds `m_mutex`, and the last upload has completed.
        Result<void> reset(DeviceImpl& impl);

        // Closes the list, executes it on the upload queue, signals the next fence value and waits for it, then reports
        // a removed device. A signal that fails on a device that is not removed is logged and aborts, in every build,
        // since the list may still run. The caller holds `m_mutex` and has recorded into the list since its `Reset`.
        Result<void> submit(DeviceImpl& impl);

        std::mutex m_mutex;
        Com<ID3D12CommandQueue> m_queue;
        Com<ID3D12CommandAllocator> m_allocator;
        Com<ID3D12GraphicsCommandList9> m_list;
        Com<ID3D12Fence> m_fence;
        uint64_t m_value = 0;
    };
} // namespace rojoRHI::d3d12
