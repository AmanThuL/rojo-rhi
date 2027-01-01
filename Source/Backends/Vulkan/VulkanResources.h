//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanResources.h
/// @brief Declares Vulkan memory allocation, address mapping, buffers, heaps, textures, descriptor heaps, views and the stager.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/Memory.h"
#include "Core/Records.h"
#if !defined(ROJORHI_VULKAN_SETS)
#include "Core/SlotAllocator.h"
#endif
#include "VulkanApi.h"
#include "VulkanCommon.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <vector>

namespace rojoRHI::vulkan {
    // What a placement is for. A frame-arena page is `Upload` memory that prefers the BAR type even where the BAR heap is
    // small, since its pages are few and written every frame; a descriptor heap is placed as a page is, since the device
    // has two and the GPU reads them at every dispatch and draw. `Transient` backs only transient images with dedicated
    // lazily allocated memory and falls back to `Gpu` when none is accepted or allocation fails for want of memory.
    enum class MemoryUse : uint8_t
    {
        Gpu,
        Upload,
        Readback,
        ArenaPage,
        DescriptorHeap,
        Transient,
    };

    // Buffers and optimal images never share a block, so `bufferImageGranularity` never applies inside one.
    enum class BlockKind : uint8_t
    {
        Buffer,
        Image,
    };

    // The heap that holds the device's own memory: the largest `DEVICE_LOCAL` heap, the first of equal size.
    uint32_t largestDeviceLocalHeap(const VkPhysicalDeviceMemoryProperties& properties);

    // A coherent `DEVICE_LOCAL | HOST_VISIBLE` type on the largest device-local heap: resizable BAR, or unified memory.
    // A BAR window on a smaller heap, 224 MiB without resizable BAR, does not count.
    bool uploadInDeviceMemory(const VkPhysicalDeviceMemoryProperties& properties);

    // Whether the device exposes a lazily allocated memory type that transient attachments may choose.
    bool hasMemorylessAttachments(const VkPhysicalDeviceMemoryProperties& properties);

    // The memory types `use` may take within `memoryTypeBits`, most preferred first; empty when none. Only coherent
    // types are chosen for host-visible uses, since the interface has no flush or invalidate hook, and no type is
    // protected or AMD device-coherent; lazily allocated types are returned only for `Transient`. `smallBar` places
    // `Upload` as on a device whose BAR window is small, whatever `uploadInDeviceMemory` says: system memory first, the
    // BAR type last.
    //
    // | Use | Order |
    // |---|---|
    // | Gpu | `DEVICE_LOCAL` and not host-visible, then any `DEVICE_LOCAL` |
    // | Upload | the coherent BAR type on the largest device-local heap (unless `smallBar`), then coherent host-visible types not device-local, uncached first,
    // then any coherent host-visible type | | Readback | coherent and cached, then coherent; not device-local first within each | | ArenaPage | any coherent
    // `DEVICE_LOCAL \| HOST_VISIBLE` type, then as `Upload` | | DescriptorHeap | as `ArenaPage` |
    // | Transient | `DEVICE_LOCAL \| LAZILY_ALLOCATED`, then `LAZILY_ALLOCATED` |
    //
    // Within a step, types on larger heaps come first, then lower type indices.
    std::vector<uint32_t> chooseMemoryTypes(const VkPhysicalDeviceMemoryProperties& properties, MemoryUse use, uint32_t memoryTypeBits, bool smallBar);

    // The size of one block on a heap of `heapSize` bytes: the smaller of 256 MiB and an eighth of the heap, rounded
    // down to 64 KiB.
    uint64_t blockSize(uint64_t heapSize);

    // The free ranges of one block, in offset order, neighbours merged. Placement is best fit: the smallest free range
    // that holds the aligned request, the lowest offset of equal ones.
    class RangeList
    {
      public:
        explicit RangeList(uint64_t size);

        // `alignment` is a power of two. The offset is aligned; the range taken is exactly `size` bytes from it, and
        // the bytes skipped to align it stay free.
        std::optional<uint64_t> allocate(uint64_t size, uint64_t alignment);

