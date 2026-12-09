//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanLoader.h
/// @brief Declares the Vulkan loader a device opens at run time and the function tables of its instance and device.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "VulkanApi.h"

#include <memory>

// The functions each table holds, as X(name). A table is per instance or per device, never a process global (ADR 0013),
// so two devices share no state and no table is initialised across threads. Each list begins with the entries teardown
// calls, which load first, so a table that fails part way still destroys what was created.
#define ROJORHI_VULKAN_GLOBAL_FUNCTIONS(X)                                                                                                                     \
    X(vkEnumerateInstanceVersion)                                                                                                                              \
    X(vkEnumerateInstanceExtensionProperties)                                                                                                                  \
    X(vkEnumerateInstanceLayerProperties)                                                                                                                      \
    X(vkCreateInstance)

#define ROJORHI_VULKAN_INSTANCE_FUNCTIONS(X)                                                                                                                   \
    X(vkDestroyInstance)                                                                                                                                       \
    X(vkEnumeratePhysicalDevices)                                                                                                                              \
    X(vkGetPhysicalDeviceProperties)                                                                                                                           \
    X(vkGetPhysicalDeviceProperties2)                                                                                                                          \
    X(vkGetPhysicalDeviceFeatures2)                                                                                                                            \
    X(vkGetPhysicalDeviceFormatProperties2)                                                                                                                    \
    X(vkGetPhysicalDeviceImageFormatProperties2)                                                                                                               \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                                                                                \
    X(vkGetPhysicalDeviceMemoryProperties)                                                                                                                     \
    X(vkGetPhysicalDeviceMemoryProperties2)                                                                                                                    \
    X(vkEnumerateDeviceExtensionProperties)                                                                                                                    \
    X(vkCreateDevice)                                                                                                                                          \
    X(vkGetDeviceProcAddr)

// VK_EXT_debug_utils; null when the instance was created without it.
#define ROJORHI_VULKAN_DEBUG_FUNCTIONS(X)                                                                                                                      \
    X(vkCreateDebugUtilsMessengerEXT)                                                                                                                          \
    X(vkDestroyDebugUtilsMessengerEXT)                                                                                                                         \
    X(vkSetDebugUtilsObjectNameEXT)                                                                                                                            \
    X(vkCmdBeginDebugUtilsLabelEXT)                                                                                                                            \
    X(vkCmdEndDebugUtilsLabelEXT)

#define ROJORHI_VULKAN_SURFACE_FUNCTIONS(X)                                                                                                                    \
    X(vkDestroySurfaceKHR)                                                                                                                                     \
    X(vkGetPhysicalDeviceSurfaceSupportKHR)                                                                                                                    \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR)                                                                                                                    \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR)

#if defined(_WIN32)
#define ROJORHI_VULKAN_WIN32_SURFACE_FUNCTIONS(X) X(vkCreateWin32SurfaceKHR)
#else
#define ROJORHI_VULKAN_WIN32_SURFACE_FUNCTIONS(X)
#endif

#define ROJORHI_VULKAN_SURFACE_CAPABILITIES2_FUNCTIONS(X) X(vkGetPhysicalDeviceSurfaceCapabilities2KHR)

#define ROJORHI_VULKAN_SWAPCHAIN_FUNCTIONS(X)                                                                                                                  \
    X(vkCreateSwapchainKHR)                                                                                                                                    \
    X(vkDestroySwapchainKHR)                                                                                                                                   \
    X(vkGetSwapchainImagesKHR)                                                                                                                                 \
    X(vkAcquireNextImageKHR)                                                                                                                                   \
    X(vkQueuePresentKHR)

#define ROJORHI_VULKAN_PRESENT_WAIT2_FUNCTIONS(X) X(vkWaitForPresent2KHR)

// Core fence entries used only by presentation.
#define ROJORHI_VULKAN_PRESENT_FENCE_FUNCTIONS(X)                                                                                                              \
    X(vkCreateFence)                                                                                                                                           \
    X(vkDestroyFence)                                                                                                                                          \
    X(vkGetFenceStatus)                                                                                                                                        \
    X(vkResetFences)                                                                                                                                           \
    X(vkWaitForFences)

