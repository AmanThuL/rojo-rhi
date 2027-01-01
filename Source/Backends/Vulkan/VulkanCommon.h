//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanCommon.h
/// @brief Declares the Vulkan loader, function tables, shared result helpers, debug messenger and floor checks.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Formats.h"
#include "VulkanApi.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The functions each table holds, as X(name). A table is per instance or per device, never a process global,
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

// The window system's surface extension and the function it adds.
#if defined(_WIN32)
#define ROJORHI_VULKAN_PLATFORM_SURFACE_EXTENSION VK_KHR_WIN32_SURFACE_EXTENSION_NAME
#define ROJORHI_VULKAN_PLATFORM_SURFACE_FUNCTIONS(X) X(vkCreateWin32SurfaceKHR)
#elif defined(__ANDROID__)
#define ROJORHI_VULKAN_PLATFORM_SURFACE_EXTENSION VK_KHR_ANDROID_SURFACE_EXTENSION_NAME
#define ROJORHI_VULKAN_PLATFORM_SURFACE_FUNCTIONS(X) X(vkCreateAndroidSurfaceKHR)
#else
#define ROJORHI_VULKAN_PLATFORM_SURFACE_FUNCTIONS(X)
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

// The buffer-plus-offset commands a `sets` build records in place of the address commands; empty otherwise.
#if defined(ROJORHI_VULKAN_SETS)
#define ROJORHI_VULKAN_BLOCK_FUNCTIONS(X)                                                                                                                      \
    X(vkCmdBindIndexBuffer)                                                                                                                                    \
    X(vkCmdCopyBuffer2)                                                                                                                                        \
    X(vkCmdFillBuffer)                                                                                                                                         \
    X(vkCmdDrawIndirect)                                                                                                                                       \
    X(vkCmdDrawIndirectCount)                                                                                                                                  \
    X(vkCmdDrawIndexedIndirect)                                                                                                                                \
    X(vkCmdDrawIndexedIndirectCount)                                                                                                                           \
    X(vkCmdDispatchIndirect)
#else
#define ROJORHI_VULKAN_BLOCK_FUNCTIONS(X)
#endif

// The entries each form of the backend has alone: the descriptor heaps', address commands' and mesh shading's in a
// `heap` build, the descriptor set's in a `sets` build.
#if defined(ROJORHI_VULKAN_SETS)
#define ROJORHI_VULKAN_ADDRESS_COPY_FUNCTIONS(X)
#define ROJORHI_VULKAN_ADDRESS_FILL_FUNCTIONS(X)
#define ROJORHI_VULKAN_ADDRESS_INDEX_FUNCTIONS(X)
#define ROJORHI_VULKAN_MESH_FUNCTIONS(X)
#define ROJORHI_VULKAN_ADDRESS_DRAW_FUNCTIONS(X)
#define ROJORHI_VULKAN_HEAP_FUNCTIONS(X)
#define ROJORHI_VULKAN_SET_TEARDOWN_FUNCTIONS(X)                                                                                                               \
    X(vkDestroySampler)                                                                                                                                        \
    X(vkDestroyDescriptorPool)                                                                                                                                 \
    X(vkDestroyDescriptorSetLayout)                                                                                                                            \
    X(vkDestroyPipelineLayout)
#define ROJORHI_VULKAN_SET_FUNCTIONS(X)                                                                                                                        \
    X(vkCreateSampler)                                                                                                                                         \
    X(vkCreateDescriptorSetLayout)                                                                                                                             \
    X(vkGetDescriptorSetLayoutSupport)                                                                                                                         \
    X(vkCreateDescriptorPool)                                                                                                                                  \
    X(vkAllocateDescriptorSets)                                                                                                                                \
    X(vkUpdateDescriptorSets)                                                                                                                                  \
    X(vkCreatePipelineLayout)                                                                                                                                  \
    X(vkResetDescriptorPool)                                                                                                                                   \
    X(vkCmdBindDescriptorSets)                                                                                                                                 \
    X(vkCmdPushConstants)