        // `offset` and `size` are a range `allocate` returned and not yet freed.
        void free(uint64_t offset, uint64_t size);

        bool empty() const; // No range is allocated.
        uint64_t freeBytes() const;
        size_t freeRanges() const;

      private:
        uint64_t m_size = 0;
        uint64_t m_free = 0;
        std::map<uint64_t, uint64_t> m_ranges; // Offset to size.
    };

    // One native allocation, mapped once when its type is host-visible.
    struct NativeAllocation
    {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        std::byte* host = nullptr;
    };

    struct NativeRequest
    {
        uint32_t type = 0;
        uint64_t size = 0;
        VkBuffer dedicatedBuffer = VK_NULL_HANDLE; // A dedicated buffer allocation's buffer, linked as dedicated.
        VkImage dedicatedImage = VK_NULL_HANDLE;   // A dedicated image allocation's image, linked as dedicated.
        bool deviceAddress = false;                // VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT.
        bool map = false;                          // Mapped whole, once.
        std::string_view label;
#if defined(ROJORHI_VULKAN_SETS)
        uint64_t singleBufferSize = 0; // An allocation for one buffer's range alone: that buffer's size, else 0.
#endif
    };

    // The native calls the suballocator makes, so the cases can run it on the CPU. Each is free-threaded.
    struct NativeMemory
    {
        void* context = nullptr;
        // An error only from the native result.
        Result<NativeAllocation> (*allocate)(void* context, const NativeRequest& request) = nullptr;
        // Unmaps a mapped allocation first.
        void (*free)(void* context, VkDeviceMemory memory) = nullptr;
        // The bytes `heap` can still take within its budget; UINT64_MAX without VK_EXT_memory_budget.
        uint64_t (*headroom)(void* context, uint32_t heap) = nullptr;
    };

    // A placed range: a block's range, a dedicated allocation, or a heap.
    struct MemoryRange
    {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint64_t offset = 0;
        uint64_t size = 0;
        std::byte* host = nullptr; // At `offset`; null in memory that is not host-visible.
        uint32_t type = 0;
        void* block = nullptr; // Null for a dedicated allocation or a heap.
    };

    struct MemoryRequest
    {
        MemoryUse use = MemoryUse::Gpu;
        BlockKind kind = BlockKind::Buffer;
        VkMemoryRequirements requirements = {};
        bool dedicated = false;                    // The driver prefers or requires a dedicated allocation.
        VkBuffer dedicatedBuffer = VK_NULL_HANDLE; // Linked when the allocation is dedicated.
        VkImage dedicatedImage = VK_NULL_HANDLE;   // Linked when the allocation is dedicated.
        std::string_view label;
#if defined(ROJORHI_VULKAN_SETS)
        uint64_t singleBufferSize = 0; // A buffer's size, which an allocation for it alone takes its block's buffer of.
#endif
    };

    // Places resources in per-type lists of blocks. Each memory type has its own mutex, taken on the creation and
    // retire paths; recording reaches it only through a claim that creates an arena page (which takes the buffer
    // pool's lock after it). A type's mutex is a leaf: nothing else is taken under it but the native calls, which in a
    // `sets` build take the block table's writer mutex, a leaf below it.
    //
    // A resource the driver wants dedicated, or one larger than half the block size of the type it lands in, gets its
    // own allocation. The budget steers: a new block or dedicated allocation goes to the first type, in preference
    // order, whose heap has the room, and to the first type when none has; it never refuses. `OutOfMemory` comes from
    // the native result, or with no native call for an allocation larger than its type's heap or past the device's
    // live-allocation limit, after every type has been tried. An emptied block is freed only when its type already has another empty block, so a
    // workload at a block's boundary does not allocate and free a block every frame.
    class MemoryAllocator
    {
      public:
        // `maxAllocations` is the device's `maxMemoryAllocationCount`: no more memory objects are ever alive at once.
        void create(const VkPhysicalDeviceMemoryProperties& properties, const NativeMemory& native, bool smallBar, uint32_t maxAllocations = UINT32_MAX);