#define ROJORHI_VULKAN_DEVICE_FUNCTIONS(X)                                                                                                                     \
    X(vkDestroyDevice)                                                                                                                                         \
    X(vkDeviceWaitIdle)                                                                                                                                        \
    X(vkQueueWaitIdle)                                                                                                                                         \
    X(vkDestroySemaphore)                                                                                                                                      \
    X(vkDestroyBuffer)                                                                                                                                         \
    X(vkDestroyImage)                                                                                                                                          \
    X(vkDestroyImageView)                                                                                                                                      \
    X(vkFreeMemory)                                                                                                                                            \
    X(vkDestroyCommandPool)                                                                                                                                    \
    X(vkGetDeviceQueue)                                                                                                                                        \
    X(vkCreateSemaphore)                                                                                                                                       \
    X(vkGetSemaphoreCounterValue)                                                                                                                              \
    X(vkWaitSemaphores)                                                                                                                                        \
    X(vkQueueSubmit2)                                                                                                                                          \
    X(vkCreateBuffer)                                                                                                                                          \
    X(vkCreateImage)                                                                                                                                           \
    X(vkCreateImageView)                                                                                                                                       \
    X(vkGetBufferMemoryRequirements2)                                                                                                                          \
    X(vkGetImageMemoryRequirements2)                                                                                                                           \
    X(vkGetDeviceBufferMemoryRequirements)                                                                                                                     \
    X(vkGetDeviceImageMemoryRequirements)                                                                                                                      \
    X(vkAllocateMemory)                                                                                                                                        \
    X(vkMapMemory)                                                                                                                                             \
    X(vkBindBufferMemory2)                                                                                                                                     \
    X(vkBindImageMemory2)                                                                                                                                      \
    X(vkGetBufferDeviceAddress)                                                                                                                                \
    X(vkCreateCommandPool)                                                                                                                                     \
    X(vkAllocateCommandBuffers)                                                                                                                                \
    X(vkResetCommandPool)                                                                                                                                      \
    X(vkBeginCommandBuffer)                                                                                                                                    \
    X(vkEndCommandBuffer)                                                                                                                                      \
    X(vkCmdCopyMemoryKHR)                                                                                                                                      \
    X(vkCmdCopyMemoryToImageKHR)                                                                                                                               \
    X(vkCmdCopyImageToMemoryKHR)                                                                                                                               \
    X(vkCmdCopyImageToBuffer2)                                                                                                                                 \
    X(vkCmdCopyBufferToImage2)                                                                                                                                 \
    X(vkCmdCopyImage2)                                                                                                                                         \
    X(vkCmdClearColorImage)                                                                                                                                    \
    X(vkCmdClearDepthStencilImage)                                                                                                                             \
    X(vkCmdPipelineBarrier2)                                                                                                                                   \
    X(vkCmdFillMemoryKHR)                                                                                                                                      \
    X(vkCreateQueryPool)                                                                                                                                       \
    X(vkDestroyQueryPool)                                                                                                                                      \
    X(vkResetQueryPool)                                                                                                                                        \
    X(vkGetQueryPoolResults)                                                                                                                                   \
    X(vkCmdWriteTimestamp2)                                                                                                                                    \
    X(vkCreateShaderModule)                                                                                                                                    \
    X(vkDestroyShaderModule)                                                                                                                                   \
    X(vkCreateComputePipelines)                                                                                                                                \
    X(vkCreateGraphicsPipelines)                                                                                                                               \
    X(vkDestroyPipeline)                                                                                                                                       \
    X(vkCmdBindPipeline)                                                                                                                                       \
    X(vkCmdBeginRendering)                                                                                                                                     \
    X(vkCmdEndRendering)                                                                                                                                       \
    X(vkCmdSetViewport)                                                                                                                                        \
    X(vkCmdSetScissor)                                                                                                                                         \
    X(vkCmdSetStencilReference)                                                                                                                                \
    X(vkCmdSetBlendConstants)                                                                                                                                  \
    X(vkCmdSetDepthBias)                                                                                                                                       \
    X(vkCmdSetPrimitiveTopology)                                                                                                                               \
    X(vkCmdBindIndexBuffer3KHR)                                                                                                                                \
    X(vkCmdDraw)                                                                                                                                               \
    X(vkCmdDrawIndexed)                                                                                                                                        \
    X(vkCmdDrawMeshTasksEXT)                                                                                                                                   \
    X(vkCmdDrawIndirect2KHR)                                                                                                                                   \
    X(vkCmdDrawIndirectCount2KHR)                                                                                                                              \
    X(vkCmdDrawIndexedIndirect2KHR)                                                                                                                            \
    X(vkCmdDrawIndexedIndirectCount2KHR)                                                                                                                       \
    X(vkCmdDrawMeshTasksIndirect2EXT)                                                                                                                          \
    X(vkCmdDrawMeshTasksIndirectCount2EXT)                                                                                                                     \
    X(vkCmdDispatch)                                                                                                                                           \
    X(vkCmdDispatchIndirect2KHR)                                                                                                                               \
    X(vkCmdPushDataEXT)                                                                                                                                        \
    X(vkCmdBindResourceHeapEXT)                                                                                                                                \
    X(vkCmdBindSamplerHeapEXT)                                                                                                                                 \
    X(vkWriteSamplerDescriptorsEXT)                                                                                                                            \
    X(vkWriteResourceDescriptorsEXT)                                                                                                                           \
    X(vkCreatePipelineCache)                                                                                                                                   \
    X(vkDestroyPipelineCache)                                                                                                                                  \
    X(vkGetPipelineCacheData)

