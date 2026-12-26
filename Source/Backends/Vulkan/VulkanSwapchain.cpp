//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanSwapchain.cpp
/// @brief Implements Vulkan swapchain creation, acquisition, resizing and retirement; `VulkanPresentation.h` declares it.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanPresentation.h"

#include "Base/Assert.h"
#include "Core/Swapchains.h"
#include "TestSeams.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace rojoRHI {
#if defined(ROJORHI_VULKAN_PRESENTS)
    namespace {
        using namespace vulkan;
        using Clock = std::chrono::steady_clock;
        constexpr VkPipelineStageFlags2 kAcquireStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        constexpr auto kAcquireTimeout = std::chrono::seconds(1);

        uint64_t remainingNs(Clock::time_point deadline)
        {
            const auto remaining = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - Clock::now()).count();
            return remaining > 0 ? static_cast<uint64_t>(remaining) : 0;
        }

        // The window system's part of presentation: the surface of a window, the transform an image is presented with and
        // the color spaces offered. The rest of the file is the same on every platform.
#if defined(_WIN32)
        Result<void> createPlatformSurface(DeviceImpl& device, void* window, VkSurfaceKHR& surface)
        {
            VkWin32SurfaceCreateInfoKHR info{ VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR };
            info.hwnd = static_cast<HWND>(window);
            // VUID-VkWin32SurfaceCreateInfoKHR-hinstance-01307 requires a valid instance for this Win32 window.
            info.hinstance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(info.hwnd, GWLP_HINSTANCE));
            if (info.hinstance == nullptr)
            {
                return std::unexpected(Error{ ErrorCategory::DriverFailure, "the HWND has no Win32 module instance" });
            }
            const VkResult made = device.vki.vkCreateWin32SurfaceKHR(device.instance, &info, nullptr, &surface);
            if (made != VK_SUCCESS)
            {
                surface = VK_NULL_HANDLE;
                return std::unexpected(failure(made, "vkCreateWin32SurfaceKHR"));
            }
            return {};
        }

        // The current transform is supported, as required by VUID-VkSwapchainCreateInfoKHR-preTransform-01279.
        VkSurfaceTransformFlagBitsKHR preTransformOf(const VkSurfaceCapabilitiesKHR& caps)
        {
            return caps.currentTransform;
        }

        bool presentsColorSpace(ColorSpace)
        {
            return true;
        }
#else
        // A window takes one producer: another device's swapchain, one of the caller's own, EGL or a canvas.
        std::unexpected<Error> windowHeld(std::string_view call)
        {
            return std::unexpected(
                Error{ ErrorCategory::Unsupported,
                       std::format(
                           "Vulkan swapchain creation: another surface or producer holds the window ({} failed with VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)", call
                       ) }
            );
        }

        Result<void> createPlatformSurface(DeviceImpl& device, void* window, VkSurfaceKHR& surface)
        {
            VkAndroidSurfaceCreateInfoKHR info{ VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR };
            info.window = static_cast<ANativeWindow*>(window);
            const VkResult made = device.vki.vkCreateAndroidSurfaceKHR(device.instance, &info, nullptr, &surface);
            if (made == VK_SUCCESS)
            {
                return {};
            }
            surface = VK_NULL_HANDLE;
            if (made == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)
            {
                return windowHeld("vkCreateAndroidSurfaceKHR");
            }
            return std::unexpected(failure(made, "vkCreateAndroidSurfaceKHR"));
        }

        // The compositor rotates: the consumer renders for the window as it is, whatever the display's rotation. Where the
        // surface's current transform differs, a present returns VK_SUBOPTIMAL_KHR, which is a success here.
        VkSurfaceTransformFlagBitsKHR preTransformOf(const VkSurfaceCapabilitiesKHR&)
        {
            return VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        }

        // HDR and wide gamut are not offered on Android, whatever the surface lists.
        bool presentsColorSpace(ColorSpace space)
        {
            return space == ColorSpace::SRGB;
        }