        // `Transient` tries a dedicated, unmapped lazily allocated allocation first (stopping on errors other than
        // `OutOfMemory`) and falls back to `Gpu` (keeping `request.dedicated`) when no lazy type is accepted or the
        // lazy allocation fails with `OutOfMemory`.
        Result<MemoryRange> allocate(const MemoryRequest& request);

        // One allocation of `size` bytes of the first type `use` takes within `memoryTypeBits`, never shared.
        Result<MemoryRange> allocateHeap(MemoryUse use, uint32_t memoryTypeBits, uint64_t size, std::string_view label);

        // A range `allocate` or `allocateHeap` returned; frees a dedicated allocation or a heap at once.
        void free(const MemoryRange& range);

        // At teardown, once every range has been freed: the kept empty blocks.
        void destroyAll();

        const VkPhysicalDeviceMemoryProperties& properties() const;
        bool smallBar() const;
        size_t blockCount(uint32_t type) const;

      private:
        struct Block
        {
            NativeAllocation native;
            uint64_t size = 0;
            BlockKind kind = BlockKind::Buffer;
            RangeList ranges;
        };

        struct TypeState
        {
            mutable std::mutex mutex;
            std::vector<std::unique_ptr<Block>> blocks;
        };

        // The first of `types` whose heap can take `size` bytes, else the first.
        std::vector<uint32_t> byHeadroom(const std::vector<uint32_t>& types, uint64_t size) const;
        Result<NativeAllocation> allocateNative(
            const std::vector<uint32_t>& types, NativeRequest request, uint32_t& chosen, bool allowMap = true, bool stopOnNonOom = false
        );
        // One native allocation, refused with `OutOfMemory` and no native call when it is larger than its type's heap or
        // every one of `maxAllocations` is alive; the live count is reserved before the call and returned on failure.
        Result<NativeAllocation> allocateOne(const NativeRequest& request);
        void freeOne(VkDeviceMemory memory);

        VkPhysicalDeviceMemoryProperties m_properties = {};
        NativeMemory m_native;
        bool m_smallBar = false;
        uint32_t m_maxAllocations = UINT32_MAX;
        std::atomic<uint32_t> m_liveAllocations = 0;
        std::array<TypeState, VK_MAX_MEMORY_TYPES> m_types;
    };

    // An Addr is the buffer device address: `lo` its low word, `hi` its high word.
    inline Addr encodeAddr(uint64_t address)
    {
        return Addr{ static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32) };
    }

    inline uint64_t decodeAddress(Addr addr)
    {
        return uint64_t{ addr.lo } | uint64_t{ addr.hi } << 32;
    }

    // From device addresses to the buffers that hold them, for the Debug tier's checks. Placed buffers may alias, so
    // several buffers can share a base address or overlap; `identity`, the `VkBuffer`'s bits, tells them apart. Every
    // member takes only the map's own mutex and calls nothing else, so a retire hook may call it under a pool's lock.
    // Maintained in Debug builds only.
    class AddressMap
    {
      public:
        void insert(uint64_t base, uint64_t size, uint32_t slot, uint64_t identity);

        // It still decodes until it leaves, but only where no live buffer holds the same address.
        void markDestroyed(uint64_t base, uint64_t identity);

        // A buffer not in the map is ignored.
        void erase(uint64_t base, uint64_t identity);

        // Prefers a buffer that is not destroyed; `{ 0, 0 }` when no buffer holds `address`.
        core::DecodedAddr find(uint64_t address) const;

      private:
        struct Entry
        {
            uint64_t size = 0;
            uint32_t slot = 0;
            uint64_t identity = 0;
            bool destroyed = false; // Until its slot retires.
        };

        mutable std::mutex m_mutex;
        std::multimap<uint64_t, Entry> m_entries; // Equal keys keep their order of insertion.
        std::multiset<uint64_t> m_sizes;          // The largest bounds the search below an address.
    };

    // `Limits::maxAddrOffset` that `operator+` checks against, which takes no device: the smallest any device of the
    // process has reported, zero until one is created.
    uint64_t maxAddrOffset();

    // Lowers the process's value to `value` when it is smaller or none is set.
    void noteMaxAddrOffset(uint64_t value);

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
        bool attachmentRead = false;
        std::unique_ptr<VkImageView[]> attachmentViews;
        uint32_t attachmentLayers = 0;
        // Only the initialized prefix is destroyed if view creation fails partway through.
        size_t attachmentViewCount = 0;