#define ROJORHI_VULKAN_DECLARE_FUNCTION(name) PFN_##name name = nullptr;

namespace rojoRHI::vulkan {
    struct SurfaceExtensions
    {
        bool surface = false;
        bool win32Surface = false;
        bool surfaceCapabilities2 = false;
        bool surfaceMaintenance1 = false;
        bool swapchainColorspace = false;
    };

    struct SwapchainExtensions
    {
        bool swapchain = false;
        bool presentId2 = false;
        bool presentWait2 = false;
        bool swapchainMaintenance1 = false;
    };

    // Windows loads `vulkan-1.dll` from the system directory alone. Linux loads `libvulkan.so.1` through the dynamic
    // linker's search path. Each successful open owns a module reference for the device's lifetime.
    class Loader
    {
      public:
        // `Unsupported` names a missing loader or global entry, or the platform requirement when the floor excludes it.
        static Result<Loader> open();

        PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
        ROJORHI_VULKAN_GLOBAL_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)

      private:
        struct Release
        {
            void operator()(void* module) const;
        };

        // Opaque module handle shared by the two platform implementations.
        std::unique_ptr<void, Release> m_module;
    };

    struct InstanceTable
    {
        ROJORHI_VULKAN_INSTANCE_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)
        ROJORHI_VULKAN_DEBUG_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)
        ROJORHI_VULKAN_SURFACE_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)
        ROJORHI_VULKAN_WIN32_SURFACE_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)
        ROJORHI_VULKAN_SURFACE_CAPABILITIES2_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)
    };

    struct DeviceTable
    {
        ROJORHI_VULKAN_DEVICE_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)
        ROJORHI_VULKAN_SWAPCHAIN_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)
        ROJORHI_VULKAN_PRESENT_WAIT2_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)
        ROJORHI_VULKAN_PRESENT_FENCE_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)
    };

    // Loads into `table` in list order, so the entries before a missing one stay loaded; `Unsupported` names the first
    // core entry the instance lacks. The debug entries are loaded when `debugUtils`, the instance having been created
    // with VK_EXT_debug_utils, and left null otherwise.
    Result<void> loadInstanceTable(const Loader& loader, VkInstance instance, bool debugUtils, InstanceTable& table);

    // As `loadInstanceTable`, for the device's entries.
    Result<void> loadDeviceTable(const InstanceTable& instance, VkDevice device, DeviceTable& table);

    // An optional extension with an incomplete dispatch table is unavailable, as are its dependants.
    void loadSurfaceEntries(const Loader& loader, VkInstance instance, InstanceTable& table, SurfaceExtensions& extensions);
    void loadSwapchainEntries(const InstanceTable& instance, VkDevice device, DeviceTable& table, SwapchainExtensions& extensions);
} // namespace rojoRHI::vulkan
