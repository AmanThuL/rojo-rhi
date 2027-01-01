//----------------------------------------------------------------------------------------------------------------------
/// @file NativeHandles.h
/// @brief Declares the Vulkan backend's read-only native lookups for the benchmark harness.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

// This private seam is for backend tests and the benchmark harness. No public header declares it, and nothing under
// Include/, Examples/ or Adapters/ may include it. The inventory is recorded outside timed spans.

#include <rojoRHI/RHI.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan_core.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace rojoRHI::vulkan {
    // Vulkan has no getters for these creation properties. The recorder can request them alongside the borrowed
    // handle. All values are copied, including the properties that describe the image's attachment views.
    // Texture creation properties are available for images the backend creates, and are left untouched for swapchain images.
    struct NativeBufferInfo
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkBufferUsageFlags2 usage = 0;
        VkMemoryPropertyFlags memoryFlags = 0;
        VkDeviceSize size = 0;
#if defined(ROJORHI_VULKAN_SETS)
        // Where the buffer starts in `buffer`, which, for a buffer with no usages of its own, is the one buffer over its
        // memory and holds other buffers too; `size` is this buffer's own.
        VkDeviceSize offset = 0;
#endif
    };

    struct NativeTextureInfo
    {
        VkImageCreateInfo image;
        VkMemoryPropertyFlags memoryFlags;
        VkDeviceSize size;
        size_t attachmentViewCount;
        VkImageViewType attachmentViewType;
        VkImageAspectFlags attachmentAspect;
    };

    struct NativeQueueInfo
    {
        uint32_t family;
        uint32_t index;
        VkQueueFlags flags;
    };

    // These lookups borrow objects and retain or change nothing. Buffer, texture and heap lookups return null for
    // handles the device does not hold, including destroyed handles. They check the generation under the handle
    // pool's mutex, which creation and destruction take, and recording takes only for a Debug check or, for the buffer
    // pool, when a frame-arena claim creates a page. A Heap owns one VkDeviceMemory allocation. Queue lookup reads the
    // immutable queue mapping without a lock.
    VkBuffer nativeBuffer(Device device, Buffer buffer, NativeBufferInfo* info = nullptr);
    VkImage nativeTexture(Device device, Texture texture, NativeTextureInfo* info = nullptr);
    VkDeviceMemory nativeHeap(Device device, Heap heap);
    VkQueue nativeQueue(Device device, QueueType type, NativeQueueInfo* info = nullptr);

    // The immutable frame timeline semaphore, borrowed without a lock.
    VkSemaphore nativeFrameSemaphore(Device device);

    enum class OwnBufferRole : uint8_t
    {
        ArenaPage,
        ResourceHeap,
        SamplerHeap,
        ZeroRecord,
    };

    // Every live frame-arena page of every frame slot, or an immutable device-owned buffer. ArenaPage takes the
    // arena's mutex, which a list claiming a page takes, then looks up each page under the buffer pool's mutex.
    // Call it only when no list of the device is being recorded. The descriptor heaps and zero record take no lock.
    std::vector<NativeBufferInfo> nativeOwnBuffers(Device device, OwnBufferRole role);

    enum class TimestampPoolRole : uint8_t
    {
        Submission,
        Scope,
    };

    struct NativeTimestampPool
    {
        VkQueryPool pool;
        uint32_t queryCount;
    };

    // Vulkan reads timestamps directly from VkQueryPools. Scope takes each list pool's mutex for the list snapshot;
    // recording can grow or destroy a list's query pools without a lock, so returned Scope handles remain valid only
    // until a list of the device records again. Submission walks all retained queue attachments without a queue lock,
    // taking each attachment's query-block mutex. The device must be idle on the host for these lookups: no recording,
    // submission, retirement or setSubmitTiming on another thread.
    std::vector<NativeTimestampPool> nativeTimestampPools(Device device, TimestampPoolRole role);

    struct NativeCommandList
    {
        VkCommandBuffer buffer;
        QueueType queue;
    };

    // Every pooled primary command buffer, borrowed, including lists awaiting reuse. Takes each list pool's mutex,
    // which acquisition takes. Call it only when no list of the device is being recorded.
    std::vector<NativeCommandList> nativeCommandLists(Device device);

    // The LUID of the physical device already opened by this Device, if deviceLUIDValid is set. Takes no lock.
    std::optional<std::array<uint8_t, 8>> deviceLuid(Device device);
} // namespace rojoRHI::vulkan