#if !defined(ROJORHI_VULKAN_SETS)
        std::unique_ptr<uint32_t[]> colorReadSlots;
        size_t colorReadSlotCount = 0;
#endif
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

    // Maps `Layout` to `VkImageLayout`. On every device, `ColorAttachment`, `DepthStencilWrite`, `Present`,
    // `AttachmentRead` and `Undefined` keep their own layouts and the other six lower to `VK_IMAGE_LAYOUT_GENERAL`.
    VkImageLayout imageLayout(Layout layout);

    // `COLOR` for color formats, `DEPTH` for `D32Float`, `DEPTH | STENCIL` for `D32FloatS8`.
    VkImageAspectFlags imageAspect(Format format);

    VkClearColorValue colorClearValue(Format format, const ClearColor& color, const ClearColorUint& colorUint);

    // Maps `desc` to an unlinked `VkImageCreateInfo` (with `MUTABLE_FORMAT` and a two-format list for sRGB pairs with
    // `Sampled` or `Storage` usage; transient images carry `TRANSIENT_ATTACHMENT` and no transfer usages).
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

    // Lowers one global barrier; on a device with `colorAttachmentRead`, adds fragment input-attachment read where the
    // destination names the color attachment stage with `ColorAttachmentRead`.
    VkMemoryBarrier2 globalBarrierOf(const GlobalBarrier& global, bool colorAttachmentRead);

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

#if !defined(ROJORHI_VULKAN_SETS)
    inline uint32_t colorReadSlot(const NativeTexture& texture, uint32_t mip, uint32_t layer)
    {
        return texture.colorReadSlots[size_t{ mip } * texture.attachmentLayers + layer];
    }
#endif

    // `context` is the DeviceImpl; a null payload or swapchain image is skipped. Runs under the texture pool's lock.
    void retireTexture(void* context, core::TextureRecord& record);
} // namespace rojoRHI::vulkan

namespace rojoRHI {
    struct DeviceImpl;
}

