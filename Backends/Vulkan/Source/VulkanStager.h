//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanStager.h
/// @brief Declares the Vulkan stager, which uploads initial data and transitions new textures on the upload queue.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "VulkanApi.h"
#include "VulkanFloor.h"
#include "VulkanMemory.h"

#include <array>

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string_view>
#include <vector>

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
