//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanBuffers.h
/// @brief Declares Vulkan buffers and heaps: their payloads, the native memory interface and the retire hooks.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Records.h"
#include "VulkanApi.h"
#include "VulkanMemory.h"

#include <cstdint>
#include <span>
#include <string_view>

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

    Result<uint32_t> gpuHeapTypes(uint32_t bufferTypes, std::span<const ImageMemoryTypes> imageTypes);

    // A `Gpu` heap must serve buffers and optimal images of every probed floor format. An `Upload` or `Readback` heap
    // holds buffers alone, so its types are a buffer's. Read once at creation.
    Result<void> readHeapTypes(DeviceImpl& impl);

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