#else
#define ROJORHI_VULKAN_ADDRESS_COPY_FUNCTIONS(X)                                                                                                               \
    X(vkCmdCopyMemoryKHR)                                                                                                                                      \
    X(vkCmdCopyMemoryToImageKHR)                                                                                                                               \
    X(vkCmdCopyImageToMemoryKHR)
#define ROJORHI_VULKAN_ADDRESS_FILL_FUNCTIONS(X) X(vkCmdFillMemoryKHR)
#define ROJORHI_VULKAN_ADDRESS_INDEX_FUNCTIONS(X) X(vkCmdBindIndexBuffer3KHR)
#define ROJORHI_VULKAN_MESH_FUNCTIONS(X) X(vkCmdDrawMeshTasksEXT)
#define ROJORHI_VULKAN_ADDRESS_DRAW_FUNCTIONS(X)                                                                                                               \
    X(vkCmdDrawIndirect2KHR)                                                                                                                                   \
    X(vkCmdDrawIndirectCount2KHR)                                                                                                                              \
    X(vkCmdDrawIndexedIndirect2KHR)                                                                                                                            \
    X(vkCmdDrawIndexedIndirectCount2KHR)                                                                                                                       \
    X(vkCmdDrawMeshTasksIndirect2EXT)                                                                                                                          \
    X(vkCmdDrawMeshTasksIndirectCount2EXT)
#define ROJORHI_VULKAN_HEAP_FUNCTIONS(X)                                                                                                                       \
    X(vkCmdDispatchIndirect2KHR)                                                                                                                               \
    X(vkCmdPushDataEXT)                                                                                                                                        \
    X(vkCmdBindResourceHeapEXT)                                                                                                                                \
    X(vkCmdBindSamplerHeapEXT)                                                                                                                                 \
    X(vkWriteSamplerDescriptorsEXT)                                                                                                                            \
    X(vkWriteResourceDescriptorsEXT)
#define ROJORHI_VULKAN_SET_TEARDOWN_FUNCTIONS(X)
#define ROJORHI_VULKAN_SET_FUNCTIONS(X)
#endif

#define ROJORHI_VULKAN_DEVICE_FUNCTIONS(X)                                                                                                                     \
    X(vkDestroyDevice)                                                                                                                                         \
    X(vkDeviceWaitIdle)                                                                                                                                        \
    X(vkQueueWaitIdle)                                                                                                                                         \
    X(vkDestroySemaphore)                                                                                                                                      \
    X(vkDestroyBuffer)                                                                                                                                         \
    X(vkDestroyImage)                                                                                                                                          \
    X(vkDestroyImageView)                                                                                                                                      \
    ROJORHI_VULKAN_SET_TEARDOWN_FUNCTIONS(X)                                                                                                                   \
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
    ROJORHI_VULKAN_ADDRESS_COPY_FUNCTIONS(X)                                                                                                                   \
    X(vkCmdCopyImageToBuffer2)                                                                                                                                 \
    X(vkCmdCopyBufferToImage2)                                                                                                                                 \
    X(vkCmdCopyImage2)                                                                                                                                         \
    X(vkCmdClearColorImage)                                                                                                                                    \
    X(vkCmdClearDepthStencilImage)                                                                                                                             \
    X(vkCmdPipelineBarrier2)                                                                                                                                   \
    ROJORHI_VULKAN_ADDRESS_FILL_FUNCTIONS(X)                                                                                                                   \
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
    ROJORHI_VULKAN_ADDRESS_INDEX_FUNCTIONS(X)                                                                                                                  \
    X(vkCmdDraw)                                                                                                                                               \
    X(vkCmdDrawIndexed)                                                                                                                                        \
    ROJORHI_VULKAN_MESH_FUNCTIONS(X)                                                                                                                           \
    ROJORHI_VULKAN_ADDRESS_DRAW_FUNCTIONS(X)                                                                                                                   \
    X(vkCmdDispatch)                                                                                                                                           \
    ROJORHI_VULKAN_HEAP_FUNCTIONS(X)                                                                                                                           \
    ROJORHI_VULKAN_SET_FUNCTIONS(X)                                                                                                                            \
    X(vkCreatePipelineCache)                                                                                                                                   \
    X(vkDestroyPipelineCache)                                                                                                                                  \
    X(vkGetPipelineCacheData)