namespace rojoRHI::vulkan {
    // A `VkBuffer` bound to its memory; fixed from creation to retirement, when the buffer's retire hook destroys it.
    struct NativeBuffer
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceAddress address = 0; // `vkGetBufferDeviceAddress`, read once.
        VkDeviceSize size = 0;       // The buffer's length, before any allocation padding.
        MemoryRange memory;          // `memory.host` is the buffer's byte 0 in host-visible memory.
        bool ownsMemory = false;     // False for a buffer placed in a heap.
#if defined(ROJORHI_VULKAN_SETS)
        // Unless it has usages of its own, a buffer is a range of its memory's one `VkBuffer`, which `buffer` names,
        // `address` and `size` being the range's.
        VkDeviceSize offset = 0; // The buffer's byte 0 in `buffer`.
        bool ownsBuffer = true;  // False for a range, whose `VkBuffer` goes with its memory.
        uint64_t identity = 0;   // Tells a range apart from the others of its `VkBuffer`, for the Debug tier.
#endif
    };

    // The heap's one allocation.
    struct HeapPayload
    {
        MemoryRange memory;
    };

    MemoryUse memoryUse(Memory memory);

    // The flags of a range an address command reads or writes in a buffer: bound whole to its memory, and in memory a
    // storage buffer is bound to, as every buffer is.
    inline constexpr VkAddressCommandFlagsKHR kBufferRangeFlags = VK_ADDRESS_COMMAND_FULLY_BOUND_BIT_KHR | VK_ADDRESS_COMMAND_STORAGE_BUFFER_USAGE_BIT_KHR;

    // Every buffer has the index, indirect, storage, transfer and device-address usages (chapter 03) and is
    // `VK_SHARING_MODE_EXCLUSIVE`: every queue is in one family, so no family ever acquires it from another.
    VkBufferCreateInfo bufferCreateInfo(uint64_t size);

    // Creates, names and binds a buffer: in `heap` at `offset` when `heap` is not null, else in memory the suballocator
    // places, at `alignment` at least. `usage` joins every buffer's usages, through `VkBufferUsageFlags2CreateInfo`, as
    // the descriptor heaps need. On failure nothing is left behind. Counts no creation; the caller does.
    Result<NativeBuffer> createNativeBuffer(
        DeviceImpl& impl,
        uint64_t size,
        MemoryUse use,
        std::string_view label,
        const HeapPayload* heap,
        uint64_t offset,
        VkDeviceSize alignment = 0,
        VkBufferUsageFlags2 usage = 0
    );

    void destroyNativeBuffer(DeviceImpl& impl, const NativeBuffer& buffer);

    // `vkAllocateMemory`, counted as one `gpuAllocations`, mapped once where asked, counted as one `nativeHostCalls`;
    // the budget query counts one `nativeHostCalls`. `context` is the DeviceImpl.
    NativeMemory nativeMemory(DeviceImpl& impl);

    struct ImageMemoryTypes
    {
        std::string_view name;
        uint32_t types;
    };

    // The types buffers and every image share. `Unsupported` when there is none, or when `chooseMemoryTypes` takes none of
    // them for `Gpu`.
    Result<uint32_t> gpuHeapTypes(const VkPhysicalDeviceMemoryProperties& properties, uint32_t bufferTypes, std::span<const ImageMemoryTypes> imageTypes);

    // A `Gpu` heap must serve buffers and optimal images of every probed floor format. An `Upload` or `Readback` heap
    // holds buffers alone, so its types are a buffer's. Read once on each `VkDevice` created, before anything is made on
    // it: its `Unsupported` passes creation on to another physical device.
    Result<void> readHeapTypes(DeviceImpl& impl, const VkPhysicalDeviceMemoryProperties& properties);

    inline const NativeBuffer* bufferPayload(core::DeviceCore& core, Buffer buffer)
    {
        return static_cast<const NativeBuffer*>(core.pool<Buffer>().native(buffer));
    }

    // `context` is the DeviceImpl; a null payload is skipped. Runs under the buffer pool's lock; the buffer leaves the
    // address map first, and its range returns to its block.
    void retireBuffer(void* context, core::BufferRecord& record);

    // The device's frame-arena page source: an `Upload` buffer in `ArenaPage` memory, persistently mapped, labelled
    // `rojorhi.frame-arena`. `context` is the DeviceCore.
    Result<core::ArenaPage> createArenaPage(void* context, uint64_t size);

    // `context` is the DeviceImpl; a null payload is skipped. Runs under the heap pool's lock.
    void retireHeap(void* context, core::HeapRecord& record);
} // namespace rojoRHI::vulkan

namespace rojoRHI {
    struct DeviceImpl;
    struct CommandListImpl;
} // namespace rojoRHI

namespace rojoRHI::vulkan {
#if !defined(ROJORHI_VULKAN_SETS)
    // One heap's bytes: its slots from byte 0, `slots` of `stride` bytes, an optional color-read range at
    // `colorReadOffset` of `colorReadSlots` slots, then the driver's reserved range.
    struct HeapLayout
    {
        uint64_t slots = 0;
        uint64_t stride = 0;
        uint64_t colorReadOffset = 0;
        uint32_t colorReadSlots = 0;
        VkDeviceSize reservedOffset = 0;
        VkDeviceSize reservedSize = 0;
        VkDeviceSize size = 0;      // `reservedOffset + reservedSize`, or total slot bytes with no reserved range.
        VkDeviceSize alignment = 0; // Of the heap's address.
    };

