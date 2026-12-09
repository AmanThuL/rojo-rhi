//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanDevice.h
/// @brief Declares the Vulkan backend's device and queue state.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "VulkanAddr.h"
#include "VulkanApi.h"
#include "VulkanBuffers.h"
#include "VulkanDebug.h"
#include "VulkanDescriptorHeaps.h"
#include "VulkanFences.h"
#include "VulkanFloor.h"
#include "VulkanLists.h"
#include "VulkanLoader.h"
#include "VulkanMemory.h"
#include "VulkanPipelineCache.h"
#include "VulkanStager.h"
#include "VulkanSubmitTiming.h"
#include "VulkanSwapchain.h"
#include "VulkanTimestamps.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace rojoRHI {
    struct DeviceImpl;

    struct QueueImpl
    {
        DeviceImpl* device = nullptr;
        QueueType type = QueueType::Graphics;
        VkQueue native = VK_NULL_HANDLE;
        vulkan::QueueSlot slot;
        vulkan::QueueProgress progress;
        // Aliases of the same VkQueue share a lock.
        std::mutex* submitLock = nullptr;
        // A submission's semaphore and command buffer infos; only the queue's own submissions touch them, which the caller
        // serializes.
        std::vector<VkSemaphoreSubmitInfo> waits;
        std::vector<VkSemaphoreSubmitInfo> signals;
        std::vector<VkCommandBufferSubmitInfo> buffers;
        // List acquisition and submission inspect this with one relaxed load while detached.
        std::atomic<vulkan::SubmitTimingState*> timing = nullptr;
        // An already acquired list can still write to a detached attachment's query pool.
        std::vector<std::unique_ptr<vulkan::SubmitTimingState>> timings;

        // Checks VU-rojo-core-0004.
        static QueueImpl& of(Queue queue);

        static Queue wrap(QueueImpl* impl);
    };

    // Members are declared in creation order. Device teardown releases pending uploads after idling, then drains
    // the core and releases the remaining native objects.
    struct DeviceImpl
    {
        explicit DeviceImpl(const DeviceDesc& desc) : core(desc)
        {
            for (size_t i = 0; i < queues.size(); ++i)
            {
                queues[i].device = this;
                queues[i].type = static_cast<QueueType>(i);
            }
        }

        core::DeviceCore core;
        vulkan::Loader loader;
        VkInstance instance = VK_NULL_HANDLE;
        vulkan::InstanceTable vki;
        vulkan::SurfaceExtensions surfaceExtensions;
        bool validationLayer = false; // The instance was created with the Khronos validation layer.
        vulkan::Messenger messenger;
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        vulkan::FloorQuery floor; // What the chosen device reported, unlinked.
        vulkan::QueueChoice queueChoice;
        VkDevice device = VK_NULL_HANDLE;
        vulkan::DeviceTable vkd;
        vulkan::SwapchainExtensions swapchainExtensions;
#if defined(_WIN32)
        vulkan::PresentationState presentation;
#endif
        bool depthRangeUnrestricted = false;  // True when `VK_EXT_depth_range_unrestricted` was enabled on the device.
        bool addressRead = false;             // Test seam (`ForceAddressRead`): use `vkCmdCopyImageToMemoryKHR` in `copyTextureToBuffer`.
        bool bufferUpload = false;            // Test seam (`ForceBufferUpload`): use `vkCmdCopyBufferToImage2` in `copyBufferToTexture`.
        std::array<QueueImpl, 3> queues = {}; // Indexed by `QueueType`.
        vulkan::UploadQueue upload;
        // A shared `VkQueue`'s lock is the one at its lowest index: the queue types, then the upload queue at 3.
        std::array<std::mutex, 5> submitLocks;
        vulkan::FrameState frames;
        vulkan::MemoryAllocator memory;
        std::array<uint32_t, 3> heapTypes = {}; // The memory types a heap of each `Memory` may take.
        vulkan::Stager stager;
        vulkan::NativeBuffer zeroRecord;
        vulkan::DescriptorHeaps heaps;
        vulkan::PipelineCache pipelineCache;
        vulkan::ListPools lists;
        vulkan::Timestamps timestamps;
        vulkan::AddressMap addresses; // Debug builds only.
        std::string adapterName;      // The storage `Capabilities::adapterName` views.
        std::string floorName;        // The storage `Capabilities::floorName` views.

        // Checks VU-rojo-core-0004.
        static DeviceImpl& of(Device device);

        static Device wrap(DeviceImpl* impl);
    };
} // namespace rojoRHI