#define ROJORHI_VULKAN_DECLARE_FUNCTION(name) PFN_##name name = nullptr;

namespace rojoRHI::vulkan {
    struct SurfaceExtensions
    {
        bool surface = false;
        bool platformSurface = false;
        bool surfaceCapabilities2 = false;
        bool surfaceMaintenance1 = false;
        bool surfaceMaintenance1Ext = false; // The EXT form, which only a swapchain without present waits uses.
        bool swapchainColorspace = false;
    };

    struct SwapchainExtensions
    {
        bool swapchain = false;
        bool presentId2 = false;
        bool presentWait2 = false;
        bool swapchainMaintenance1 = false;
        bool swapchainMaintenance1Ext = false; // The EXT form, enabled only where the KHR one is not.

        bool presentFences() const
        {
            return swapchainMaintenance1 || swapchainMaintenance1Ext;
        }
    };

    // Windows loads `vulkan-1.dll` from the system directory alone. Linux loads `libvulkan.so.1` and Android
    // `libvulkan.so` through the dynamic linker's search path. Each successful open owns a module reference for the
    // device's lifetime.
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
        ROJORHI_VULKAN_PLATFORM_SURFACE_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)
        ROJORHI_VULKAN_SURFACE_CAPABILITIES2_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)
    };

    struct DeviceTable
    {
        ROJORHI_VULKAN_DEVICE_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)
        ROJORHI_VULKAN_BLOCK_FUNCTIONS(ROJORHI_VULKAN_DECLARE_FUNCTION)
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

    // The enumerator's name, such as "VK_ERROR_INITIALIZATION_FAILED", or its value for one this list lacks.
    std::string resultName(VkResult result);

    // `OutOfMemory` for the two out-of-memory results, `Unsupported` for a missing layer, extension or feature or an
    // incompatible driver, and `DriverFailure` otherwise; the message names `what` and the result.
    Error failure(VkResult result, std::string_view what);

    // The items of a Vulkan list, through `call(&count, data)`: one call for the count, then one for the items, again
    // while the second returns VK_INCOMPLETE, the list having grown in between. A count of 0 is the empty list. Any other
    // result is `failure`'s.
    template<typename T, typename Call> Result<std::vector<T>> enumerate(std::string_view what, Call call)
    {
        std::vector<T> items;
        for (;;)
        {
            uint32_t count = 0;
            if (const VkResult result = call(&count, static_cast<T*>(nullptr)); result != VK_SUCCESS)
            {
                return std::unexpected(failure(result, what));
            }
            // An empty list ends here: a second call through an empty vector's null data would count again, and a list
            // that grew in between would read as items never written.
            if (count == 0)
            {
                items.clear();
                return items;
            }
            items.resize(count);
            const VkResult result = call(&count, items.data());
            if (result == VK_INCOMPLETE)
            {
                continue;
            }
            if (result != VK_SUCCESS)
            {
                return std::unexpected(failure(result, what));
            }
            items.resize(count);
            return items;
        }
    }

    // Logs that the Vulkan backend does not implement `entry`, named `Class::member`, then aborts, in every build.
    [[noreturn]] void notImplemented(std::string_view entry);

    // Returns the `Unsupported` error an entry that returns a `Result` gives, naming `entry` as `Class::member`.
    std::unexpected<Error> unsupported(std::string_view entry);

    // For a call whose entry returns nothing, so cannot report a failure: logs `what` and the result, then aborts, in
    // every build. A lost device is one such failure, and nothing the backend does after it would complete.
    void requireSuccess(VkResult result, std::string_view what);

    [[noreturn]] void failFormattedResult(VkResult result, std::string_view what, std::format_args args);

    template<typename... Args>
        requires(sizeof...(Args) > 0)
    void requireSuccess(VkResult result, std::format_string<Args...> what, Args&&... args)
    {
        if (result != VK_SUCCESS)
        {
            failFormattedResult(result, what.get(), std::make_format_args(args...));
        }
    }

    // What `rojorhi_vulkan_debug` selects: `mode` (the validation layer in Debug builds, nothing in Release; the
    // default), `off`, `layer`, or `sync` (the layer with synchronization validation).
    struct DebugSelection
    {
        bool validationLayer = false;
        bool syncValidation = false;
        // VK_EXT_debug_utils: required in Debug builds, used in Release when the loader exposes it, so that labels reach
        // the native objects without ever failing creation there.
        bool debugUtilsRequired = false;
    };

    DebugSelection debugSelection();

    inline constexpr std::string_view kValidationLayer = "VK_LAYER_KHRONOS_validation";

    // The severity a message is forwarded with, or none. The loader's general warnings about a layer ("Layer ..." and
    // "Removing layer ...") describe the implicit layers a machine installs (overlays and capture hooks), not the
    // device, so they are not forwarded: a device reports nothing of another vendor's overlay. The loader's other
    // warnings, such as a driver it skipped, its errors, and every other message keep their own severity.
    std::optional<MessageSeverity> forwardedSeverity(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types, std::string_view id, std::string_view text
    );

    using DebugMessageFormatter = std::string (*)(std::string_view id, std::string_view text);
    void forwardDebugMessage(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT types,
        const VkDebugUtilsMessengerCallbackDataEXT& data,
        DebugMessageFormatter formatMessage
    ) noexcept;

    // Warnings and errors of every type. The layer may call it on any thread, so the library's message callback may run
    // on any thread. A validation error aborts the process once it has been forwarded, as a D3D12 debug-layer error does,
    // so that it fails the running case; the loader's general messages, about a machine's implicit layers, are only logged.
    VkDebugUtilsMessengerCreateInfoEXT messengerInfo();

    class Messenger
    {
      public:
        Messenger() = default;
        Messenger(const Messenger&) = delete;
        Messenger& operator=(const Messenger&) = delete;

        Result<void> create(const InstanceTable& table, VkInstance instance);

        // Does nothing when none was created.
        void destroy(const InstanceTable& table, VkInstance instance);

      private:
        VkDebugUtilsMessengerEXT m_messenger = VK_NULL_HANDLE;
    };

    // Does nothing when the instance has no VK_EXT_debug_utils.
    void setName(const InstanceTable& table, VkDevice device, VkObjectType type, uint64_t handle, const char* label);
    void setName(const InstanceTable& table, VkDevice device, VkObjectType type, uint64_t handle, std::string_view label);

    // The color attachments a pipeline holds: the floor's 8, which Limits::maxColorAttachments reports whatever more the
    // device offers. Color attachment reads cover indices 0 to 3.
    inline constexpr uint32_t kMaxColorAttachments = 8;
    inline constexpr uint32_t kMaxColorReadAttachments = 4;