#endif

        QueueImpl& graphicsQueue(DeviceImpl& device)
        {
            return device.queues[static_cast<size_t>(QueueType::Graphics)];
        }

        DeviceImpl& deviceOf(const SwapchainImpl& swapchain)
        {
            return *static_cast<DeviceImpl*>(swapchain.core.device->retireHooks().context);
        }

        void nameObject(DeviceImpl& device, VkObjectType type, auto handle, std::string_view label)
        {
            setName(device.vki, device.device, type, reinterpret_cast<uint64_t>(handle), label);
        }

        const char* firstMissing(std::span<const std::pair<bool, const char*>> required)
        {
            for (const auto& [available, name] : required)
            {
                if (!available)
                {
                    return name;
                }
            }
            return nullptr;
        }

        // What a swapchain whose latency bound is the display needs of the device and instance.
        const char* missingExtension(const DeviceImpl& device, bool waitsIgnored)
        {
            const auto& instance = device.surfaceExtensions;
            const auto& logical = device.swapchainExtensions;
            const std::pair<bool, const char*> required[] = {
                { instance.surface, VK_KHR_SURFACE_EXTENSION_NAME },
                { instance.platformSurface, ROJORHI_VULKAN_PLATFORM_SURFACE_EXTENSION },
                { logical.swapchain, VK_KHR_SWAPCHAIN_EXTENSION_NAME },
                { instance.surfaceCapabilities2, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME },
                { logical.presentId2 && !waitsIgnored, "VK_KHR_present_id2 (presentId2)" },
                { logical.presentWait2, "VK_KHR_present_wait2 (presentWait2)" },
                { instance.surfaceMaintenance1, VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME },
                { logical.swapchainMaintenance1, "VK_KHR_swapchain_maintenance1 (swapchainMaintenance1)" },
            };
            return firstMissing(required);
        }

        // What a swapchain that accepts its images as the bound needs where it has no present waits: present fences, in
        // either form, to retire it by.
        const char* missingFenceExtension(const DeviceImpl& device)
        {
            const auto& instance = device.surfaceExtensions;
            const auto& logical = device.swapchainExtensions;
            const std::pair<bool, const char*> required[] = {
                { instance.surface, VK_KHR_SURFACE_EXTENSION_NAME },
                { instance.platformSurface, ROJORHI_VULKAN_PLATFORM_SURFACE_EXTENSION },
                { logical.swapchain, VK_KHR_SWAPCHAIN_EXTENSION_NAME },
                { instance.surfaceCapabilities2, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME },
                { instance.surfaceMaintenance1 || instance.surfaceMaintenance1Ext, "VK_KHR_surface_maintenance1 or VK_EXT_surface_maintenance1" },
                { logical.presentFences(), "VK_KHR_swapchain_maintenance1 or VK_EXT_swapchain_maintenance1 (swapchainMaintenance1)" },
            };
            return firstMissing(required);
        }

        VkColorSpaceKHR colorSpaceOf(ColorSpace space)
        {
            switch (space)
            {
            case ColorSpace::SRGB: return VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
            case ColorSpace::ExtendedLinear: return VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
            case ColorSpace::HDR10: return VK_COLOR_SPACE_HDR10_ST2084_EXT;
            }
            std::unreachable();
        }

        std::string_view swapchainFormatName(Format format)
        {
            const std::span<const FormatGuarantee> formats = formatGuarantees();
            const auto entry = std::ranges::find(formats, format, &FormatGuarantee::format);
            return entry == formats.end() ? "Undefined" : entry->name;
        }

        // The requested format and color space, as a refusal names them.
        std::string formatPairName(Format format, ColorSpace space)
        {
            const std::string_view name = swapchainFormatName(format);
            switch (space)
            {
            case ColorSpace::SRGB: return std::format("{}/SRGB", name);
            case ColorSpace::ExtendedLinear: return std::format("{}/ExtendedLinear", name);
            case ColorSpace::HDR10: return std::format("{}/HDR10", name);
            }
            std::unreachable();
        }

        VkPresentModeKHR presentModeOf(PresentMode mode)
        {
            switch (mode)
            {
            case PresentMode::Fifo: return VK_PRESENT_MODE_FIFO_KHR;
            case PresentMode::Mailbox: return VK_PRESENT_MODE_MAILBOX_KHR;
            case PresentMode::Immediate: return VK_PRESENT_MODE_IMMEDIATE_KHR;
            }
            std::unreachable();
        }

        std::string_view presentModeName(PresentMode mode)
        {
            switch (mode)
            {
            case PresentMode::Fifo: return "Fifo";
            case PresentMode::Mailbox: return "Mailbox";
            case PresentMode::Immediate: return "Immediate";
            }
            std::unreachable();
        }

        void noteWsiResult(SwapchainImpl& swapchain, VkResult result)
        {
            if (result == VK_ERROR_SURFACE_LOST_KHR)
            {
                swapchain.status = SwapchainStatus::SurfaceLost;
            }
            else if (result == VK_ERROR_OUT_OF_DATE_KHR && swapchain.status != SwapchainStatus::SurfaceLost)
            {
                swapchain.status = SwapchainStatus::OutOfDate;
            }
        }

        VkSemaphore makeBinarySemaphore(DeviceImpl& device, std::string_view label)
        {
            // The default semaphore type is binary, as required for acquisition by VUID-vkAcquireNextImageKHR-semaphore-03265.
            VkSemaphoreCreateInfo info{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
            VkSemaphore semaphore = VK_NULL_HANDLE;
            requireSuccess(device.vkd.vkCreateSemaphore(device.device, &info, nullptr, &semaphore), "vkCreateSemaphore for presentation");
            core::DeviceCounts::add(device.core.counts().nativeCreateCalls);
            nameObject(device, VK_OBJECT_TYPE_SEMAPHORE, semaphore, label);
            return semaphore;
        }

        VkResult waitFence(DeviceImpl& device, VkFence fence, uint64_t timeout)
        {
            if (fence == VK_NULL_HANDLE)
            {
                return VK_SUCCESS;
            }
            const VkResult result = device.vkd.vkWaitForFences(device.device, 1, &fence, VK_TRUE, timeout);
            core::DeviceCounts::add(device.core.counts().nativeHostCalls);
            return result;
        }

        VkResult presentFenceStatus(DeviceImpl& device, VkFence fence)
        {
            if (fence == VK_NULL_HANDLE)
            {
                return VK_SUCCESS;
            }
            const VkResult result = device.vkd.vkGetFenceStatus(device.device, fence);
            core::DeviceCounts::add(device.core.counts().nativeHostCalls);
            return result;
        }

        VkFence lastPresentFence(const SwapchainGeneration& generation)
        {
            // VkSwapchainPresentFenceInfoKHR guarantees that a generation's fences signal in presentation order on this queue.
            return generation.presents.empty() ? VK_NULL_HANDLE : generation.presents.back().fence;
        }

        // Returns the index of a sync in the generation's pool whose semaphore, and whose fence where it has one, are unused.
        size_t takeAcquireSync(DeviceImpl& device, SwapchainImpl& swapchain)
        {
            auto& pool = swapchain.current.acquirePool;
            const bool fenced = swapchain.bound == LatencyBound::Images;
            if (!pool.empty())
            {
                uint64_t completed = 0;
                const VkResult queried = device.vkd.vkGetSemaphoreCounterValue(device.device, device.frames.semaphore(), &completed);
                core::DeviceCounts::add(device.core.counts().nativeHostCalls);
                requireSuccess(queried, "reading the frame timeline");
                // The frame signal follows the submit that consumed each wait. VUID-vkAcquireNextImageKHR-semaphore-01286
                // and VUID-vkAcquireNextImageKHR-semaphore-01779 require an unsignaled semaphore without pending operations.
                const auto ready = std::ranges::find_if(pool, [&](const AcquireSync& sync) { return sync.frame <= completed; });
                if (ready != pool.end())
                {
                    if (fenced)
                    {
                        // The host waited for the fence before it published the semaphore, or the acquire failed and left
                        // it unsignaled, so nothing uses it (VUID-vkAcquireNextImageKHR-fence-10066).
                        const VkResult reset = device.vkd.vkResetFences(device.device, 1, &ready->fence);
                        core::DeviceCounts::add(device.core.counts().nativeHostCalls);
                        requireSuccess(reset, "vkResetFences for swapchain acquire");
                    }
                    return static_cast<size_t>(ready - pool.begin());
                }
            }
            AcquireSync sync{ makeBinarySemaphore(device, swapchain.core.label + ".acquire"), 0 };
            if (fenced)
            {
                VkFenceCreateInfo info{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
                requireSuccess(device.vkd.vkCreateFence(device.device, &info, nullptr, &sync.fence), "vkCreateFence for swapchain acquire");
                core::DeviceCounts::add(device.core.counts().nativeCreateCalls);
                nameObject(device, VK_OBJECT_TYPE_FENCE, sync.fence, swapchain.core.label + ".acquire.fence");
            }
            pool.push_back(sync);
            return pool.size() - 1;
        }

        // The fence of the image the generation kept, which nothing else covers: it was acquired and never presented.
        VkFence keptFence(const SwapchainGeneration& generation)
        {
            return generation.kept ? generation.acquirePool[generation.kept->sync].fence : VK_NULL_HANDLE;
        }

        // Return the native release call count so retirement and resize can count their releases after they run.
        uint64_t dropGenerationObjects(DeviceImpl& device, SwapchainGeneration& generation)
        {
            uint64_t released = 0;
            // The frame covers the pool's buffers (VUID-vkDestroyCommandPool-commandPool-00041).
            // The frame and present fences cover the views and swapchain (VUID-vkDestroyImageView-imageView-01026
            // and VUID-vkDestroySwapchainKHR-swapchain-01282). Vulkan owns the images themselves.
            if (generation.acquireCommandPool != VK_NULL_HANDLE)
            {
                device.vkd.vkDestroyCommandPool(device.device, std::exchange(generation.acquireCommandPool, VK_NULL_HANDLE), nullptr);
                ++released;
            }
            for (const NativeTexture& image : generation.images)
            {
                if (image.attachmentViewCount != 0)
                {
                    device.vkd.vkDestroyImageView(device.device, image.attachmentViews[0], nullptr);
                    ++released;
                }
            }
            generation.images.clear();
            generation.acquireBuffers.clear();
            generation.acquiredOnce.clear();
            for (const PresentSync& sync : generation.presents)
            {
                device.vkd.vkDestroyFence(device.device, sync.fence, nullptr);
                device.vkd.vkDestroySemaphore(device.device, sync.semaphore, nullptr);
                released += 2;
            }
            generation.presents.clear();
            for (const AcquireSync& sync : generation.acquirePool)
            {
                device.vkd.vkDestroySemaphore(device.device, sync.semaphore, nullptr);
                ++released;
                if (sync.fence != VK_NULL_HANDLE)
                {
                    device.vkd.vkDestroyFence(device.device, sync.fence, nullptr);
                    ++released;
                }
            }
            generation.kept.reset();
            for (const PresentSync& sync : generation.presentPool)
            {
                device.vkd.vkDestroyFence(device.device, sync.fence, nullptr);
                device.vkd.vkDestroySemaphore(device.device, sync.semaphore, nullptr);
                released += 2;
            }
            generation.acquirePool.clear();
            generation.presentPool.clear();
            return released;
        }

        void releaseGenerationObjects(DeviceImpl& device, SwapchainGeneration& generation)
        {
            core::DeviceCounts::add(device.core.counts().nativeCreateCalls, dropGenerationObjects(device, generation));
            core::DeviceCounts::add(device.core.counts().deferredRetired, std::exchange(generation.deferredRetirements, 0));
        }

        uint64_t dropGeneration(DeviceImpl& device, SwapchainGeneration& generation)
        {
            uint64_t released = dropGenerationObjects(device, generation);
            if (generation.handle != VK_NULL_HANDLE)
            {
                device.vkd.vkDestroySwapchainKHR(device.device, std::exchange(generation.handle, VK_NULL_HANDLE), nullptr);
                ++released;
            }
            return released;
        }

        uint64_t dropSwapchain(DeviceImpl& device, SwapchainImpl& swapchain)
        {
            uint64_t released = dropGeneration(device, swapchain.current);
            for (SwapchainGeneration& previous : swapchain.previous)
            {
                released += dropGeneration(device, previous);
            }
            if (swapchain.surface != VK_NULL_HANDLE)
            {
                // VUID-vkDestroySurfaceKHR-surface-01266 requires destroying every generation before the surface.
                device.vki.vkDestroySurfaceKHR(device.instance, swapchain.surface, nullptr);
                ++released;
            }
            return released;
        }

        // Destroys a swapchain whose work has passed, with its surface, and counts its deferred releases as retired.
        void freeSwapchain(DeviceImpl& device, SwapchainImpl& swapchain)
        {
            releaseGenerationObjects(device, swapchain.current);
            for (SwapchainGeneration& generation : swapchain.previous)
            {
                releaseGenerationObjects(device, generation);
            }
            core::DeviceCounts::add(device.core.counts().nativeCreateCalls, dropSwapchain(device, swapchain));
        }

        Result<bool> generationFramesPassed(DeviceImpl& device, const SwapchainGeneration& generation)
        {
            // The frame signal must have been submitted on the host and passed on the device.
            if (generation.retiredFrame > device.presentation.submittedFrame.load(std::memory_order_acquire))
            {
                return false;
            }
            if (generation.retiredFrame != 0)
            {
                uint64_t completed = 0;
                const VkResult queried = device.vkd.vkGetSemaphoreCounterValue(device.device, device.frames.semaphore(), &completed);
                core::DeviceCounts::add(device.core.counts().nativeHostCalls);
                if (queried != VK_SUCCESS)
                {
                    return std::unexpected(failure(queried, "vkGetSemaphoreCounterValue for swapchain retirement"));
                }
                return completed >= generation.retiredFrame;
            }
            return true;
        }

        Result<bool> generationWorkPassed(DeviceImpl& device, const SwapchainGeneration& generation)
        {
            Result<bool> framesPassed = generationFramesPassed(device, generation);
            if (!framesPassed || !*framesPassed)
            {
                return framesPassed;
            }
            for (const VkFence fence : { lastPresentFence(generation), keptFence(generation) })
            {
                const VkResult status = presentFenceStatus(device, fence);
                if (status == VK_NOT_READY)
                {
                    return false;
                }
                if (status != VK_SUCCESS)
                {
                    return std::unexpected(failure(status, "vkGetFenceStatus for swapchain retirement"));
                }
            }
            return true;
        }

#if defined(__ANDROID__)
        // Whether nothing on the device or in the presentation engine uses any generation of `swapchain`.
        Result<bool> swapchainWorkPassed(DeviceImpl& device, const SwapchainImpl& swapchain)
        {
            Result<bool> passed = generationWorkPassed(device, swapchain.current);
            for (auto previous = swapchain.previous.begin(); passed && *passed && previous != swapchain.previous.end(); ++previous)
            {
                passed = generationWorkPassed(device, *previous);
            }
            return passed;
        }
#endif

        Result<void> dropPassedGenerations(DeviceImpl& device, SwapchainImpl& swapchain)
        {
            std::list<SwapchainGeneration> passed;
            {
                std::lock_guard lock(device.presentation.mutex);
                std::vector<std::list<SwapchainGeneration>::iterator> ready;
                for (auto generation = swapchain.previous.begin(); generation != swapchain.previous.end(); ++generation)
                {
                    Result<bool> workPassed = generationWorkPassed(device, *generation);
                    if (!workPassed)
                    {
                        return std::unexpected(std::move(workPassed.error()));
                    }
                    if (*workPassed)
                    {
                        ready.push_back(generation);
                    }
                }
                for (const auto generation : ready)
                {
                    passed.splice(passed.end(), swapchain.previous, generation);
                }
            }
            for (SwapchainGeneration& generation : passed)
            {
                releaseGenerationObjects(device, generation);
                core::DeviceCounts::add(device.core.counts().nativeCreateCalls, dropGeneration(device, generation));
            }
            return {};
        }

        VkResult waitForPresentationRetirement(DeviceImpl& device, const SwapchainImpl& swapchain, std::optional<Clock::time_point> deadline = std::nullopt)
        {
            const auto waitOne = [&](VkFence fence) {
                if (deadline)
                {
                    const VkResult status = presentFenceStatus(device, fence);
                    if (status != VK_NOT_READY)
                    {
                        return status;
                    }
                }
                return waitFence(device, fence, deadline ? remainingNs(*deadline) : UINT64_MAX);
            };
            const auto wait = [&](const SwapchainGeneration& generation) {
                const VkResult presented = waitOne(lastPresentFence(generation));
                return presented != VK_SUCCESS ? presented : waitOne(keptFence(generation));
            };
            for (const SwapchainGeneration& previous : swapchain.previous)
            {
                if (const VkResult waited = wait(previous); waited != VK_SUCCESS)
                {
                    return waited;
                }
            }
            return wait(swapchain.current);
        }

        Result<void> recordAcquireBarrier(DeviceImpl& device, VkCommandBuffer commands, VkImage image)
        {
            VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            // The execution barrier can still be pending on an earlier submission (VUID-vkQueueSubmit2-commandBuffer-03875).
            begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
            if (const VkResult result = device.vkd.vkBeginCommandBuffer(commands, &begin); result != VK_SUCCESS)
            {
                return std::unexpected(failure(result, "vkBeginCommandBuffer for swapchain acquire"));
            }

            // The semaphore wait reaches CAO. The barrier's CAO destination scope reaches later commands on this queue
            // in submission order, where swapchain image barriers include CAO in their source scope.
            VkDependencyInfo dependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
            VkMemoryBarrier2 execution{ VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
            VkImageMemoryBarrier2 transition{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
            if (image == VK_NULL_HANDLE)
            {
                execution.srcStageMask = kAcquireStage;
                execution.dstStageMask = kAcquireStage;
                dependency.memoryBarrierCount = 1;
                dependency.pMemoryBarriers = &execution;
            }
            else
            {
                // A first acquire can be presented without rendering. Layout writes are automatically made available,
                // and vkQueuePresentKHR makes available writes visible to the presentation engine.
                transition.srcStageMask = kAcquireStage;
                transition.dstStageMask = kAcquireStage;
                transition.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                transition.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
                transition.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                transition.image = image;
                transition.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                dependency.imageMemoryBarrierCount = 1;
                dependency.pImageMemoryBarriers = &transition;
            }
            device.vkd.vkCmdPipelineBarrier2(commands, &dependency);

            if (const VkResult result = device.vkd.vkEndCommandBuffer(commands); result != VK_SUCCESS)
            {
                return std::unexpected(failure(result, "vkEndCommandBuffer for swapchain acquire"));
            }
            return {};
        }

        Result<void> allocateAcquireBuffers(DeviceImpl& device, VkCommandPool& pool, std::span<VkCommandBuffer> buffers, std::string_view label)
        {
            VkCommandPoolCreateInfo info{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
            info.queueFamilyIndex = graphicsQueue(device).slot.family;
            if (const VkResult result = device.vkd.vkCreateCommandPool(device.device, &info, nullptr, &pool); result != VK_SUCCESS)
            {
                pool = VK_NULL_HANDLE;
                return std::unexpected(failure(result, "vkCreateCommandPool for swapchain acquire"));
            }
            core::DeviceCounts::add(device.core.counts().nativeCreateCalls);
            nameObject(device, VK_OBJECT_TYPE_COMMAND_POOL, pool, label);

            VkCommandBufferAllocateInfo allocation{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            allocation.commandPool = pool;
            allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocation.commandBufferCount = static_cast<uint32_t>(buffers.size());
            if (const VkResult result = device.vkd.vkAllocateCommandBuffers(device.device, &allocation, buffers.data()); result != VK_SUCCESS)
            {
                return std::unexpected(failure(result, "vkAllocateCommandBuffers for swapchain acquire"));
            }
            core::DeviceCounts::add(device.core.counts().nativeCreateCalls);
            return {};
        }

        // This shared buffer is initialized once and stays live until the device is idle at teardown.
        Result<void> prepareAcquireBarrier(DeviceImpl& device)
        {
            auto& presentation = device.presentation;
            std::lock_guard lock(presentation.mutex);
            if (presentation.acquireBarrier != VK_NULL_HANDLE)
            {
                return {};
            }
            VkCommandPool pool = VK_NULL_HANDLE;
            VkCommandBuffer commands = VK_NULL_HANDLE;
            const std::string label = std::format("{}.acquire", device.core.label());
            Result<void> prepared = allocateAcquireBuffers(device, pool, { &commands, 1 }, label);
            if (prepared)
            {
                nameObject(device, VK_OBJECT_TYPE_COMMAND_BUFFER, commands, label);
                prepared = recordAcquireBarrier(device, commands, VK_NULL_HANDLE);
            }
            if (!prepared)
            {
                if (pool != VK_NULL_HANDLE)
                {
                    device.vkd.vkDestroyCommandPool(device.device, pool, nullptr);
                }
                return prepared;
            }
            presentation.acquireBarrierPool = pool;
            presentation.acquireBarrier = commands;
            return {};
        }

        Result<void> recordAcquireTransitions(DeviceImpl& device, SwapchainImpl& swapchain)
        {
            SwapchainGeneration& generation = swapchain.current;
            generation.acquireBuffers.resize(generation.images.size());
            generation.acquiredOnce.resize(generation.images.size(), false);
            if (Result<void> allocated =
                    allocateAcquireBuffers(device, generation.acquireCommandPool, generation.acquireBuffers, swapchain.core.label + ".first-acquire");
                !allocated)
            {
                return allocated;
            }

            for (size_t i = 0; i < generation.images.size(); ++i)
            {
                const VkCommandBuffer commands = generation.acquireBuffers[i];
                nameObject(device, VK_OBJECT_TYPE_COMMAND_BUFFER, commands, std::format("{}.image{}.first-acquire", swapchain.core.label, i));
                if (Result<void> recorded = recordAcquireBarrier(device, commands, generation.images[i].image); !recorded)
                {
                    return recorded;
                }
            }
            return {};
        }

        Result<void> fetchImages(DeviceImpl& device, SwapchainImpl& swapchain)
        {
            SwapchainGeneration& generation = swapchain.current;
            const auto images = enumerate<VkImage>("vkGetSwapchainImagesKHR", [&](uint32_t* count, VkImage* data) {
                const VkResult result = device.vkd.vkGetSwapchainImagesKHR(device.device, generation.handle, count, data);
                core::DeviceCounts::add(device.core.counts().nativeHostCalls);
                return result;
            });
            if (!images)
            {
                return std::unexpected(images.error());
            }
            generation.images.resize(images->size());
            for (size_t i = 0; i < images->size(); ++i)
            {
                NativeTexture& image = generation.images[i];
                image.image = (*images)[i];
                image.format = swapchain.core.format;
                image.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
                image.swapchainImage = true;
                image.attachmentLayers = 1;
                image.attachmentViews = std::make_unique<VkImageView[]>(1);
                const std::string label = std::format("{}.image{}", swapchain.core.label, i);
                nameObject(device, VK_OBJECT_TYPE_IMAGE, image.image, label);
                VkImageViewUsageCreateInfo usage;
                const VkImageViewCreateInfo info = attachmentViewInfo(image, 0, 0, image.aspect, usage);
                const VkResult result = device.vkd.vkCreateImageView(device.device, &info, nullptr, image.attachmentViews.get());
                if (result != VK_SUCCESS)
                {
                    return std::unexpected(failure(result, "vkCreateImageView for swapchain"));
                }
                image.attachmentViewCount = 1;
                core::DeviceCounts::add(device.core.counts().nativeCreateCalls);
                nameObject(device, VK_OBJECT_TYPE_IMAGE_VIEW, image.attachmentViews[0], label + ".rtv");
            }
            if (Result<void> recorded = recordAcquireTransitions(device, swapchain); !recorded)
            {
                return recorded;
            }
            if (Result<void> prepared = prepareAcquireBarrier(device); !prepared)
            {
                return prepared;
            }
            swapchain.core.images.resize(images->size());
            swapchain.core.next = 0;
            return {};
        }

        bool unspecifiedExtent(VkExtent2D extent)
        {
            return extent.width == UINT32_MAX && extent.height == UINT32_MAX;
        }

        bool waitForLastPresent(DeviceImpl& device, SwapchainImpl& swapchain, uint64_t timeout)
        {
            SwapchainGeneration& generation = swapchain.current;
            if (generation.lastPresentId <= generation.waitedPresentId)
            {
                return true;
            }
            VkPresentWait2InfoKHR wait{ VK_STRUCTURE_TYPE_PRESENT_WAIT_2_INFO_KHR };
            wait.presentId = generation.lastPresentId;
            wait.timeout = timeout;
            const VkResult result = device.vkd.vkWaitForPresent2KHR(device.device, generation.handle, &wait);
            core::DeviceCounts::add(device.core.counts().nativeHostCalls);
            if (result == VK_TIMEOUT)
            {
                return false;
            }
            if (result == VK_ERROR_SURFACE_LOST_KHR)
            {
                noteWsiResult(swapchain, result);
                swapchain.pendingResize = false;
                return false;
            }
            // An out-of-date swapchain will present nothing more. Its fences still govern resource retirement.
            if (result != VK_SUBOPTIMAL_KHR && result != VK_ERROR_OUT_OF_DATE_KHR)
            {
                requireSuccess(result, "vkWaitForPresent2KHR for swapchain recreation");
            }
            generation.waitedPresentId = wait.presentId;
            return true;
        }

        void markExtentUnavailable(SwapchainImpl& swapchain, std::optional<Extent2D> requestedExtent, std::string_view reason)
        {
            // Keep any handle Vulkan has not retired so a later recreation can pass it as oldSwapchain.
            if (swapchain.status != SwapchainStatus::SurfaceLost)
            {
                swapchain.status = SwapchainStatus::OutOfDate;
            }
            swapchain.core.noImages = true;
            swapchain.core.images.clear();
            if (requestedExtent)
            {
                ROJORHI_LOG_WARN("Swapchain::resize of \"{}\" to {} x {}: {}", swapchain.core.label, requestedExtent->width, requestedExtent->height, reason);
            }
            else
            {
                ROJORHI_LOG_WARN("Vulkan swapchain \"{}\": {}", swapchain.core.label, reason);
            }
        }

        Result<VkExtent2D> queryMaxImageExtent(DeviceImpl& device, const SwapchainImpl& swapchain, const VkSwapchainCreateInfoKHR& create)
        {
            VkPhysicalDeviceImageFormatInfo2 info{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2 };
            info.format = create.imageFormat;
            info.type = VK_IMAGE_TYPE_2D;
            info.tiling = VK_IMAGE_TILING_OPTIMAL;
            info.usage = create.imageUsage;
            VkImageFormatProperties2 properties{ VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 };
            const VkResult result = device.vki.vkGetPhysicalDeviceImageFormatProperties2(device.physical, &info, &properties);
            core::DeviceCounts::add(device.core.counts().nativeHostCalls);
            if (result == VK_ERROR_FORMAT_NOT_SUPPORTED)
            {
                return unsupported(
                    std::format(
                        "swapchain format {} at extent {}x{}",
                        formatPairName(swapchain.core.format, swapchain.core.colorSpace),
                        create.imageExtent.width,
                        create.imageExtent.height
                    )
                );
            }
            if (result != VK_SUCCESS)
            {
                return std::unexpected(failure(result, "vkGetPhysicalDeviceImageFormatProperties2 for swapchain creation"));
            }
            const VkExtent3D max = properties.imageFormatProperties.maxExtent;
            const VkPhysicalDeviceLimits& limits = device.floor.properties.core.properties.limits;
            // VUID-VkImageCreateInfo-usage-00964 and -00965 also limit color attachments to the framebuffer extent.
            return VkExtent2D{ std::min(max.width, limits.maxFramebufferWidth), std::min(max.height, limits.maxFramebufferHeight) };
        }

        Result<void> createGeneration(
            DeviceImpl& device, SwapchainImpl& swapchain, std::optional<Extent2D> requestedExtent = std::nullopt, SwapchainImpl* replaced = nullptr
        )
        {
            VkPhysicalDeviceSurfaceInfo2KHR surfaceInfo{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR };
            surfaceInfo.surface = swapchain.surface;
            VkSurfaceCapabilitiesPresentWait2KHR waitCaps{ VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR };
            VkSurfaceCapabilitiesPresentId2KHR idCaps{ VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR, &waitCaps };
            VkSurfaceCapabilities2KHR capabilities{ VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR };
            // The structures are chained only where the device has their extensions and the answer is used.
            if (device.swapchainExtensions.presentWait2 && (swapchain.waitsOffered || swapchain.waitsIgnored))
            {
                capabilities.pNext = &idCaps;
            }
            const VkResult queried = device.vki.vkGetPhysicalDeviceSurfaceCapabilities2KHR(device.physical, &surfaceInfo, &capabilities);
            core::DeviceCounts::add(device.core.counts().nativeHostCalls);
            if (queried != VK_SUCCESS)
            {
                noteWsiResult(swapchain, queried);
                return std::unexpected(failure(queried, "vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
            }
            const bool surfaceWaits = idCaps.presentId2Supported == VK_TRUE && waitCaps.presentWait2Supported == VK_TRUE;
            if (!swapchain.bound)
            {
                // The display wherever the device and the surface offer present waits, whichever bound was asked for.
                swapchain.bound = swapchain.imagesAccepted && !(swapchain.waitsOffered && surfaceWaits) ? LatencyBound::Images : LatencyBound::Display;
                swapchain.presentIds = surfaceWaits && (swapchain.bound == LatencyBound::Display || swapchain.waitsIgnored);
            }
            const bool byImages = swapchain.bound == LatencyBound::Images;
            if (!byImages && idCaps.presentId2Supported != VK_TRUE)
            {
                return unsupported("the surface capability presentId2Supported (VK_KHR_present_id2)");
            }
            if (!byImages && waitCaps.presentWait2Supported != VK_TRUE)
            {
                return unsupported("the surface capability presentWait2Supported (VK_KHR_present_wait2)");
            }
            // Without a wait the queue is bounded by the images, which only Fifo was measured to hold.
            if (byImages && swapchain.core.mode != PresentMode::Fifo)
            {
                return unsupported(std::format("present mode {} without present waits (PresentMode::Fifo only)", presentModeName(swapchain.core.mode)));
            }
            const VkSurfaceCapabilitiesKHR& caps = capabilities.surfaceCapabilities;
            // VUID-VkSwapchainCreateInfoKHR-minImageCount-01272 permits an unbounded maximum reported as zero.
            // Bounded by its images, the swapchain takes the surface's minimum and one more for each present past the first.
            const uint32_t minImages = byImages ? caps.minImageCount + swapchain.core.maxLatency - 1 : std::max(swapchain.requestedImages, caps.minImageCount);
            if (caps.maxImageCount != 0 && minImages > caps.maxImageCount)
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported,
                           byImages ? std::format(
                                          "maxLatency {} without present waits needs {} images, above the surface's maxImageCount {}",
                                          swapchain.core.maxLatency,
                                          minImages,
                                          caps.maxImageCount
                                      )
                                    : std::format("imageCount {} exceeds the surface's maxImageCount {}", swapchain.requestedImages, caps.maxImageCount) }
                );
            }

            const VkFormat format = nativeFormat(swapchain.core.format);
            const VkColorSpaceKHR space = colorSpaceOf(swapchain.core.colorSpace);
            const VkPresentModeKHR mode = presentModeOf(swapchain.core.mode);
            const auto formats = enumerate<VkSurfaceFormatKHR>("vkGetPhysicalDeviceSurfaceFormatsKHR", [&](uint32_t* count, VkSurfaceFormatKHR* data) {
                const VkResult result = device.vki.vkGetPhysicalDeviceSurfaceFormatsKHR(device.physical, swapchain.surface, count, data);
                core::DeviceCounts::add(device.core.counts().nativeHostCalls);
                noteWsiResult(swapchain, result);
                return result;
            });
            if (!formats)
            {
                return std::unexpected(formats.error());
            }
            // VUID-VkSwapchainCreateInfoKHR-imageFormat-01273 requires one advertised format and color space pair.
            if (!std::ranges::any_of(*formats, [&](const VkSurfaceFormatKHR& entry) { return entry.format == format && entry.colorSpace == space; }))
            {
                Error refused =
                    unsupported(std::format("the surface format and color space {}", formatPairName(swapchain.core.format, swapchain.core.colorSpace))).error();
                if (swapchain.core.colorSpace == ColorSpace::SRGB)
                {
                    refused.message += "; for ColorSpace::SRGB state Capabilities::sdrSwapchainFormat";
                }
                return std::unexpected(std::move(refused));
            }
            const auto modes = enumerate<VkPresentModeKHR>("vkGetPhysicalDeviceSurfacePresentModesKHR", [&](uint32_t* count, VkPresentModeKHR* data) {
                const VkResult result = device.vki.vkGetPhysicalDeviceSurfacePresentModesKHR(device.physical, swapchain.surface, count, data);
                core::DeviceCounts::add(device.core.counts().nativeHostCalls);
                noteWsiResult(swapchain, result);
                return result;
            });
            if (!modes)
            {
                return std::unexpected(modes.error());
            }
            // VUID-VkSwapchainCreateInfoKHR-presentMode-01281 requires a present mode returned for this surface.
            if (std::ranges::find(*modes, mode) == modes->end())
            {
                return unsupported(std::format("the surface present mode {}", presentModeName(swapchain.core.mode)));
            }
            // VUID-VkSwapchainCreateInfoKHR-preTransform-01279 requires a supported transform.
            const VkSurfaceTransformFlagBitsKHR preTransform = preTransformOf(caps);
            if ((caps.supportedTransforms & preTransform) == 0)
            {
                return unsupported("the identity pre-transform on the surface");
            }
            // Creation uses the surface extent. Resize uses the requested extent.
            const bool unspecified = unspecifiedExtent(caps.currentExtent);
            const VkExtent2D surfaceExtent = unspecified ? VkExtent2D{} : caps.currentExtent;
            const VkExtent2D extent = requestedExtent ? VkExtent2D{ requestedExtent->width, requestedExtent->height } : surfaceExtent;
            if (extent.width == 0 || extent.height == 0)
            {
                // VUID-VkSwapchainCreateInfoKHR-imageExtent-01689 excludes zero. Keep a prior handle for the next nonzero resize.
                swapchain.core.extent = {};
                swapchain.core.images.clear();
                return {};
            }
            // VUID-VkSwapchainCreateInfoKHR-presentMode-01427 requires the chosen usage to be supported for these modes.
            if ((caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == 0)
            {
                return unsupported("VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT on the surface");
            }

            VkSwapchainCreateInfoKHR info{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
            // The flags allow present IDs and waits as required by VUID-VkPresentId2KHR-None-10820 and VUID-vkWaitForPresent2KHR-None-10816.
            info.flags = swapchain.presentIds ? VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR | VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR : 0;
            info.surface = swapchain.surface;
            // VUID-VkSwapchainCreateInfoKHR-presentMode-02839 requires at least the surface minimum for these modes.
            info.minImageCount = minImages;
            info.imageFormat = format;
            info.imageColorSpace = space;
            info.imageExtent = extent;
            info.imageArrayLayers = 1;
            info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            // EXCLUSIVE image ownership is per family. Rendering and presentation use the same family.
            info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
            info.preTransform = preTransform;
            // Opaque is the lowest bit. VUID-VkSwapchainCreateInfoKHR-compositeAlpha-01280 requires an advertised bit.
            info.compositeAlpha = static_cast<VkCompositeAlphaFlagBitsKHR>(1u << std::countr_zero(caps.supportedCompositeAlpha));
            info.presentMode = mode;
            // Fragment shaders can store and use atomics. D3D12 and Metal 4 run every fragment.
            info.clipped = VK_FALSE;
            if (swapchain.maxImageExtent.width == 0)
            {
                const Result<VkExtent2D> max = queryMaxImageExtent(device, swapchain, info);
                if (!max)
                {
                    return std::unexpected(max.error());
                }
                swapchain.maxImageExtent = *max;
            }
            const VkExtent2D limit = swapchain.maxImageExtent;
            // VUID-VkSwapchainCreateInfoKHR-imageFormat-01778 requires support for the implied image creation parameters.
            if (extent.width > limit.width || extent.height > limit.height)
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported,
                           std::format(
                               "swapchain format {} extent {}x{} exceeds the image limit {}x{} (format maxExtent and framebuffer limits)",
                               formatPairName(swapchain.core.format, swapchain.core.colorSpace),
                               extent.width,
                               extent.height,
                               limit.width,
                               limit.height
                           ) }
                );
            }

            VkSurfacePresentModeKHR presentMode{ VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_KHR };
            presentMode.presentMode = mode;
            surfaceInfo.pNext = &presentMode;
            VkSurfacePresentScalingCapabilitiesKHR scalingCaps{ VK_STRUCTURE_TYPE_SURFACE_PRESENT_SCALING_CAPABILITIES_KHR };
            VkSurfaceCapabilities2KHR modeCapabilities{ VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR, &scalingCaps };
            const VkResult queriedScaling = device.vki.vkGetPhysicalDeviceSurfaceCapabilities2KHR(device.physical, &surfaceInfo, &modeCapabilities);
            core::DeviceCounts::add(device.core.counts().nativeHostCalls);
            if (queriedScaling != VK_SUCCESS)
            {
                noteWsiResult(swapchain, queriedScaling);
                return std::unexpected(failure(queriedScaling, "vkGetPhysicalDeviceSurfaceCapabilities2KHR for present scaling"));
            }
            // VUID-VkSwapchainPresentScalingCreateInfoKHR-scalingBehavior-07770 requires support for this mode.
            const bool stretch = (scalingCaps.supportedPresentScaling & VK_PRESENT_SCALING_STRETCH_BIT_KHR) != 0;
            VkSwapchainPresentScalingCreateInfoKHR scaling{ VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_SCALING_CREATE_INFO_KHR };
            const VkExtent2D min = stretch ? scalingCaps.minScaledImageExtent : caps.minImageExtent;
            const VkExtent2D max = stretch ? scalingCaps.maxScaledImageExtent : caps.maxImageExtent;
            // VUID-VkSwapchainCreateInfoKHR-pNext-07782 uses scaled bounds. Each endpoint can be unspecified independently.
            const bool below = (!stretch || !unspecifiedExtent(min)) && (extent.width < min.width || extent.height < min.height);
            const bool above = (!stretch || !unspecifiedExtent(max)) && (extent.width > max.width || extent.height > max.height);
            if (below || above)
            {
                markExtentUnavailable(
                    swapchain, requestedExtent, std::format("swapchain extent {}x{} is outside the surface's extent bounds", extent.width, extent.height)
                );
                return {};
            }
            if (stretch && (unspecified || extent.width != surfaceExtent.width || extent.height != surfaceExtent.height))
            {
                // Stretch fills the surface. Both gravity axes stay zero (presentGravityX-07765 and -07766).
                scaling.scalingBehavior = VK_PRESENT_SCALING_STRETCH_BIT_KHR;
                info.pNext = &scaling;
            }
            SwapchainImpl& owner = replaced != nullptr ? *replaced : swapchain;
            {
                std::lock_guard lock(device.presentation.mutex);
                info.oldSwapchain = owner.current.handle;
                if (info.oldSwapchain != VK_NULL_HANDLE)
                {
                    // Passing oldSwapchain retires it on success or failure. Frame retirement covers any pending acquire.
                    owner.current.retiredFrame = std::max(owner.current.retiredFrame, owner.core.acquiredFrame);
                    owner.previous.emplace_back(std::move(owner.current));
                    owner.current = {};
                }
                else if (!owner.previous.empty())
                {
                    // A failed native create can leave only retired handles, which cannot be passed as oldSwapchain.
                    return unsupported("Vulkan swapchain creation while retired swapchains still hold the window");
                }
            }
            const VkResult created = device.vkd.vkCreateSwapchainKHR(device.device, &info, nullptr, &swapchain.current.handle);
            if (created != VK_SUCCESS)
            {
                swapchain.current.handle = VK_NULL_HANDLE;
                noteWsiResult(swapchain, created);
#if defined(__ANDROID__)
                // Another producer can take the window after the surface was made.
                if (created == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)
                {
                    return windowHeld("vkCreateSwapchainKHR");
                }
#endif
                return std::unexpected(failure(created, "vkCreateSwapchainKHR"));
            }
            core::DeviceCounts::add(device.core.counts().nativeCreateCalls);
            nameObject(device, VK_OBJECT_TYPE_SWAPCHAIN_KHR, swapchain.current.handle, swapchain.core.label);
            swapchain.core.extent = { extent.width, extent.height };
            if (Result<void> images = fetchImages(device, swapchain); !images)
            {
                dropGeneration(device, swapchain.current);
                return images;
            }
            if (byImages && swapchain.current.images.size() > minImages && !std::exchange(swapchain.warnedImageCount, true))
            {
                ROJORHI_LOG_WARN(
                    "Vulkan swapchain \"{}\": the driver created {} images where {} were asked for, so as many more presents may wait",
                    swapchain.core.label,
                    swapchain.current.images.size(),
                    minImages
                );
            }
            // The first wait after recreation must name an ID submitted on this generation.
            swapchain.current.waitedPresentId = swapchain.presentId;
            swapchain.status = SwapchainStatus::Ready;
            return {};
        }

        void recreateSwapchain(DeviceImpl& device, SwapchainImpl& swapchain)
        {
            swapchain.pendingResize = false;
            const Extent2D extent = swapchain.core.extent;
            if (const Result<void> recreated = createGeneration(device, swapchain, extent); !recreated)
            {
                markExtentUnavailable(swapchain, extent, recreated.error().message);
            }
        }

        Result<void> createSurface(DeviceImpl& device, SwapchainImpl& swapchain)
        {
            if (Result<void> made = createPlatformSurface(device, swapchain.core.surface, swapchain.surface); !made)
            {
                return made;
            }
            core::DeviceCounts::add(device.core.counts().nativeCreateCalls);
            nameObject(device, VK_OBJECT_TYPE_SURFACE_KHR, swapchain.surface, swapchain.core.label + ".surface");
            VkBool32 supported = VK_FALSE;
            const VkResult queried =
                device.vki.vkGetPhysicalDeviceSurfaceSupportKHR(device.physical, graphicsQueue(device).slot.family, swapchain.surface, &supported);
            core::DeviceCounts::add(device.core.counts().nativeHostCalls);
            if (queried != VK_SUCCESS)
            {
                return std::unexpected(failure(queried, "vkGetPhysicalDeviceSurfaceSupportKHR"));
            }
            // Both queues use this family (VUID-vkQueuePresentKHR-pSwapchains-01292). Check it before the capability
            // queries and creation (VUID-vkGetPhysicalDeviceSurfaceCapabilities2KHR-pSurfaceInfo-06522).
            if (supported != VK_TRUE)
            {
                return unsupported("presentation to the surface by the graphics queue family");
            }
            return {};
        }
    } // namespace

    SwapchainImpl& SwapchainImpl::of(Swapchain swapchain)
    {
        core::checkObject(swapchain.m_impl, "Swapchain");
        return *swapchain.m_impl;
    }

    Swapchain SwapchainImpl::wrap(SwapchainImpl* impl)
    {
        Swapchain swapchain;
        swapchain.m_impl = impl;
        return swapchain;
    }

    namespace vulkan {
#if defined(_WIN32)
        bool isWindowSurface(const void* surface)
        {
            return IsWindow(static_cast<HWND>(const_cast<void*>(surface))) != FALSE;
        }
#endif

        Result<void> retireSwapchains(DeviceImpl& device, uint64_t frame)
        {
            auto& presentation = device.presentation;
            std::lock_guard lock(presentation.mutex);
            // On Win32 vkDestroySwapchainKHR can send a synchronous message to the window's thread, so frame-slot reuse
            // releases only non-WSI objects. Same-window creation can take over a binding with frames still pending.
            // A window destroyed with open-frame work and never reused keeps at most one current swapchain
            // and surface pair until device teardown, along with any older resize generations of that swapchain.
            // Android sends no such message, and each resume can bring another window, so there both go here too.
#if defined(__ANDROID__)
            for (auto entry = presentation.swapchains.begin(); entry != presentation.swapchains.end();)
            {
                SwapchainImpl& swapchain = **entry;
                const Result<bool> passed = swapchain.retired ? swapchainWorkPassed(device, swapchain) : false;
                if (!passed)
                {
                    return std::unexpected(passed.error());
                }
                if (!*passed)
                {
                    ++entry;
                    continue;
                }
                freeSwapchain(device, swapchain);
                entry = presentation.swapchains.erase(entry);
            }
#endif
            std::vector<SwapchainGeneration*> ready;
            const auto check = [&](SwapchainGeneration& generation) -> Result<void> {
                if ((generation.acquireCommandPool != VK_NULL_HANDLE || generation.deferredRetirements != 0) && generation.retiredFrame <= frame)
                {
                    Result<bool> workPassed = generationWorkPassed(device, generation);
                    if (!workPassed)
                    {
                        return std::unexpected(std::move(workPassed.error()));
                    }
                    if (*workPassed)
                    {
                        ready.push_back(&generation);
                    }
                }
                return {};
            };
            for (const auto& entry : presentation.swapchains)
            {
                SwapchainImpl& swapchain = *entry;
                for (SwapchainGeneration& generation : swapchain.previous)
                {
                    if (Result<void> checked = check(generation); !checked)
                    {
                        return checked;
                    }
                }
                if (swapchain.retired)
                {
                    if (Result<void> checked = check(swapchain.current); !checked)
                    {
                        return checked;
                    }
                }
            }
            for (SwapchainGeneration* generation : ready)
            {
                releaseGenerationObjects(device, *generation);
            }
            return {};
        }

        void releaseSwapchains(DeviceImpl& device, bool deviceLost)
        {
            for (const auto& entry : device.presentation.swapchains)
            {
                if (!deviceLost)
                {
                    const VkResult waited = waitForPresentationRetirement(device, *entry);
                    deviceLost = waited == VK_ERROR_DEVICE_LOST;
                    if (!deviceLost)
                    {
                        requireSuccess(waited, "vkWaitForFences in destroyDevice");
                    }
                }
                // As on D3D12, closing the device does not count native releases or deferred retirements.
                dropSwapchain(device, *entry);
            }
            device.presentation.swapchains.clear();
            if (device.presentation.acquireBarrierPool != VK_NULL_HANDLE)
            {
                device.vkd.vkDestroyCommandPool(device.device, device.presentation.acquireBarrierPool, nullptr);
            }
        }
    } // namespace vulkan
#endif

    Result<Swapchain> Device::createSwapchain(const SwapchainDesc& desc) noexcept
    {
        [[maybe_unused]] DeviceImpl& device = DeviceImpl::of(*this);
        if (Result<void> checked = core::checkWindowSystem(desc, "Vulkan"); !checked)
        {
            return std::unexpected(std::move(checked.error()));
        }
#if defined(ROJORHI_VULKAN_PRESENTS)
        auto swapchain = std::make_unique<SwapchainImpl>();
        swapchain->core = core::prepareSwapchain(device.core, desc, {}, false);
        swapchain->requestedImages = desc.imageCount;
        swapchain->imagesAccepted = desc.latencyBound == LatencyBound::Images;
        swapchain->waitsIgnored = vulkan::presentWaitsIgnored();
        auto& presentation = device.presentation;
        std::unique_ptr<SwapchainImpl> previous;
        // Reserve the window and detach any destroyed owner under the presentation mutex. Core registration uses its
        // own mutex inside this one. Generation retirement and shared acquire barrier initialization also use the
        // presentation mutex. WSI calls and the bounded wait for presentation-engine progress run with it released.
        // Creation takes no submit lock and only polls frame completion. The reservation spans the one-second
        // fence wait for presents already queued.
        {
            std::lock_guard lock(presentation.mutex);
            const auto entry = std::ranges::find_if(presentation.swapchains, [&](const auto& item) { return item->core.surface == desc.nativeSurface; });
            const bool live = entry != presentation.swapchains.end() && !(*entry)->retired;
            if (std::ranges::find(presentation.windowsInSetup, desc.nativeSurface) != presentation.windowsInSetup.end())
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported, "Vulkan swapchain creation: the window has a presentation setup call in progress on another thread" }
                );
            }
            device.core.addSwapchain(swapchain->core);
            if (live)
            {
                device.core.removeSwapchain(swapchain->core);
                return unsupported("Vulkan swapchain setup while the window is already in use");
            }
            presentation.windowsInSetup.push_back(desc.nativeSurface);
            if (entry != presentation.swapchains.end())
            {
                previous = std::move(*entry);
                presentation.swapchains.erase(entry);
            }
        }
        swapchain->waitsOffered = missingExtension(device, swapchain->waitsIgnored) == nullptr;
        Result<void> created = [&]() -> Result<void> {
            const char* missing =
                swapchain->imagesAccepted && !swapchain->waitsOffered ? missingFenceExtension(device) : missingExtension(device, swapchain->waitsIgnored);
            if (missing != nullptr)
            {
                return std::unexpected(Error{ ErrorCategory::Unsupported, std::format("Vulkan presentation requires {}", missing) });
            }
            if (!presentsColorSpace(desc.colorSpace))
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported,
                           std::format("Vulkan on Android presents ColorSpace::SRGB only, not {}", formatPairName(desc.format, desc.colorSpace)) }
                );
            }
            if (desc.colorSpace != ColorSpace::SRGB && !device.surfaceExtensions.swapchainColorspace)
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported, std::format("{} requires VK_EXT_swapchain_colorspace", formatPairName(desc.format, desc.colorSpace)) }
                );
            }
            if (presentation.spareQueue == VK_NULL_HANDLE)
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported, "Vulkan presentation needs a second queue in the graphics queue family, which has one" }
                );
            }
            if (previous)
            {
                Result<bool> currentPassed = generationFramesPassed(device, previous->current);
                if (!currentPassed)
                {
                    return std::unexpected(std::move(currentPassed.error()));
                }
                bool framesPassed = *currentPassed;
                for (const SwapchainGeneration& generation : previous->previous)
                {
                    Result<bool> passed = generationFramesPassed(device, generation);
                    if (!passed)
                    {
                        return std::unexpected(std::move(passed.error()));
                    }
                    framesPassed &= *passed;
                }
                if (!framesPassed)
                {
                    if (previous->status == vulkan::SwapchainStatus::SurfaceLost)
                    {
                        return std::unexpected(
                            Error{ ErrorCategory::Unsupported,
                                   "Vulkan swapchain creation: the window's last swapchain lost its surface and its work has not completed" }
                        );
                    }
                    // Keep the retired-handle refusal if a takeover already retired the current handle.
                    if (previous->current.handle != VK_NULL_HANDLE)
                    {
                        if (Result<void> dropped = dropPassedGenerations(device, *previous); !dropped)
                        {
                            return dropped;
                        }
                    }
                    swapchain->surface = previous->surface;
                    return createGeneration(device, *swapchain, std::nullopt, previous.get());
                }
                // Once the frames pass the window may be another one at the same address, as Win32 recycles an HWND. Finish
                // present retirement before binding it afresh.
                const VkResult waited = waitForPresentationRetirement(device, *previous, Clock::now() + kAcquireTimeout);
                if (waited == VK_TIMEOUT)
                {
                    return std::unexpected(
                        Error{ ErrorCategory::Unsupported,
                               "Vulkan swapchain creation: the window's last swapchain has a present that has not completed within one second" }
                    );
                }
                if (waited != VK_SUCCESS)
                {
                    return std::unexpected(failure(waited, "vkWaitForFences for Vulkan swapchain creation"));
                }
                freeSwapchain(device, *previous);
                previous.reset();
            }
            if (Result<void> made = createSurface(device, *swapchain); !made)
            {
                return made;
            }
            return createGeneration(device, *swapchain);
        }();
        if (!created)
        {
            if (previous)
            {
                // The detached owner still owns the surface and will be restored to the registry.
                swapchain->surface = VK_NULL_HANDLE;
                if (swapchain->status == vulkan::SwapchainStatus::SurfaceLost)
                {
                    previous->status = vulkan::SwapchainStatus::SurfaceLost;
                }
            }
            dropSwapchain(device, *swapchain);
        }
        else if (previous)
        {
            swapchain->surface = std::exchange(previous->surface, VK_NULL_HANDLE);
            swapchain->previous.splice(swapchain->previous.end(), previous->previous);
            // A zero or unavailable extent may leave the old handle unretired. Keep it for the next resize.
            if (previous->current.handle != VK_NULL_HANDLE)
            {
                swapchain->current = std::move(previous->current);
            }
        }
        std::lock_guard lock(presentation.mutex);
        std::erase(presentation.windowsInSetup, desc.nativeSurface);
        if (!created)
        {
            device.core.removeSwapchain(swapchain->core);
            if (previous)
            {
                presentation.swapchains.push_back(std::move(previous));
            }
            return std::unexpected(std::move(created.error()));
        }
        const Swapchain handle = SwapchainImpl::wrap(swapchain.get());
        presentation.swapchains.push_back(std::move(swapchain));
        return handle;
