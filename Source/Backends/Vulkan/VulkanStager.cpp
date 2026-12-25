//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanStager.cpp
/// @brief Implements the Vulkan stager: buffer and texture initial uploads and initial layout transitions on upload; `VulkanResources.h` declares it.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanResources.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/Textures.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace rojoRHI::vulkan {
    namespace {
        constexpr std::string_view kLabel = "rojorhi.upload";
        constexpr std::string_view kStagingLabel = "rojorhi.upload.staging";
        constexpr std::string_view kBufferEntry = "Device::createBuffer";
        constexpr std::string_view kTextureEntry = "Device::createTexture";
        // Multiple of every format's texel or block size (up to 16 bytes) and of 4 for depth copies.
        constexpr uint64_t kSubresourceAlignment = 16;

        template<typename T> uint64_t handleBits(T handle)
        {
            return reinterpret_cast<uint64_t>(handle);
        }

        uint64_t divCeil(uint64_t value, uint64_t divisor)
        {
            return (value + divisor - 1) / divisor;
        }

        uint64_t alignUp(uint64_t value, uint64_t alignment)
        {
            return (value + alignment - 1) / alignment * alignment;
        }

        void recordImageBarrier(
            DeviceImpl& impl,
            VkCommandBuffer commands,
            VkImage image,
            VkImageAspectFlags aspect,
            VkPipelineStageFlags2 srcStage,
            VkAccessFlags2 srcAccess,
            VkPipelineStageFlags2 dstStage,
            VkAccessFlags2 dstAccess,
            VkImageLayout oldLayout,
            VkImageLayout newLayout
        )
        {
            VkImageMemoryBarrier2 barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
            barrier.srcStageMask = srcStage;
            barrier.srcAccessMask = srcAccess;
            barrier.dstStageMask = dstStage;
            barrier.dstAccessMask = dstAccess;
            barrier.oldLayout = oldLayout;
            barrier.newLayout = newLayout;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image;
            barrier.subresourceRange = { aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
            VkDependencyInfo dependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
            dependency.imageMemoryBarrierCount = 1;
            dependency.pImageMemoryBarriers = &barrier;
            impl.vkd.vkCmdPipelineBarrier2(commands, &dependency);
        }
        VkResult waitUploadQueueIdle(void* context)
        {
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            // The stager mutex already serializes users of a private upload queue.
            std::unique_lock<std::mutex> queueLock;
            if (impl.upload.submitLock != nullptr)
            {
                queueLock = std::unique_lock(*impl.upload.submitLock);
            }
            const VkResult result = impl.vkd.vkQueueWaitIdle(impl.upload.native);
            core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
            return result;
        }
    } // namespace

    std::vector<StagingChunk> planTextureStagingChunks(const TextureDesc& desc, std::span<const TextureData> initial, uint64_t maxBufferSize)
    {
        const core::FormatLayout block = core::formatLayout(desc.format);
        const uint64_t chunkLimit = std::min(maxBufferSize, kStagingChunkCapBytes);
        std::vector<StagingChunk> chunks;
        StagingChunk current;
        const auto flushCurrent = [&] {
            if (!current.pieces.empty())
            {
                chunks.push_back(std::move(current));
                current = {};
            }
        };

        for (size_t index = 0; index < initial.size(); ++index)
        {
            if (initial[index].bytes.empty())
            {
                continue;
            }
            const uint32_t mip = static_cast<uint32_t>(index % desc.mips);
            const uint32_t layer = static_cast<uint32_t>(index / desc.mips);
            const Extent3D extent = core::mipExtent(desc.extent, mip);
            const uint64_t blocksWide = divCeil(extent.width, block.blockWidth);
            const uint64_t blockRows = divCeil(extent.height, block.blockHeight);
            const uint64_t tightRow = blocksWide * block.blockBytes;
            const uint64_t sliceBytes = tightRow * blockRows;
            const uint64_t subBytes = sliceBytes * extent.depth;

            if (subBytes <= chunkLimit)
            {
                uint64_t offset = current.pieces.empty() ? 0 : alignUp(current.bytes, kSubresourceAlignment);
                if (!current.pieces.empty() && offset + subBytes > chunkLimit)
                {
                    flushCurrent();
                    offset = 0;
                }
                current.pieces.push_back(
                    StagingPiece{
                        .subresourceIndex = index,
                        .mip = mip,
                        .layer = layer,
                        .startSlice = 0,
                        .sliceCount = extent.depth,
                        .startBlockRow = 0,
                        .blockRowCount = static_cast<uint32_t>(blockRows),
                        .imageOffset = { 0, 0, 0 },
                        .imageExtent = extent,
                        .bufferOffset = offset,
                        .bytes = subBytes,
                        .tightRow = tightRow,
                    }
                );
                current.bytes = offset + subBytes;
                continue;
            }

            // The subresource exceeds one chunk: flush earlier packed subresources and split this one by whole depth
            // slices when a slice fits, else by runs of whole block rows.
            flushCurrent();
            if (sliceBytes <= chunkLimit && extent.depth > 1)
            {
                const uint32_t slicesPerChunk = static_cast<uint32_t>(std::max<uint64_t>(1, chunkLimit / sliceBytes));
                for (uint32_t slice = 0; slice < extent.depth; slice += slicesPerChunk)
                {
                    const uint32_t count = std::min(slicesPerChunk, extent.depth - slice);
                    const uint64_t bytes = sliceBytes * count;
                    StagingChunk chunk;
                    chunk.bytes = bytes;
                    chunk.pieces.push_back(
                        StagingPiece{
                            .subresourceIndex = index,
                            .mip = mip,
                            .layer = layer,
                            .startSlice = slice,
                            .sliceCount = count,
                            .startBlockRow = 0,
                            .blockRowCount = static_cast<uint32_t>(blockRows),
                            .imageOffset = { 0, 0, slice },
                            .imageExtent = { extent.width, extent.height, count },
                            .bufferOffset = 0,
                            .bytes = bytes,
                            .tightRow = tightRow,
                        }
                    );
                    chunks.push_back(std::move(chunk));
                }
                continue;
            }

            const uint64_t rowsPerChunk = std::max<uint64_t>(1, chunkLimit / tightRow);
            for (uint32_t slice = 0; slice < extent.depth; ++slice)
            {
                for (uint64_t row = 0; row < blockRows; row += rowsPerChunk)
                {
                    const uint64_t count = std::min(rowsPerChunk, blockRows - row);
                    const uint64_t texelY = row * block.blockHeight;
                    const uint32_t texelHeight = static_cast<uint32_t>(std::min<uint64_t>(count * block.blockHeight, extent.height - texelY));
                    const uint64_t bytes = tightRow * count;
                    StagingChunk chunk;
                    chunk.bytes = bytes;
                    chunk.pieces.push_back(
                        StagingPiece{
                            .subresourceIndex = index,
                            .mip = mip,
                            .layer = layer,
                            .startSlice = slice,
                            .sliceCount = 1,
                            .startBlockRow = static_cast<uint32_t>(row),
                            .blockRowCount = static_cast<uint32_t>(count),
                            .imageOffset = { 0, static_cast<uint32_t>(texelY), slice },
                            .imageExtent = { extent.width, texelHeight, 1 },
                            .bufferOffset = 0,
                            .bytes = bytes,
                            .tightRow = tightRow,
                        }
                    );
                    chunks.push_back(std::move(chunk));
                }
            }
        }
        flushCurrent();
        return chunks;
    }

    StagerWaitOutcome handleStagerWaitResult(VkResult waitResult, std::string_view entry, VkResult (*waitQueueIdle)(void*), void* context)
    {
        if (waitResult == VK_SUCCESS)
        {
            return StagerWaitOutcome{ {}, true };
        }
        const Error error = failure(waitResult, std::format("vkWaitSemaphores in {}", entry));
        if (waitResult == VK_ERROR_DEVICE_LOST)
        {
            return StagerWaitOutcome{ std::unexpected(error), true };
        }
        // The submitted upload may still be pending on the GPU: wait for its queue to idle before freeing anything.
        const VkResult idleResult = waitQueueIdle(context);
        if (idleResult == VK_SUCCESS || idleResult == VK_ERROR_DEVICE_LOST)
        {
            return StagerWaitOutcome{ std::unexpected(error), true };
        }
        ROJORHI_LOG_ERROR(
            "vkWaitSemaphores in {} failed with {} and vkQueueWaitIdle failed with {}; "
            "retaining upload resources until device teardown because the GPU may still use them",
            entry,
            resultName(waitResult),
            resultName(idleResult)
        );
        return StagerWaitOutcome{ std::unexpected(error), false };
    }

    void StagerResources::retain(StagerResource target, StagerResource staging)
    {
        objects = { target, staging };
    }

    std::array<StagerResource, 2> StagerResources::take()
    {
        return std::exchange(objects, {});
    }

    Result<void> Stager::create(DeviceImpl& impl)
    {
        VkCommandPoolCreateInfo pool{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pool.queueFamilyIndex = impl.upload.slot.family;
        if (const VkResult result = impl.vkd.vkCreateCommandPool(impl.device, &pool, nullptr, &m_pool); result != VK_SUCCESS)
        {
            m_pool = VK_NULL_HANDLE;
            return std::unexpected(failure(result, "vkCreateCommandPool of the upload queue's pool"));
        }
        setName(impl.vki, impl.device, VK_OBJECT_TYPE_COMMAND_POOL, handleBits(m_pool), kLabel);
        VkCommandBufferAllocateInfo allocate{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        allocate.commandPool = m_pool;
        allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate.commandBufferCount = 1;
        if (const VkResult result = impl.vkd.vkAllocateCommandBuffers(impl.device, &allocate, &m_commands); result != VK_SUCCESS)
        {
            m_commands = VK_NULL_HANDLE;
            return std::unexpected(failure(result, "vkAllocateCommandBuffers of the upload queue's command buffer"));
        }
        setName(impl.vki, impl.device, VK_OBJECT_TYPE_COMMAND_BUFFER, handleBits(m_commands), kLabel);
        Result<VkSemaphore> semaphore = createTimeline(impl, 0, kLabel);
        if (!semaphore)
        {
            return std::unexpected(std::move(semaphore.error()));
        }
        m_semaphore = *semaphore;
        return {};
    }

    // The stager records on its own command buffer during resource creation. Recording counters belong to submitted RHI lists.
    Result<void> Stager::beginLocked(DeviceImpl& impl)
    {
        if (m_poisoned)
        {
            return std::unexpected(Error{ ErrorCategory::DriverFailure, "the upload queue's command buffer is still in flight after an earlier wait failure" });
        }
        // The last upload has completed, so the pool's one command buffer is free to reset.
        core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
        if (const VkResult result = impl.vkd.vkResetCommandPool(impl.device, m_pool, 0); result != VK_SUCCESS)
        {
            return std::unexpected(failure(result, "vkResetCommandPool of the upload queue's pool"));
        }
        VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (const VkResult result = impl.vkd.vkBeginCommandBuffer(m_commands, &begin); result != VK_SUCCESS)
        {
            return std::unexpected(failure(result, "vkBeginCommandBuffer of the upload queue's command buffer"));
        }
        return {};
    }

    StagerWaitOutcome Stager::submitAndWaitLocked(DeviceImpl& impl, std::string_view entry)
    {
        if (const VkResult result = impl.vkd.vkEndCommandBuffer(m_commands); result != VK_SUCCESS)
        {
            return StagerWaitOutcome{ std::unexpected(failure(result, "vkEndCommandBuffer of the upload queue's command buffer")), true };
        }
        VkCommandBufferSubmitInfo commands{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO };
        commands.commandBuffer = m_commands;
        VkSemaphoreSubmitInfo signal{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
        signal.semaphore = m_semaphore;
        signal.value = m_value + 1;
        signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        const VkResult submitted = submitNative(impl, impl.upload.native, impl.upload.submitLock, {}, { &signal, 1 }, { &commands, 1 }, nullptr);
        if (submitted != VK_SUCCESS)
        {
            // A failed submission leaves the semaphore at its value and any staging buffer unused.
            return StagerWaitOutcome{ std::unexpected(failure(submitted, "vkQueueSubmit2 of an upload on rojorhi.upload")), true };
        }
        ++m_value;
        VkSemaphoreWaitInfo waitInfo{ VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
        waitInfo.semaphoreCount = 1;
        waitInfo.pSemaphores = &m_semaphore;
        waitInfo.pValues = &m_value;
        const VkResult waited = impl.vkd.vkWaitSemaphores(impl.device, &waitInfo, UINT64_MAX);
        core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
        StagerWaitOutcome outcome = handleStagerWaitResult(waited, entry, waitUploadQueueIdle, &impl);
        if (!outcome.safeToFree)
        {
            m_poisoned = true;
        }
        return outcome;
    }

    StagerWaitOutcome Stager::uploadBuffer(DeviceImpl& impl, const NativeBuffer& target, std::span<const std::byte> bytes)
    {
        std::lock_guard lock(m_mutex);
        if (m_poisoned)
        {
            return StagerWaitOutcome{
                std::unexpected(Error{ ErrorCategory::DriverFailure, "the upload queue's command buffer is still in flight after an earlier wait failure" }),
                true,
            };
        }
        Result<NativeBuffer> staging = createNativeBuffer(impl, bytes.size(), MemoryUse::Upload, kStagingLabel, nullptr, 0);
        if (!staging)
        {
            return StagerWaitOutcome{ std::unexpected(std::move(staging.error())), true };
        }
#if !defined(ROJORHI_VULKAN_SETS)
        core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
#endif
        std::memcpy(staging->memory.host, bytes.data(), bytes.size());

        if (Result<void> opened = beginLocked(impl); !opened)
        {
            destroyNativeBuffer(impl, *staging);
            return StagerWaitOutcome{ std::move(opened), true };
        }
#if defined(ROJORHI_VULKAN_SETS)
        copyRange(impl, m_commands, *staging, 0, target, 0, bytes.size());
#else
        VkDeviceMemoryCopyKHR region{ VK_STRUCTURE_TYPE_DEVICE_MEMORY_COPY_KHR };
        region.srcRange = { staging->address, bytes.size() };
        region.srcFlags = kBufferRangeFlags;
        region.dstRange = { target.address, bytes.size() };
        region.dstFlags = kBufferRangeFlags;
        VkCopyDeviceMemoryInfoKHR copy{ VK_STRUCTURE_TYPE_COPY_DEVICE_MEMORY_INFO_KHR };
        copy.regionCount = 1;
        copy.pRegions = &region;
        impl.vkd.vkCmdCopyMemoryKHR(m_commands, &copy);
#endif

        StagerWaitOutcome done = submitAndWaitLocked(impl, kBufferEntry);
        if (done.safeToFree)
        {
            destroyNativeBuffer(impl, *staging);
        }
        else
        {
            m_retained.retain(
                { .buffer = target.buffer, .memory = target.memory, .ownsMemory = target.ownsMemory },
                { .buffer = staging->buffer, .memory = staging->memory, .ownsMemory = staging->ownsMemory }
            );
        }
        return done;
    }

    StagerWaitOutcome Stager::uploadTexture(DeviceImpl& impl, const NativeTexture& target, const TextureDesc& desc, std::span<const TextureData> initial)
    {
        // The copy writes the image in GENERAL, which is also `Layout::ShaderRead`'s, so it stays there (chapter 04).
        constexpr VkImageLayout copyDstLayout = VK_IMAGE_LAYOUT_GENERAL;
        const bool anyData = std::ranges::any_of(initial, [](const TextureData& data) { return !data.bytes.empty(); });
        if (!anyData)
        {
            return transitionImage(impl, target, copyDstLayout);
        }

        // Pack subresources tightly into bounded chunks so large textures stay within a single staging buffer's limit.
        const uint64_t maxBufferSize = impl.core.capabilities().limits.maxBufferSize;
        // Binding alignment alone does not align the absolute GPU address. Leave room to align inside the buffer.
        constexpr uint64_t padding = kSubresourceAlignment - 1;
        const uint64_t maxPayload = maxBufferSize - std::min(maxBufferSize, padding);
        const std::vector<StagingChunk> chunks = planTextureStagingChunks(desc, initial, maxPayload);
        uint64_t stagingBytes = 0;
        for (const StagingChunk& chunk : chunks)
        {
            stagingBytes = std::max(stagingBytes, chunk.bytes);
        }
        if (stagingBytes > maxPayload)
        {
            return StagerWaitOutcome{
                std::unexpected(
                    Error{ ErrorCategory::OutOfMemory,
                           std::format(
                               "staging a single texture row with alignment padding requires {} bytes, exceeding maxBufferSize {}",
                               stagingBytes + padding,
                               maxBufferSize
                           ) }
                ),
                true,
            };
        }

        std::lock_guard lock(m_mutex);
        if (m_poisoned)
        {
            return StagerWaitOutcome{
                std::unexpected(Error{ ErrorCategory::DriverFailure, "the upload queue's command buffer is still in flight after an earlier wait failure" }),
                true,
            };
        }
        Result<NativeBuffer> staging = createNativeBuffer(impl, stagingBytes + padding, MemoryUse::Upload, kStagingLabel, nullptr, 0, kSubresourceAlignment);
        if (!staging)
        {
            return StagerWaitOutcome{ std::unexpected(std::move(staging.error())), true };
        }
#if defined(ROJORHI_VULKAN_SETS)
        // The copy takes an offset into the block's buffer, so it is the offset that is aligned.
        const VkDeviceAddress blockBase = staging->address - staging->offset;
        const VkDeviceAddress stagingAddress = blockBase + alignUp(staging->offset, kSubresourceAlignment);
#else
        core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);

        const VkDeviceAddress stagingAddress = alignUp(staging->address, kSubresourceAlignment);
#endif
        std::byte* const stagingHost = staging->memory.host + (stagingAddress - staging->address);
        std::vector<VkDeviceMemoryImageCopyKHR> regions;
        for (size_t chunkIndex = 0; chunkIndex < chunks.size(); ++chunkIndex)
        {
            const StagingChunk& chunk = chunks[chunkIndex];
            regions.clear();
            regions.reserve(chunk.pieces.size());
            for (const StagingPiece& piece : chunk.pieces)
            {
                const TextureData& data = initial[piece.subresourceIndex];
                for (uint32_t s = 0; s < piece.sliceCount; ++s)
                {
                    const uint64_t slice = uint64_t{ piece.startSlice } + s;
                    for (uint32_t r = 0; r < piece.blockRowCount; ++r)
                    {
                        const uint64_t row = uint64_t{ piece.startBlockRow } + r;
                        std::memcpy(
                            stagingHost + piece.bufferOffset + (uint64_t{ s } * piece.blockRowCount + r) * piece.tightRow,
                            data.bytes.data() + slice * data.bytesPerImage + row * data.bytesPerRow,
                            piece.tightRow
                        );
                    }
                }
                VkDeviceMemoryImageCopyKHR region{ VK_STRUCTURE_TYPE_DEVICE_MEMORY_IMAGE_COPY_KHR };
                region.addressRange = { stagingAddress + piece.bufferOffset, piece.bytes };
#if defined(ROJORHI_VULKAN_SETS)
                ROJORHI_INTERNAL_ASSERT(
                    isImageCopyAddressAligned(region.addressRange.address - blockBase, desc.format), "a staged image copy offset is misaligned"
                );
#else
                ROJORHI_INTERNAL_ASSERT(isImageCopyAddressAligned(region.addressRange.address, desc.format), "a staged image copy address is misaligned");
#endif
                region.addressFlags = kBufferRangeFlags;
                region.addressRowLength = 0;
                region.addressImageHeight = 0;
                region.imageSubresource = { target.aspect, piece.mip, piece.layer, 1 };
                region.imageLayout = copyDstLayout;
                region.imageOffset = { static_cast<int32_t>(piece.imageOffset.x),
                                       static_cast<int32_t>(piece.imageOffset.y),
                                       static_cast<int32_t>(piece.imageOffset.z) };
                region.imageExtent = { piece.imageExtent.width, piece.imageExtent.height, piece.imageExtent.depth };
                regions.push_back(region);
            }

            if (Result<void> opened = beginLocked(impl); !opened)
            {
                destroyNativeBuffer(impl, *staging);
                return StagerWaitOutcome{ std::move(opened), true };
            }
            if (chunkIndex == 0)
            {
                recordImageBarrier(
                    impl,
                    m_commands,
                    target.image,
                    target.aspect,
                    VK_PIPELINE_STAGE_2_NONE,
                    VK_ACCESS_2_NONE,
                    VK_PIPELINE_STAGE_2_COPY_BIT,
                    VK_ACCESS_2_TRANSFER_WRITE_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED,
                    copyDstLayout
                );
            }
#if defined(ROJORHI_VULKAN_SETS)
            copyStagedImage(impl, m_commands, *staging, target.image, copyDstLayout, regions);
#else
            VkCopyDeviceMemoryImageInfoKHR copy{ VK_STRUCTURE_TYPE_COPY_DEVICE_MEMORY_IMAGE_INFO_KHR };
            copy.image = target.image;
            copy.regionCount = static_cast<uint32_t>(regions.size());
            copy.pRegions = regions.data();
            impl.vkd.vkCmdCopyMemoryToImageKHR(m_commands, &copy);
#endif

            StagerWaitOutcome done = submitAndWaitLocked(impl, kTextureEntry);
            if (!done.result)
            {
                if (done.safeToFree)
                {
                    destroyNativeBuffer(impl, *staging);
                }
                else
                {
                    m_retained.retain(
                        { .image = target.image, .memory = target.memory, .ownsMemory = target.ownsMemory },
                        { .buffer = staging->buffer, .memory = staging->memory, .ownsMemory = staging->ownsMemory }
                    );
                }
                return done;
            }
        }
        destroyNativeBuffer(impl, *staging);
        return StagerWaitOutcome{ {}, true };
    }

    StagerWaitOutcome Stager::transitionImage(DeviceImpl& impl, const NativeTexture& target, VkImageLayout newLayout)
    {
        std::lock_guard lock(m_mutex);
        if (Result<void> opened = beginLocked(impl); !opened)
        {
            return StagerWaitOutcome{ std::move(opened), true };
        }
        recordImageBarrier(
            impl,
            m_commands,
            target.image,
            target.aspect,
            VK_PIPELINE_STAGE_2_NONE,
            VK_ACCESS_2_NONE,
            VK_PIPELINE_STAGE_2_NONE,
            VK_ACCESS_2_NONE,
            VK_IMAGE_LAYOUT_UNDEFINED,
            newLayout
        );
        StagerWaitOutcome done = submitAndWaitLocked(impl, kTextureEntry);
        if (!done.safeToFree)
        {
            m_retained.retain({ .image = target.image, .memory = target.memory, .ownsMemory = target.ownsMemory });
        }
        return done;
    }

    bool Stager::deferHeapRelease(const MemoryRange& heap)
    {
        std::lock_guard lock(m_mutex);
        const StagerResource& target = m_retained.objects[0];
        if (!target.ownsMemory && target.memory.memory == heap.memory)
        {
            m_retiredHeap = heap;
            return true;
        }
        return false;
    }

    void Stager::destroy(DeviceImpl& impl)
    {
        if (m_semaphore != VK_NULL_HANDLE)
        {
            impl.vkd.vkDestroySemaphore(impl.device, m_semaphore, nullptr);
            m_semaphore = VK_NULL_HANDLE;
        }
        if (m_pool != VK_NULL_HANDLE)
        {
            // Destroying the pool frees its command buffer.
            impl.vkd.vkDestroyCommandPool(impl.device, m_pool, nullptr);
            m_pool = VK_NULL_HANDLE;
            m_commands = VK_NULL_HANDLE;
        }
        for (const StagerResource& resource : m_retained.take())
        {
#if !defined(ROJORHI_VULKAN_SETS)
            // In a `sets` build a retained buffer is a range of its memory's buffer, which goes with that memory.
            if (resource.buffer != VK_NULL_HANDLE)
            {
                impl.vkd.vkDestroyBuffer(impl.device, resource.buffer, nullptr);
            }
#endif
            if (resource.image != VK_NULL_HANDLE)
            {
                impl.vkd.vkDestroyImage(impl.device, resource.image, nullptr);
            }
            if (resource.ownsMemory)
            {
                impl.memory.free(resource.memory);
            }
        }
        if (m_retiredHeap.memory != VK_NULL_HANDLE)
        {
            impl.memory.free(std::exchange(m_retiredHeap, {}));
        }
    }
} // namespace rojoRHI::vulkan