#if !defined(ROJORHI_VULKAN_SETS)
    // Resource heap slots reserved for input-attachment descriptors, and the push data slice holding up to four indices.
    inline constexpr uint32_t kColorReadSet = 1;
    inline constexpr uint32_t kColorReadSlots = 4'096;
    inline constexpr uint32_t kPushColorReadOffset = 20;
    inline constexpr uint32_t kPushColorReadBytes = kMaxColorReadAttachments * static_cast<uint32_t>(sizeof(uint32_t));
    inline constexpr uint32_t kPushColorReadEnd = kPushColorReadOffset + kPushColorReadBytes;
#endif

    // The device extensions the floor names, plus optional extensions enabled where present and never required.
    struct ExtensionSet
    {
        bool descriptorHeap = false;
        bool untypedPointers = false;
        bool addressCommands = false;
        bool meshShader = false;
        bool accelerationStructure = false;
        bool rayQuery = false;
        bool unifiedImageLayouts = false;
        bool dynamicRenderingLocalRead = false;
        bool memoryBudget = false;
        bool depthRangeUnrestricted = false;
        // The floor requires either spelling: it makes timestamps comparable across submissions (Vulkan 1.4,
        // `vkCmdWriteTimestamp2`), which a queue's begin times need; neither has a feature to enable.
        bool calibratedTimestamps = false;
        bool calibratedTimestampsExt = false;
        // Says whether a resolve of an sRGB format averages linear values, and may let a pass require it.
        bool maintenance10 = false;
        SwapchainExtensions presentation;
    };

    ExtensionSet extensionSet(std::span<const VkExtensionProperties> extensions);

    // The extensions `createDevice` enables: those of the floor but the two it only checks, and the optional ones where
    // present.
    std::vector<const char*> enabledExtensions(const ExtensionSet& present);

    // Each structure of an extension is linked only when the extension is in the set, as the queries and vkCreateDevice
    // require. A linked chain must not move; `unlink` clears every pNext, so that a copy points into no other chain.
    struct FeatureChain
    {
        VkPhysicalDeviceFeatures2 core{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        VkPhysicalDeviceVulkan11Features v11{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
        VkPhysicalDeviceVulkan12Features v12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        VkPhysicalDeviceVulkan13Features v13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
        VkPhysicalDeviceVulkan14Features v14{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES };
        VkPhysicalDeviceDescriptorHeapFeaturesEXT descriptorHeap{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_FEATURES_EXT };
        VkPhysicalDeviceShaderUntypedPointersFeaturesKHR untypedPointers{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_UNTYPED_POINTERS_FEATURES_KHR };
        VkPhysicalDeviceDeviceAddressCommandsFeaturesKHR addressCommands{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEVICE_ADDRESS_COMMANDS_FEATURES_KHR };
        VkPhysicalDeviceMeshShaderFeaturesEXT meshShader{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT };
        VkPhysicalDeviceAccelerationStructureFeaturesKHR accelerationStructure{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
        VkPhysicalDeviceRayQueryFeaturesKHR rayQuery{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
        VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR unifiedImageLayouts{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR };
        VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR dynamicRenderingLocalRead{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR
        };
        VkPhysicalDeviceMaintenance10FeaturesKHR maintenance10{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_10_FEATURES_KHR };

        void link(const ExtensionSet& extensions);

        void unlink();
    };

    struct PropertyChain
    {
        VkPhysicalDeviceProperties2 core{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
        VkPhysicalDeviceVulkan11Properties v11{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES };
        VkPhysicalDeviceVulkan12Properties v12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
        VkPhysicalDeviceVulkan13Properties v13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES };
        VkPhysicalDeviceVulkan14Properties v14{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_PROPERTIES };
        VkPhysicalDeviceDescriptorHeapPropertiesEXT descriptorHeap{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_PROPERTIES_EXT };
        VkPhysicalDeviceMeshShaderPropertiesEXT meshShader{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT };
        VkPhysicalDeviceMaintenance10PropertiesKHR maintenance10{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_10_PROPERTIES_KHR };

        void link(const ExtensionSet& extensions);

        void unlink();
    };

    // What one physical device reports, unlinked. The floor check reads nothing else, so a case can build a query that
    // meets the floor and clear one item of it.
    struct FloorQuery
    {
        ExtensionSet extensions;
        FeatureChain features;
        PropertyChain properties;
        // The optimal-tiling features of each `Format`, indexed by its value; `Undefined`'s is zero.
        std::array<VkFormatFeatureFlags2, core::kFormatCount> formatFeatures = {};
    };

    enum class FeatureNeed : uint8_t
    {
        Enabled, // Required, and enabled at creation.
        Checked, // Required, and not enabled: acceleration structures and ray queries.
        Optional // Enabled where present, never required.
    };

    struct FloorFeature
    {
        std::string_view name; // `Structure::member`.
        FeatureNeed need;
        VkBool32 (*get)(const FeatureChain& chain);
        void (*set)(FeatureChain& chain, VkBool32 value);
    };

    // Every feature the floor requires or the backend enables, in the order the check reports them.
    std::span<const FloorFeature> floorFeatures();

    // A "yes" cell of chapter 15's guaranteed table is true; "no" and "reported" cells are false.
    struct FormatGuarantee
    {
        Format format;
        std::string_view name;
        VkFormat native;
        std::string_view nativeName;
        bool sampled;
        bool filterLinear;
        bool storageRead;
        bool storageWrite;
        bool colorAttachment;
        bool blend;
        bool depthAttachment;
    };

    // Every `Format` but `Undefined`, in the order of the enumeration. The table's rows past the header's formats join
    // when the header defines them.
    std::span<const FormatGuarantee> formatGuarantees();

    VkFormat nativeFormat(Format format);

    // True when the optional device feature covering `format` is enabled (true for formats with no optional feature
    // gate). ASTC LDR requires `textureCompressionASTC_LDR`; ETC2 and EAC require `textureCompressionETC2`. BC stays
    // ungated because without `textureCompressionBC` a device may still sample single BC formats, as the format's own
    // features say.
    bool formatFeatureEnabled(Format format, const FeatureChain& features);

    // Storage reads and writes count only without a declared format, since a heap image is declared without one.
    FormatCapabilities nativeFormatCapabilities(VkFormatFeatureFlags2 features);

    // Whether the physical device reported the local-read feature that this build uses.
    inline bool hasLocalRead(const FloorQuery& query)
    {
#if defined(ROJORHI_VULKAN_SETS)
        return query.extensions.dynamicRenderingLocalRead && query.features.dynamicRenderingLocalRead.dynamicRenderingLocalRead != VK_FALSE;
#else
        return query.features.v14.dynamicRenderingLocalRead != VK_FALSE;
#endif
    }

    // Without VK_KHR_maintenance10 and its feature a device promises nothing of the space an sRGB resolve averages in. The
    // two properties are read only where both hold: a query may hold them with the extension or feature cleared afterwards.
    inline bool hasMaintenance10(const FloorQuery& query)
    {
        return query.extensions.maintenance10 && query.features.maintenance10.maintenance10 != VK_FALSE;
    }

    // Whether each resolve of an sRGB format asks for the conversion: the device does not apply it by itself and lets a pass
    // ask (VUID-VkRenderingAttachmentFlagsInfoKHR-flags-11757).
    inline bool forcesSrgbResolve(const FloorQuery& query)
    {
        return hasMaintenance10(query) && query.properties.maintenance10.resolveSrgbFormatAppliesTransferFunction == VK_FALSE &&
               query.properties.maintenance10.resolveSrgbFormatSupportsTransferFunctionControl != VK_FALSE;
    }

    // `Capabilities::linearSrgbResolve`: the device applies the conversion by itself, or a pass asks for it.
    inline bool hasLinearSrgbResolve(const FloorQuery& query)
    {
        return forcesSrgbResolve(query) || (hasMaintenance10(query) && query.properties.maintenance10.resolveSrgbFormatAppliesTransferFunction != VK_FALSE);
    }

    // The view and sampler slots of the two heaps: the most slots of its descriptor's size, rounded up to the
    // descriptor's alignment, that leave room in the heap's largest size for the reserved range after them, at an
    // offset rounded up to the descriptor alignment (for the view heap, the larger of the image and buffer
    // alignments), and at most 1,048,576 views and 4,096 samplers. A view slot holds an image descriptor. When
    // `localRead` is true and room exists above the floor's views, 4,096 additional slots are reserved for color reads.
    struct HeapSlots
    {
        uint32_t views = 0;
        uint32_t samplers = 0;
        uint32_t colorReads = 0;
        bool colorAttachmentRead = false;
    };

    HeapSlots heapSlots(const VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap, bool localRead = false);

#if defined(ROJORHI_VULKAN_SETS)
    // The view and sampler slots of the global set, within the update-after-bind limits of a stage, a set and a pool: 4,096
    // samplers at most, also 16 within `maxSamplerAllocationCount`, then 2^20 views at most of what a pool's total leaves.
    // With `localRead`, reserves 4 input attachments beside the 8 color attachments where at least 65,536 views remain.
    HeapSlots setSlots(const PropertyChain& properties, bool localRead = false);
#endif

    // One floor or ceiling behind a `Limits` field, read from what a device reports. A floor test uses `set` to move
    // this row past its bound so `checkFloor` can name it.
    struct FloorLimit
    {
        std::string_view name; // The Vulkan limit, then the `Limits` field it stands for.
        uint64_t bound;
        bool atMost; // The bound is a ceiling, as for an alignment.
        uint64_t (*get)(const FloorQuery& query);
        void (*set)(FloorQuery& query, uint64_t value);
    };

    // Every limit `checkFloor` checks, in the order it reports them.
    std::span<const FloorLimit> floorLimits();

    // `Unsupported` naming the device and the first item it lacks, in this order: the Vulkan version, the floor's extensions,
    // its features, the limits behind every `Limits` floor and the guaranteed format cells.
    Result<void> checkFloor(std::string_view deviceName, const FloorQuery& query);

#if defined(ROJORHI_VULKAN_SETS)
    // Clears from `query` what a device at the Android floor may lack: each `Optional` feature, the extensions
    // but presentation's, the BC formats and the ballot and arithmetic wave operations, and lowers each limit of
    // `floorLimits` to the floor's bound. A build with `rojorhi_vulkan_features=floor` calls it on every device query.
    void maskToAndroidFloor(FloorQuery& query);
#endif

    struct DeviceCandidate
    {
        std::string_view name;
        VkPhysicalDeviceType type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
        Result<void> floor; // `checkFloor`'s answer.
    };

    // The first discrete GPU in the loader's order that meets the floor, else the first of any type; with
    // none, the first candidate's floor error, or `Unsupported` when there is no candidate.
    Result<size_t> chooseDevice(std::span<const DeviceCandidate> candidates);

    // Calls `attempt(index, passOver)` on the candidate `chooseDevice` picks, and returns that index once it succeeds. An
    // `Unsupported` error with `passOver` set becomes the candidate's floor answer, and `chooseDevice` picks again; any
    // other error is returned. With no candidate left, the error is `chooseDevice`'s.
    template<typename Attempt> Result<size_t> openFirstDevice(std::span<DeviceCandidate> candidates, Attempt attempt)
    {
        for (;;)
        {
            const Result<size_t> chosen = chooseDevice(candidates);
            if (!chosen)
            {
                return chosen;
            }
            bool passOver = false;
            Result<void> attempted = attempt(*chosen, passOver);
            if (attempted)
            {
                return chosen;
            }
            if (!passOver || attempted.error().category != ErrorCategory::Unsupported)
            {
                return std::unexpected(std::move(attempted.error()));
            }
            candidates[*chosen].floor = std::move(attempted);
        }
    }

    struct QueueSlot
    {
        uint32_t family = 0;
        uint32_t index = 0;
        VkQueueFlags familyFlags = 0;
    };

    // Every queue is in the first family with graphics and compute. Graphics, the optional spare, Compute,
    // Copy and upload take indices in that order. Work queues past the count share the spare where available, else graphics.
    struct QueueChoice
    {
        std::array<QueueSlot, 3> slots; // Indexed by `QueueType`.
        std::optional<QueueSlot> spare;
        // `rojorhi.upload`, which stages initial data and runs no caller's work.
        QueueSlot upload;

        // The queues to create in `family`: one past the largest index a slot takes, or zero when no slot is there.
        uint32_t count(uint32_t family) const;
    };

    // `shared`, from `ForceSharedQueues`, puts every queue type and the upload queue on the graphics queue.
    Result<QueueChoice> chooseQueues(
        std::span<const VkQueueFamilyProperties> families, bool shared = false, bool presentationEnabled = false, uint32_t graphicsQueueLimit = UINT32_MAX
    );
} // namespace rojoRHI::vulkan
