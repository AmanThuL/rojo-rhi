//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanBlocks.cpp
/// @brief Implements, for a `sets` build, the block table, each memory object's buffer and the commands on ranges of it.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanBlocks.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "TestSeams.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"
#include "VulkanRecording.h"

#include <algorithm>
#include <atomic>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace rojoRHI::vulkan {
    namespace {
        Result<NativeAllocation> allocateBlock(void* context, const NativeRequest& request)
        {
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            // Every memory object of the backend is allocated here, an image's dedicated one among them.
            const uint64_t largest = impl.floor.properties.v11.maxMemoryAllocationSize;
            if (Result<void> fits = checkAllocationSize(request.size, largest, request.label); !fits)
            {
                return std::unexpected(std::move(fits.error()));
            }
            // Image memory holds no buffer. Memory dedicated to a buffer that exists already, a descriptor heap's, takes
            // no second one.
            if (!request.deviceAddress || request.dedicatedImage != VK_NULL_HANDLE || request.dedicatedBuffer != VK_NULL_HANDLE)
            {
                return impl.objectMemory.allocate(context, request);
            }
            const bool single = request.singleBufferSize != 0;
            const uint64_t bytes = single ? request.singleBufferSize : request.size;
            if (Result<void> fits = checkBlockSize(bytes, impl.floor.properties.v13.maxBufferSize, request.label); !fits)
            {
                return std::unexpected(std::move(fits.error()));
            }
            // A heap's block buffer carries the heap's label, which `request.label` is; a consumer buffer's own name
            // stays on its memory alone.
            const std::string_view name = single ? std::string_view("rojorhi.memory.dedicated") : request.label;

            const VkBufferCreateInfo info = bufferCreateInfo(bytes);
            Block block{ .size = bytes };
            if (const VkResult result = impl.vkd.vkCreateBuffer(impl.device, &info, nullptr, &block.buffer); result != VK_SUCCESS)
            {
                const std::string what = std::format("vkCreateBuffer of the buffer over the memory for \"{}\" ({} bytes)", request.label, bytes);
                return std::unexpected(failure(result, what));
            }
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            setName(impl.vki, impl.device, VK_OBJECT_TYPE_BUFFER, reinterpret_cast<uint64_t>(block.buffer), name);

            VkMemoryRequirements2 requirements{ VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
            VkBufferMemoryRequirementsInfo2 query{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2 };
            query.buffer = block.buffer;
            impl.vkd.vkGetBufferMemoryRequirements2(impl.device, &query, &requirements);
            // Buffers of one usage take the same memory types, and every type a heap or a block takes is among them.
            if ((requirements.memoryRequirements.memoryTypeBits & (1u << request.type)) == 0)
            {
                impl.vkd.vkDestroyBuffer(impl.device, block.buffer, nullptr);
                const std::string what = std::format("the buffer over the memory for \"{}\" takes no memory of type {}", request.label, request.type);
                return std::unexpected(Error{ ErrorCategory::DriverFailure, what });
            }
            NativeRequest memory = request;
            // VUID-VkMemoryDedicatedAllocateInfo-buffer-02965 and the bind need at least the buffer's own size.
            memory.size = std::max<uint64_t>(request.size, requirements.memoryRequirements.size);
            // The block buffer's requirements may round the size up, past the limit the request was under.
            if (Result<void> fits = checkAllocationSize(memory.size, largest, request.label); !fits)
            {
                impl.vkd.vkDestroyBuffer(impl.device, block.buffer, nullptr);
                return std::unexpected(std::move(fits.error()));
            }
            memory.dedicatedBuffer = single ? block.buffer : VK_NULL_HANDLE;
            Result<NativeAllocation> allocated = impl.objectMemory.allocate(context, memory);
            if (!allocated)
            {
                impl.vkd.vkDestroyBuffer(impl.device, block.buffer, nullptr);
                return allocated;
            }
            const auto release = [&] {
                impl.vkd.vkDestroyBuffer(impl.device, block.buffer, nullptr);
                impl.objectMemory.free(context, allocated->memory);
            };
            VkBindBufferMemoryInfo bind{ VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO };
            bind.buffer = block.buffer;
            bind.memory = allocated->memory;
            if (const VkResult result = impl.vkd.vkBindBufferMemory2(impl.device, 1, &bind); result != VK_SUCCESS)
            {
                release();
                return std::unexpected(failure(result, std::format("vkBindBufferMemory2 of the buffer over the memory for \"{}\"", request.label)));
            }
            VkBufferDeviceAddressInfo address{ VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
            address.buffer = block.buffer;
            block.base = impl.vkd.vkGetBufferDeviceAddress(impl.device, &address);
            // The suballocator's limit on live memory objects is within the table's capacity, so a slot is free.
            if (!impl.blocks.publish(allocated->memory, block))
            {
                release();
                const std::string what = std::format("\"{}\" needs a memory block, and all {} are live", request.label, BlockTable::kCapacity);
                return std::unexpected(Error{ ErrorCategory::OutOfMemory, what });
            }
            return allocated;
        }

        void freeBlock(void* context, VkDeviceMemory memory)
        {
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            if (const std::optional<Block> block = impl.blocks.remove(memory))
            {
                impl.vkd.vkDestroyBuffer(impl.device, block->buffer, nullptr);
            }
            impl.objectMemory.free(context, memory);
        }
    } // namespace

    BlockTable::BlockTable() : m_slots(std::make_unique<Slot[]>(kCapacity))
    {
    }

    void BlockTable::write(Slot& slot, const Block& block)
    {
        // The release fence keeps the field stores after the odd version, and the release store keeps them before the
        // next even one: a reader that sees any new field then sees, after its acquire fence, a changed version.
        const uint64_t version = slot.version.load(std::memory_order_relaxed);
        slot.version.store(version + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        slot.base.store(block.base, std::memory_order_relaxed);
        slot.size.store(block.size, std::memory_order_relaxed);
        slot.buffer.store(block.buffer, std::memory_order_relaxed);
        slot.version.store(version + 2, std::memory_order_release);
    }

    bool BlockTable::publish(VkDeviceMemory memory, const Block& block)
    {
        std::lock_guard lock(m_mutex);
        const uint32_t used = m_highWater.load(std::memory_order_relaxed);
        uint32_t index = 0;
        while (index < used && m_slots[index].size.load(std::memory_order_relaxed) != 0)
        {
            ++index;
        }
        if (index == kCapacity)
        {
            return false;
        }
        write(m_slots[index], block);
        m_index.emplace(memory, index);
        if (index == used)
        {
            m_highWater.store(used + 1, std::memory_order_release);
        }
        return true;
    }

    std::optional<Block> BlockTable::remove(VkDeviceMemory memory)
    {
        std::lock_guard lock(m_mutex);
        const auto found = m_index.find(memory);
        if (found == m_index.end())
        {
            return std::nullopt;
        }
        Slot& slot = m_slots[found->second];
        const Block block{ slot.base.load(std::memory_order_relaxed), slot.size.load(std::memory_order_relaxed), slot.buffer.load(std::memory_order_relaxed) };
        write(slot, {});
        m_index.erase(found);
        return block;
    }

    std::optional<Block> BlockTable::blockOf(VkDeviceMemory memory) const
    {
        std::lock_guard lock(m_mutex);
        const auto found = m_index.find(memory);
        if (found == m_index.end())
        {
            return std::nullopt;
        }
        const Slot& slot = m_slots[found->second];
        return Block{ slot.base.load(std::memory_order_relaxed), slot.size.load(std::memory_order_relaxed), slot.buffer.load(std::memory_order_relaxed) };
    }

    std::optional<BlockRange> BlockTable::read(uint32_t index, uint64_t address, uint64_t& version) const
    {
        const Slot& slot = m_slots[index];
        const uint64_t before = slot.version.load(std::memory_order_acquire);
        if ((before & 1) != 0)
        {
            return std::nullopt;
        }
        const uint64_t base = slot.base.load(std::memory_order_relaxed);
        const uint64_t size = slot.size.load(std::memory_order_relaxed);
        const VkBuffer buffer = slot.buffer.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        // An address below the base wraps to a distance no block reaches.
        if (slot.version.load(std::memory_order_relaxed) != before || address - base >= size)
        {
            return std::nullopt;
        }
        version = before;
        return BlockRange{ buffer, address - base };
    }

    std::optional<BlockRange> BlockTable::find(uint64_t address, BlockHit& last) const
    {
        const uint32_t used = m_highWater.load(std::memory_order_acquire);
        uint64_t version = 0;
        if (last.slot < used)
        {
            if (const std::optional<BlockRange> range = read(last.slot, address, version); range && version == last.version)
            {
                return range;
            }
        }
        for (uint32_t index = 0; index < used; ++index)
        {
            if (const std::optional<BlockRange> range = read(index, address, version))
            {
                last = { index, version };
                return range;
            }
        }
        return std::nullopt;
    }

    uint32_t BlockTable::liveCount() const
    {
        std::lock_guard lock(m_mutex);
        return static_cast<uint32_t>(m_index.size());
    }

    uint32_t BlockTable::highWater() const
    {
        return m_highWater.load(std::memory_order_acquire);
    }

    Result<void> checkAllocationSize(uint64_t bytes, uint64_t maxMemoryAllocationSize, std::string_view label)
    {
        if (bytes > maxMemoryAllocationSize)
        {
            const std::string what =
                std::format("\"{}\" needs {} bytes of memory, more than maxMemoryAllocationSize {}", label, bytes, maxMemoryAllocationSize);
            return std::unexpected(Error{ ErrorCategory::OutOfMemory, what });
        }
        return {};
    }

    Result<void> checkBlockSize(uint64_t bytes, uint64_t maxBufferSize, std::string_view label)
    {
        if (bytes > maxBufferSize)
        {
            const std::string what = std::format("\"{}\" needs a buffer of {} bytes over its memory, more than maxBufferSize {}", label, bytes, maxBufferSize);
            return std::unexpected(Error{ ErrorCategory::OutOfMemory, what });
        }
        return {};
    }

    NativeMemory blockMemory(DeviceImpl& impl, const NativeMemory& native)
    {
        impl.objectMemory = native;
        NativeMemory blocks = native;
        blocks.allocate = allocateBlock;
        blocks.free = freeBlock;
        return blocks;
    }

    Result<NativeBuffer> createBufferRange(
        DeviceImpl& impl, uint64_t size, MemoryUse use, std::string_view label, const HeapPayload* heap, uint64_t offset, VkDeviceSize alignment
    )
    {
        // Ranges of one block share its `VkBuffer`, so the Debug tier's address map takes a key of each buffer's own.
        static std::atomic<uint64_t> identities = 0;
        NativeBuffer native;
        native.size = size;
        native.ownsBuffer = false;
        native.identity = identities.fetch_add(1, std::memory_order_relaxed) + 1;
        if (heap != nullptr)
        {
            native.memory = heap->memory;
            native.memory.offset = offset;
            native.memory.size = size;
            native.memory.host = heap->memory.host != nullptr ? heap->memory.host + offset : nullptr;
        }
        else
        {
            const VkBufferCreateInfo info = bufferCreateInfo(size);
            VkDeviceBufferMemoryRequirements query{ VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS };
            query.pCreateInfo = &info;
            VkMemoryDedicatedRequirements dedicated{ VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS };
            VkMemoryRequirements2 requirements{ VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
            requirements.pNext = &dedicated;
            impl.vkd.vkGetDeviceBufferMemoryRequirements(impl.device, &query, &requirements);
            // The block's base has the alignment buffers of this usage have, so an offset aligned to it, or a page's
            // offset on the core's boundary, gives the address the alignment a buffer of its own would have had.
            VkDeviceSize& needed = requirements.memoryRequirements.alignment;
            needed = std::max<VkDeviceSize>({ needed, kBlockRangeAlignment, alignment });
            if (use == MemoryUse::ArenaPage)
            {
                needed = std::max<VkDeviceSize>(needed, core::kArenaPageAlignment);
            }
            const MemoryRequest request{
                .use = use,
                .kind = BlockKind::Buffer,
                .requirements = requirements.memoryRequirements,
                .dedicated = dedicated.prefersDedicatedAllocation == VK_TRUE || dedicated.requiresDedicatedAllocation == VK_TRUE,
                .label = label,
                .singleBufferSize = size,
            };
            Result<MemoryRange> range = impl.memory.allocate(request);
            if (!range)
            {
                return std::unexpected(std::move(range.error()));
            }
            native.memory = *range;
            native.ownsMemory = true;
        }
        const std::optional<Block> block = impl.blocks.blockOf(native.memory.memory);
        ROJORHI_INTERNAL_ASSERT(block.has_value(), "a buffer's memory has no block");
        native.buffer = block->buffer;
        native.offset = native.memory.offset;
        native.address = block->base + native.offset;
        return native;
    }

    std::optional<BlockRange> blockRange(CommandListImpl& list, VkDeviceAddress address)
    {
        const std::optional<BlockRange> range = deviceOf(list).blocks.find(address, list.native.lastBlock);
        ROJORHI_INTERNAL_ASSERT(range.has_value(), "an address in no live memory block");
        return range;
    }

    void copyRange(
        const DeviceImpl& impl,
        VkCommandBuffer commands,
        const NativeBuffer& source,
        uint64_t sourceOffset,
        const NativeBuffer& target,
        uint64_t targetOffset,
        uint64_t size
    )
    {
        VkBufferCopy2 region{ VK_STRUCTURE_TYPE_BUFFER_COPY_2 };
        region.srcOffset = source.offset + sourceOffset;
        region.dstOffset = target.offset + targetOffset;
        region.size = size;
        VkCopyBufferInfo2 info{ VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2 };
        info.srcBuffer = source.buffer;
        info.dstBuffer = target.buffer;
        info.regionCount = 1;
        info.pRegions = &region;
        impl.vkd.vkCmdCopyBuffer2(commands, &info);
    }

    void toBlockRange(VkBufferMemoryBarrier2& barrier, const NativeBuffer& buffer)
    {
        barrier.buffer = buffer.buffer;
        if (barrier.size == VK_WHOLE_SIZE)
        {
            barrier.size = buffer.size - barrier.offset;
        }
        barrier.offset += buffer.offset;
    }

    void copyStagedImage(
        const DeviceImpl& impl,
        VkCommandBuffer commands,
        const NativeBuffer& staging,
        VkImage image,
        VkImageLayout layout,
        std::span<const VkDeviceMemoryImageCopyKHR> regions
    )
    {
        const VkDeviceAddress base = staging.address - staging.offset;
        std::vector<VkBufferImageCopy2> copies;
        copies.reserve(regions.size());
        for (const VkDeviceMemoryImageCopyKHR& region : regions)
        {
            VkBufferImageCopy2 copy{ VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2 };
            copy.bufferOffset = region.addressRange.address - base;
            copy.bufferRowLength = region.addressRowLength;
            copy.bufferImageHeight = region.addressImageHeight;
            copy.imageSubresource = region.imageSubresource;
            copy.imageOffset = region.imageOffset;
            copy.imageExtent = region.imageExtent;
            copies.push_back(copy);
        }
        VkCopyBufferToImageInfo2 info{ VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2 };
        info.srcBuffer = staging.buffer;
        info.dstImage = image;
        info.dstImageLayout = layout;
        info.regionCount = static_cast<uint32_t>(copies.size());
        info.pRegions = copies.data();
        impl.vkd.vkCmdCopyBufferToImage2(commands, &info);
    }

    BlockCounts blockCounts(Device device)
    {
        const DeviceImpl& impl = DeviceImpl::of(device);
        return { impl.blocks.liveCount(), impl.blocks.highWater() };
    }
} // namespace rojoRHI::vulkan