    // The resource heap holds `Limits::maxViews` image descriptors, optionally followed by 4,096 input-attachment slots
    // when `localRead` is true and room exists above the floor, and the sampler heap holds `Limits::maxSamplers` sampler
    // descriptors, as `heapSlots` counts them. The reserved range follows the slots, at an offset rounded up to the
    // descriptor alignment (the larger of the image and buffer alignments for the resource heap); an empty one sits at 0.
    HeapLayout resourceHeapLayout(const VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap, bool localRead = false);
    HeapLayout samplerHeapLayout(const VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap);

    // Made once at device creation, in `DescriptorHeap` memory, persistently mapped; fixed until device destruction, so a
    // list binds them with no lock.
    struct DescriptorHeaps
    {
        NativeBuffer resource;
        NativeBuffer sampler;
        HeapLayout resourceLayout;
        HeapLayout samplerLayout;
        VkBindHeapInfoEXT resourceBind{ VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT };
        VkBindHeapInfoEXT samplerBind{ VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT };
        // Free-list allocator for the resource heap's color-read range; slots return when their texture retires.
        core::SlotAllocator colorReadSlots;
    };

    // Each heap is one `vkCreateBuffer` with `VK_BUFFER_USAGE_2_DESCRIPTOR_HEAP_BIT_EXT`, labelled
    // `rojorhi.resource-heap` or `rojorhi.sampler-heap` and counted as one `nativeCreateCalls`.
    Result<void> createDescriptorHeaps(DeviceImpl& impl);

    // At device destruction, after the device idles; a heap never made is skipped.
    void destroyDescriptorHeaps(DeviceImpl& impl);

    // A `Graphics` or `Compute` list binds both heaps once, at its acquisition (chapter 07); a `Copy` list binds neither.
    void bindDescriptorHeaps(DeviceImpl& impl, CommandListImpl& list);
#endif

    // The returned info chains the caller's usage structure, which must live through the descriptor write.
    VkImageViewCreateInfo imageViewInfo(VkImage image, Format format, const TextureViewDesc& desc, VkImageViewUsageCreateInfo& usage);
    VkSamplerCreateInfo samplerInfo(const SamplerDesc& desc);
#if !defined(ROJORHI_VULKAN_SETS)
    VkHostAddressRangeEXT descriptorSlot(std::byte* host, const HeapLayout& layout, uint32_t slot);
    VkHostAddressRangeEXT colorReadDescriptorSlot(std::byte* host, const HeapLayout& layout, uint32_t slot);
    VkResult writeColorReadDescriptor(DeviceImpl& impl, uint32_t slot, const NativeTexture& texture, uint32_t mip, uint32_t layer, std::string_view label);
#endif
} // namespace rojoRHI::vulkan

namespace rojoRHI {
    struct DeviceImpl;
}

namespace rojoRHI::vulkan {
    // Upper bound on one texture-staging chunk; capped further by the device's `maxBufferSize`.
    inline constexpr uint64_t kStagingChunkCapBytes = uint64_t{ 64 } << 20;

    // One contiguous copy region within a texture-staging chunk.
    struct StagingPiece
    {
        size_t subresourceIndex = 0;
        uint32_t mip = 0;
        uint32_t layer = 0;
        uint32_t startSlice = 0;
        uint32_t sliceCount = 1;
        uint32_t startBlockRow = 0;
        uint32_t blockRowCount = 0;
        Offset3D imageOffset = {};
        Extent3D imageExtent = {};
        uint64_t bufferOffset = 0;
        uint64_t bytes = 0;
        uint64_t tightRow = 0;
    };

    struct StagingChunk
    {
        uint64_t bytes = 0;
        std::vector<StagingPiece> pieces;
    };

