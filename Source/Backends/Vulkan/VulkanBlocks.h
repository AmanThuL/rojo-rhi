//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanBlocks.h
/// @brief Declares, for a `sets` build, each memory object's one buffer, buffers as ranges of it and the table from addresses to them.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

// Only a build with `ROJORHI_VULKAN_SETS` compiles the backend's use of this file: a driver without address commands
// takes a buffer and an offset in every command. A block is a `VkDeviceMemory` that can hold buffers, with one
// `VkBuffer` over all of it, bound at offset 0: a suballocator block of buffers, a heap, or a buffer's dedicated
// allocation. Memory of images alone, and memory dedicated to a buffer with usages of its own, is not one.

#include <rojoRHI/RHI.h>

#include "VulkanApi.h"
#include "VulkanResources.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>

namespace rojoRHI {
    struct CommandListImpl;
    struct DeviceImpl;
} // namespace rojoRHI

namespace rojoRHI::vulkan {
    // Every buffer's range starts on this boundary at least. A buffer-image copy takes an offset into the block's buffer,
    // which must be a multiple of the texel block (16 bytes at most), of 4 for a depth format, and of 4 on a queue
    // without graphics or compute.
    inline constexpr uint64_t kBlockRangeAlignment = 16;

    struct Block
    {
        uint64_t base = 0; // The buffer's device address.
        uint64_t size = 0; // The buffer's length in bytes.
        VkBuffer buffer = VK_NULL_HANDLE;
    };

    struct BlockRange
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
    };

    // Where a list's last hit lay: a slot and the version it then had. No published slot has version 0.
    struct BlockHit
    {
        uint32_t slot = 0;
        uint64_t version = 0;
    };

    // The device's live blocks, for turning an address into a buffer and an offset while recording. Writers are memory
    // allocation and free, serialized by the table's mutex, a leaf. `find` takes no lock. Each slot is a seqlock, its
    // version odd while it is written: a reader skips such a slot, or one that changed under it, and never retries. A
    // live buffer's block is published before the buffer exists and removed only after it retires, so the slot a valid
    // reader wants does not change.
    class BlockTable
    {
      public:
        static constexpr uint32_t kCapacity = 4096;

        BlockTable();

        // Takes the lowest free slot; false when none is free. `block.size` is greater than zero.
        bool publish(VkDeviceMemory memory, const Block& block);

        // The removed block, or nothing for a memory object that has none.
        std::optional<Block> remove(VkDeviceMemory memory);

        // The memory object's block, read under the mutex, for creation.
        std::optional<Block> blockOf(VkDeviceMemory memory) const;

        // The range that starts at `address`: `last`'s slot is tried first, then every slot below the high-water mark,
        // and `last` then names the slot that held it. Nothing for an address in no block.
        std::optional<BlockRange> find(uint64_t address, BlockHit& last) const;

        uint32_t liveCount() const;

        // The slots a miss of the last hit scans at most: the most blocks ever live at once.
        uint32_t highWater() const;

      private:
        struct Slot
        {
            std::atomic<uint64_t> version = 0;
            std::atomic<uint64_t> base = 0;
            std::atomic<uint64_t> size = 0; // 0 in a free slot, so no address lies in it.
            std::atomic<VkBuffer> buffer = VK_NULL_HANDLE;
        };

        std::optional<BlockRange> read(uint32_t index, uint64_t address, uint64_t& version) const;
        static void write(Slot& slot, const Block& block);

        std::unique_ptr<Slot[]> m_slots;
        std::atomic<uint32_t> m_highWater = 0;
        mutable std::mutex m_mutex;
        std::unordered_map<VkDeviceMemory, uint32_t> m_index; // The writers' side: each block's slot.
    };

    // `OutOfMemory`, naming both numbers, when a memory object would be longer than `maxMemoryAllocationSize`.
    Result<void> checkAllocationSize(uint64_t bytes, uint64_t maxMemoryAllocationSize, std::string_view label);

    // `OutOfMemory`, naming both numbers, when the buffer over a memory object would be longer than `maxBufferSize`.
    Result<void> checkBlockSize(uint64_t bytes, uint64_t maxBufferSize, std::string_view label);

    // `native` with each memory object that can hold buffers given its block's buffer, published in `DeviceImpl::blocks`
    // while the memory is alive. `impl` keeps `native`, which the returned calls make.
    NativeMemory blockMemory(DeviceImpl& impl, const NativeMemory& native);

    // `createNativeBuffer` for a buffer with no usage of its own: a range of its memory's block, which creates no buffer.
    Result<NativeBuffer> createBufferRange(
        DeviceImpl& impl, uint64_t size, MemoryUse use, std::string_view label, const HeapPayload* heap, uint64_t offset, VkDeviceSize alignment
    );

    // The buffer and offset of an indirect argument or count at `address`. An address in no block is a library defect,
    // or in a Release build unchecked misuse: an assertion in Debug, and otherwise nothing, so the caller records no
    // command.
    std::optional<BlockRange> blockRange(CommandListImpl& list, VkDeviceAddress address);

    // One `vkCmdCopyBuffer2` region between two buffers' ranges.
    void copyRange(
        const DeviceImpl& impl,
        VkCommandBuffer commands,
        const NativeBuffer& source,
        uint64_t sourceOffset,
        const NativeBuffer& target,
        uint64_t targetOffset,
        uint64_t size
    );

    // Moves a barrier that names `buffer`'s offset and size, or `VK_WHOLE_SIZE`, onto its range of the block's buffer,
    // which ends where the buffer does.
    void toBlockRange(VkBufferMemoryBarrier2& barrier, const NativeBuffer& buffer);

    // The stager's address regions as `vkCmdCopyBufferToImage2` from `staging`'s block; every address lies in `staging`.
    void copyStagedImage(
        const DeviceImpl& impl,
        VkCommandBuffer commands,
        const NativeBuffer& staging,
        VkImage image,
        VkImageLayout layout,
        std::span<const VkDeviceMemoryImageCopyKHR> regions
    );
} // namespace rojoRHI::vulkan
