//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanMemory.h
/// @brief Declares the Vulkan memory type choice and the suballocator that places buffers in shared VkDeviceMemory blocks.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "VulkanApi.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <vector>

namespace rojoRHI::vulkan {
    // What a placement is for. A frame-arena page is `Upload` memory that prefers the BAR type even where the BAR heap is
    // small, since its pages are few and written every frame; a descriptor heap is placed as a page is, since the device
    // has two and the GPU reads them at every dispatch and draw.
    enum class MemoryUse : uint8_t
    {
        Gpu,
        Upload,
        Readback,
        ArenaPage,
        DescriptorHeap,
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

    // The memory types `use` may take within `memoryTypeBits`, most preferred first; empty when none. Only coherent
    // types are chosen for host-visible uses, since the interface has no flush or invalidate hook, and no type is
    // protected, lazily allocated or AMD device-coherent. `smallBar` places `Upload` as on a device whose BAR window is
    // small, whatever `uploadInDeviceMemory` says: system memory first, the BAR type last.
    //
    // | Use | Order |
    // |---|---|
    // | Gpu | `DEVICE_LOCAL` and not host-visible, then any `DEVICE_LOCAL` |
    // | Upload | the coherent BAR type on the largest device-local heap (unless `smallBar`), then coherent host-visible types not device-local, uncached first,
    // then any coherent host-visible type | | Readback | coherent and cached, then coherent; not device-local first within each | | ArenaPage | any coherent
    // `DEVICE_LOCAL \| HOST_VISIBLE` type, then as `Upload` | | DescriptorHeap | as `ArenaPage` |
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
    };

    // Places resources in per-type lists of blocks. Each memory type has its own mutex, taken on the creation and
    // retire paths only; recording never reaches it (ADR 0013). A block's mutex is a leaf: nothing else is taken under
    // it but the native calls.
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
        Result<NativeAllocation> allocateNative(const std::vector<uint32_t>& types, NativeRequest request, uint32_t& chosen);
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
} // namespace rojoRHI::vulkan