#else
        return vulkan::unsupported("Device::createSwapchain");
#endif
    }

    void Swapchain::resize([[maybe_unused]] Extent2D extent) noexcept
    {
#if defined(ROJORHI_VULKAN_PRESENTS)
        SwapchainImpl& swapchain = SwapchainImpl::of(*this);
        core::resizeSwapchain(swapchain.core, extent);
        // Chapter 11 leaves the old generation in place without native calls or waits for an over-limit extent.
        if (!core::hasSwapchainImages(swapchain.core))
        {
            swapchain.pendingResize = false;
            return;
        }
        DeviceImpl& device = deviceOf(swapchain);
        // The live entry reserves the window. The presentation mutex protects the retired list and shared acquire barrier
        // initialization, outside WSI calls.
        // Resize takes no submit lock. Valid usage places it after endFrame has submitted this frame's signal and
        // before the next beginFrame. The frame wait and the one-second wait on the presentation engine cover queued work.
        if (const Result<void> dropped = dropPassedGenerations(device, swapchain); !dropped)
        {
            ROJORHI_LOG_ERROR("{}", dropped.error().message);
        }
        if (swapchain.status == vulkan::SwapchainStatus::SurfaceLost)
        {
            return;
        }
        if (const uint64_t frame = device.core.frameNumber(); frame != 0)
        {
            vulkan::waitSemaphore(device, device.frames.semaphore(), frame, UINT64_MAX, "Swapchain::resize");
        }
        const auto timeout = std::chrono::duration_cast<std::chrono::nanoseconds>(kAcquireTimeout).count();
        // A kept image's fence is waited for as long. Unsignaled then, its generation retires later with it.
        if (const VkResult kept = waitFence(device, keptFence(swapchain.current), static_cast<uint64_t>(timeout)); kept != VK_TIMEOUT)
        {
            vulkan::requireSuccess(kept, "vkWaitForFences in Swapchain::resize");
        }
        if (!waitForLastPresent(device, swapchain, static_cast<uint64_t>(timeout)))
        {
            // A timeout keeps the old handle unretired so its last present still counts toward maxLatency.
            // Resize and the next acquire can each spend a second waiting, about two seconds in all as on Metal 4.
            swapchain.pendingResize = swapchain.status != vulkan::SwapchainStatus::SurfaceLost;
            return;
        }
        recreateSwapchain(device, swapchain);
#else
        core::checkObject(m_impl, "Swapchain");
        vulkan::notImplemented("Swapchain::resize");
#endif
    }

    Texture Swapchain::acquire() noexcept
    {
#if defined(ROJORHI_VULKAN_PRESENTS)
        SwapchainImpl& swapchain = SwapchainImpl::of(*this);
        core::checkAcquireImage(swapchain.core);
        // Chapter 11 returns null at once, without a native call or wait, when the swapchain has no images.
        if (!core::hasSwapchainImages(swapchain.core))
        {
            return {};
        }
        const auto deadline = Clock::now() + kAcquireTimeout;
        DeviceImpl& device = deviceOf(swapchain);
        if (swapchain.pendingResize)
        {
            const uint64_t timeout = remainingNs(deadline);
            if (timeout == 0 || !waitForLastPresent(device, swapchain, timeout) || remainingNs(deadline) == 0)
            {
                return {};
            }
            // The live registry entry reserves the window throughout recreation.
            recreateSwapchain(device, swapchain);
            if (remainingNs(deadline) == 0)
            {
                return {};
            }
        }
        if (swapchain.status != vulkan::SwapchainStatus::Ready || swapchain.core.images.empty())
        {
            return {};
        }
        vulkan::SwapchainGeneration& generation = swapchain.current;
        const bool byImages = swapchain.bound == LatencyBound::Images;
        while (!byImages && swapchain.presentId - generation.waitedPresentId >= swapchain.core.maxLatency)
        {
            // A present error that consumed an ID also made the generation unavailable. Every ID waited on here
            // therefore names a non-error present of this generation, as required by VUID-vkWaitForPresent2KHR-presentId-10817.
            VkPresentWait2InfoKHR wait{ VK_STRUCTURE_TYPE_PRESENT_WAIT_2_INFO_KHR };
            wait.presentId = generation.waitedPresentId + 1;
            wait.timeout = remainingNs(deadline);
            if (wait.timeout == 0)
            {
                return {};
            }
            const VkResult result = device.vkd.vkWaitForPresent2KHR(device.device, generation.handle, &wait);
            core::DeviceCounts::add(device.core.counts().nativeHostCalls);
            if (result == VK_TIMEOUT || result == VK_NOT_READY || result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR)
            {
                noteWsiResult(swapchain, result);
                return {};
            }
            if (result != VK_SUBOPTIMAL_KHR)
            {
                vulkan::requireSuccess(result, "vkWaitForPresent2KHR in Swapchain::acquire");
            }
            generation.waitedPresentId = wait.presentId;
        }
        uint32_t index = 0;
        size_t slot = 0;
        if (generation.kept)
        {
            index = generation.kept->image;
            slot = generation.kept->sync;
        }
        else
        {
            slot = takeAcquireSync(device, swapchain);
            const vulkan::AcquireSync& taken = generation.acquirePool[slot];
            const uint64_t timeout = remainingNs(deadline);
            if (timeout == 0)
            {
                return {};
            }
            // A finite timeout is valid even when the surface cannot guarantee forward progress (VUID-vkAcquireNextImageKHR-surface-07783).
            const VkResult result = device.vkd.vkAcquireNextImageKHR(device.device, generation.handle, timeout, taken.semaphore, taken.fence, &index);
            core::DeviceCounts::add(device.core.counts().nativeHostCalls);
            // A call that acquires no image leaves the semaphore and the fence as they were.
            if (result == VK_TIMEOUT || result == VK_NOT_READY || result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR)
            {
                noteWsiResult(swapchain, result);
                return {};
            }
            if (result != VK_SUBOPTIMAL_KHR)
            {
                vulkan::requireSuccess(result, "vkAcquireNextImageKHR in Swapchain::acquire");
            }
        }
        vulkan::AcquireSync& sync = generation.acquirePool[slot];
        if (byImages)
        {
            // With no present wait, the image is the caller's only once the presentation engine has let it go.
            const VkResult waited = waitFence(device, sync.fence, remainingNs(deadline));
            if (waited == VK_TIMEOUT)
            {
                generation.kept = { index, slot };
                return {};
            }
            vulkan::requireSuccess(waited, "vkWaitForFences in Swapchain::acquire");
            generation.kept.reset();
        }
        ROJORHI_INTERNAL_ASSERT(index < generation.images.size(), "Vulkan named an image the swapchain does not have");
        swapchain.imageIndex = index;
        swapchain.core.next = index;
        const Texture image = core::acquireImage(swapchain.core, &generation.images[index]);
        {
            std::lock_guard lock(device.presentation.acquireMutex);
            const bool firstAcquire = !generation.acquiredOnce[index];
            // If a submit has already drained the list, the next one consumes this wait, at the latest at endFrame.
            sync.frame = swapchain.core.acquiredFrame;
            device.presentation.pendingAcquires.push_back({ sync.semaphore, firstAcquire ? generation.acquireBuffers[index] : VK_NULL_HANDLE });
            generation.acquiredOnce[index] = true;
            device.presentation.acquiresPending.store(true, std::memory_order_release);
        }
        return image;
#else
        core::checkObject(m_impl, "Swapchain");
        vulkan::notImplemented("Swapchain::acquire");
#endif
    }

    void Device::destroy([[maybe_unused]] Swapchain handle) noexcept
    {
#if defined(ROJORHI_VULKAN_PRESENTS)
        DeviceImpl& device = DeviceImpl::of(*this);
        SwapchainImpl& swapchain = SwapchainImpl::of(handle);
        auto& presentation = device.presentation;
        std::unique_ptr<SwapchainImpl> removed;
        // The presentation mutex protects the core removal, detaching the entry and reserving its window. Core removal
        // takes the core registry mutex and releases the acquired texture, if any. Poll and destroy WSI handles unlocked.
        // Destruction takes no submit lock and waits for neither a frame signal nor a present fence.
        {
            std::lock_guard lock(presentation.mutex);
            const bool holdsImage = swapchain.core.acquired != core::SwapchainCore::kNoImage;
            core::destroySwapchain(device.core, core::coreOf(handle));
            // A presented image was last used in its acquire frame. An image still held may be in use by the current frame.
            const uint64_t frame = holdsImage ? device.core.frameNumber() : swapchain.core.acquiredFrame;
            if (swapchain.current.handle != VK_NULL_HANDLE)
            {
                swapchain.current.retiredFrame = std::max(swapchain.current.retiredFrame, frame);
            }
            const auto entry = std::ranges::find_if(presentation.swapchains, [&](const auto& item) { return item.get() == &swapchain; });
            presentation.windowsInSetup.push_back(swapchain.core.surface);
            removed = std::move(*entry);
            presentation.swapchains.erase(entry);
        }
        const void* window = removed->core.surface;
        Result<bool> currentPassed = generationWorkPassed(device, removed->current);
        if (currentPassed)
        {
            if (Result<void> dropped = dropPassedGenerations(device, *removed); !dropped)
            {
                currentPassed = std::unexpected(std::move(dropped.error()));
            }
        }
        if (currentPassed && *currentPassed && removed->previous.empty())
        {
            releaseGenerationObjects(device, removed->current);
            core::DeviceCounts::add(device.core.counts().nativeCreateCalls, dropSwapchain(device, *removed));
            removed.reset();
        }
        else
        {
            removed->retired = true;
            SwapchainGeneration& last = removed->current.handle != VK_NULL_HANDLE ? removed->current : removed->previous.back();
            ++last.deferredRetirements;
        }
        {
            std::lock_guard lock(presentation.mutex);
            std::erase(presentation.windowsInSetup, window);
            if (removed)
            {
                presentation.swapchains.push_back(std::move(removed));
            }
        }
        if (!currentPassed)
        {
            ROJORHI_LOG_ERROR("{}", currentPassed.error().message);
        }
#else
        core::checkObject(m_impl, "Device");
        vulkan::notImplemented("Device::destroy(Swapchain)");
#endif
    }
} // namespace rojoRHI