    // Partitions the non-empty subresources of `initial` into bounded staging chunks of at most
    // `min(maxBufferSize, kStagingChunkCapBytes)` bytes (or one whole block row if a single row is larger).
    std::vector<StagingChunk> planTextureStagingChunks(const TextureDesc& desc, std::span<const TextureData> initial, uint64_t maxBufferSize);

    struct NativeBuffer;
    struct NativeTexture;

    struct StagerResource
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkImage image = VK_NULL_HANDLE;
        MemoryRange memory;
        bool ownsMemory = false;
    };

    // At most one upload can fail in flight, retaining its target and optionally its staging buffer.
    struct StagerResources
    {
        std::array<StagerResource, 2> objects{};
        void retain(StagerResource target, StagerResource staging = {});
        std::array<StagerResource, 2> take();
    };

    // Outcome of waiting on a staged submission. `safeToFree` is false only when the semaphore wait failed without
    // `VK_ERROR_DEVICE_LOST` and the fallback `vkQueueWaitIdle` also failed, so the GPU may still touch the objects.
    struct StagerWaitOutcome
    {
        Result<void> result;
        bool safeToFree = true;
    };

    // Evaluates `vkWaitSemaphores` for the stager: `VK_SUCCESS` succeeds, `VK_ERROR_DEVICE_LOST` fails and frees
    // immediately, and any other error invokes `waitQueueIdle` before deciding whether objects are safe to free.
    StagerWaitOutcome handleStagerWaitResult(VkResult waitResult, std::string_view entry, VkResult (*waitQueueIdle)(void*), void* context);

    // The upload VkQueue and the submission lock it uses when it aliases another slot in the graphics family.
    struct UploadQueue
    {
        QueueSlot slot;
        VkQueue native = VK_NULL_HANDLE;
        std::mutex* submitLock = nullptr;
    };

    // The upload queue, `rojorhi.upload`, is a `VkQueue` of the graphics family no `QueueType` names: it never runs a
    // caller's work and never signals a caller's fence. Each upload fills an `Upload` staging buffer, records copies
    // and layout transitions into the stager's one command buffer, submits it signalling the stager's timeline
    // semaphore and waits for that value before it returns, so the data is complete before any work any queue submits
    // afterwards. Uploads run one at a time under the stager's leaf mutex, which holds the staging buffer, the command
    // buffer and the submission; the upload queue's submission lock, where it shares a `VkQueue`, is taken inside it.
    class Stager
    {
      public:
        Result<void> create(DeviceImpl& impl);

        // `bytes` is not empty and fits the target buffer.
        StagerWaitOutcome uploadBuffer(DeviceImpl& impl, const NativeBuffer& target, std::span<const std::byte> bytes);

        // Stages every non-empty subresource of `initial` into `image` in bounded chunks and leaves every subresource
        // in the Vulkan layout of `Layout::ShaderRead`.
        StagerWaitOutcome uploadTexture(DeviceImpl& impl, const NativeTexture& target, const TextureDesc& desc, std::span<const TextureData> initial);

        // Transitions every subresource of `image` from `VK_IMAGE_LAYOUT_UNDEFINED` to `newLayout` and waits on the host.
        StagerWaitOutcome transitionImage(DeviceImpl& impl, const NativeTexture& target, VkImageLayout newLayout);

        bool deferHeapRelease(const MemoryRange& heap);

        // At teardown, once the device is idle.
        void destroy(DeviceImpl& impl);

      private:
        Result<void> beginLocked(DeviceImpl& impl);
        StagerWaitOutcome submitAndWaitLocked(DeviceImpl& impl, std::string_view entry);

        std::mutex m_mutex;
        VkCommandPool m_pool = VK_NULL_HANDLE;
        VkCommandBuffer m_commands = VK_NULL_HANDLE;
        VkSemaphore m_semaphore = VK_NULL_HANDLE;
        uint64_t m_value = 0;
        StagerResources m_retained;
        MemoryRange m_retiredHeap;
        bool m_poisoned = false; // Set when a wait and its fallback idle wait both failed, leaving `m_commands` in flight.
    };
} // namespace rojoRHI::vulkan
