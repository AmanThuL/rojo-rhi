//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanPresentation.h
/// @brief Declares Vulkan swapchain generations and their synchronization and retirement state.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

// The public header comes before VulkanApi.h, whose windows.h defines macros.
#include "Core/Swapchains.h"
#include "VulkanApi.h"

#if defined(ROJORHI_VULKAN_PRESENTS)

#include "VulkanResources.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace rojoRHI {
    struct DeviceImpl;
    struct QueueImpl;

    namespace vulkan {
        struct AcquireSync
        {
            VkSemaphore semaphore = VK_NULL_HANDLE;
            uint64_t frame = 0;
            VkFence fence = VK_NULL_HANDLE; // Signalled with the semaphore; null where the latency bound is the display.
        };

        // An image whose acquire fence had not signalled by acquire's deadline. It stays the swapchain's: acquired from
        // Vulkan, not handed to the caller, its semaphore not yet waited on.
        struct KeptAcquire
        {
            uint32_t image;
            size_t sync; // Its index in the generation's acquirePool.
        };

        struct PendingAcquire
        {
            VkSemaphore semaphore;
            VkCommandBuffer transition;
        };

        struct PresentSync
        {
            VkSemaphore semaphore = VK_NULL_HANDLE;
            VkFence fence = VK_NULL_HANDLE;
        };

        struct SwapchainGeneration
        {
            VkSwapchainKHR handle = VK_NULL_HANDLE;
            std::vector<NativeTexture> images;
            VkCommandPool acquireCommandPool = VK_NULL_HANDLE;
            std::vector<VkCommandBuffer> acquireBuffers;
            std::vector<bool> acquiredOnce; // Published with the wait. Initialization and retirement own the generation.
            std::deque<PresentSync> presents;
            std::deque<AcquireSync> acquirePool;
            std::vector<PresentSync> presentPool;
            std::optional<KeptAcquire> kept;
            uint64_t lastPresentId = 0;
            uint64_t waitedPresentId = 0;
            uint64_t retiredFrame = 0;
            uint64_t deferredRetirements = 0;
        };

        enum class SwapchainStatus : uint8_t
        {
            Ready,
            OutOfDate,
            SurfaceLost
        };
    } // namespace vulkan

    struct SwapchainImpl
    {
        core::SwapchainCore core;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        uint32_t requestedImages = 0;
        uint32_t imageIndex = 0;
        uint64_t presentId = 0;
        VkExtent2D maxImageExtent = {}; // Optimal 2D format extent and framebuffer limits for color attachments.
        vulkan::SwapchainStatus status = vulkan::SwapchainStatus::Ready;
        bool imagesAccepted = false; // SwapchainDesc::latencyBound is Images.
        bool waitsOffered = false;   // The device offers present waits to this swapchain.
        bool waitsIgnored = false;   // A test took them away; the present IDs stay for the test.
        // What bounds the queue, decided by the first generation from the device and the surface, and kept.
        std::optional<LatencyBound> bound;
        bool presentIds = false; // The native swapchains carry present IDs.
        bool warnedImageCount = false;
        bool pendingResize = false; // core.extent holds the request while current's last present is pending.
        vulkan::SwapchainGeneration current;
        // A generation's movable deque can throw on MSVC. Retiring a node leaves the other generations in place.
        std::list<vulkan::SwapchainGeneration> previous;
        bool retired = false;

        static SwapchainImpl& of(Swapchain swapchain);
        static Swapchain wrap(SwapchainImpl* impl);
    };

    namespace vulkan {
        struct AcquireSubmit
        {
            std::vector<VkSemaphoreSubmitInfo> waits;
            std::vector<VkCommandBufferSubmitInfo> buffers;
        };

        struct PresentationState
        {
            // Compute acquire handoffs and aliased slots share the spare's submit lock.
            VkQueue spareQueue = VK_NULL_HANDLE;
            std::mutex* spareSubmitLock = nullptr;
            VkSemaphore spareProgress = VK_NULL_HANDLE;
            // Orders endFrame with mapTiles on the graphics VkQueue, the only pair of callers that chapter 01
            // lets overlap on this queue. With a spare, graphics submit and present take no RojoRHI queue lock.
            // Lock order is graphicsQueueLock then acquireMutex, or spareSubmitLock then acquireMutex.
            // The graphics and spare queue locks are never held together.
            std::mutex graphicsQueueLock;
            // Creation and destruction reserve their windows. A live entry reserves its window during resize.
            // This mutex is released before any WSI call, except where Android's frame-slot reuse frees a swapchain.
            std::mutex mutex;
            std::vector<std::unique_ptr<SwapchainImpl>> swapchains;
            std::vector<const void*> windowsInSetup;
            // Set after endFrame enqueues the graphics batch with the frame signal and any remaining acquires.
            std::atomic<uint64_t> submittedFrame = 0;
            // Shared by every generation. Published before any image can be acquired.
            VkCommandPool acquireBarrierPool = VK_NULL_HANDLE;
            VkCommandBuffer acquireBarrier = VK_NULL_HANDLE;
            // Guards pending acquires and the progress values of the last batches that consumed them.
            std::mutex acquireMutex;
            std::vector<PendingAcquire> pendingAcquires;
            std::atomic<bool> acquiresPending = false;
            uint64_t graphicsAcquireConsumed = 0;
            // Written under acquireMutex, with a lock-free read for graphics submission.
            std::atomic<uint64_t> spareAcquireConsumed = 0;
            // Scratch and the last enqueued wait belong to the serialized graphics path.
            uint64_t graphicsWaitedForSpare = 0;
            AcquireSubmit graphicsAcquires;
            std::vector<VkSemaphoreSubmitInfo> graphicsSignals;
            // The spare submit lock guards this scratch through the handoff and any Compute wait that uses it.
            AcquireSubmit spareAcquires;
        };

#if defined(_WIN32)
        bool isWindowSurface(const void* surface); // Android has no check that is safe on an arbitrary pointer.
#endif
        // The graphics queue is already serialized. Drains pending acquires and waits for any spare handoffs
        // that graphics has yet to wait for. Signals graphics progress only if this batch consumed acquires.
        void submitGraphicsWithAcquires(
            QueueImpl& queue,
            std::span<const VkSemaphoreSubmitInfo> waits,
            std::span<const VkSemaphoreSubmitInfo> signals,
            std::span<const VkCommandBufferSubmitInfo> buffers,
            std::string_view entry
        );
        // Submits pending acquires on the spare queue and appends the acquire progress waits for Compute.
        // The caller holds the spare submit lock.
        std::span<const VkSemaphoreSubmitInfo> submitSpareAcquires(
            DeviceImpl& device, std::span<const VkSemaphoreSubmitInfo> waits, VkPipelineStageFlags2 stages
        );
        Result<void> retireSwapchains(DeviceImpl& device, uint64_t frame);
        void releaseSwapchains(DeviceImpl& device, bool deviceLost);
    } // namespace vulkan
} // namespace rojoRHI

#endif
