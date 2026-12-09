//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanFloor.h
/// @brief Declares ADR 0050's Vulkan floor as pure functions: the floor check and the choices of device and queues.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Formats.h"
#include "VulkanApi.h"
#include "VulkanLoader.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI::vulkan {
    // The color attachments a pipeline holds: the floor's 8, which Limits::maxColorAttachments reports whatever more the
    // device offers.
    inline constexpr uint32_t kMaxColorAttachments = 8;

    // The device extensions the floor names, plus VK_KHR_unified_image_layouts, VK_EXT_memory_budget and
    // VK_EXT_depth_range_unrestricted, which are enabled where present and never required.
    struct ExtensionSet
    {
        bool descriptorHeap = false;
        bool untypedPointers = false;
        bool addressCommands = false;
        bool meshShader = false;
        bool accelerationStructure = false;
        bool rayQuery = false;
        bool unifiedImageLayouts = false;
        bool memoryBudget = false;
        bool depthRangeUnrestricted = false;
        // The floor requires either spelling (ADR 0058): it makes timestamps comparable across submissions (Vulkan 1.4,
        // `vkCmdWriteTimestamp2`), which a queue's begin times need; neither has a feature to enable.
        bool calibratedTimestamps = false;
        bool calibratedTimestampsExt = false;
        SwapchainExtensions presentation;
    };

    ExtensionSet extensionSet(std::span<const VkExtensionProperties> extensions);

    // The extensions `createDevice` enables: those of the floor but the two it only checks, and the optional ones where
    // present (ADR 0050).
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
        Checked, // Required, and not enabled: acceleration structures and ray queries (ADR 0050).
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

    // Storage reads and writes count only without a declared format, since a heap image is declared without one.
    FormatCapabilities nativeFormatCapabilities(VkFormatFeatureFlags2 features);

    // The view and sampler slots of the two heaps: each heap's size less its reserved range, over its descriptor's
    // size rounded up to the descriptor's alignment (ADR 0050). A view slot holds an image descriptor.
    struct HeapSlots
    {
        uint32_t views = 0;
        uint32_t samplers = 0;
    };

    HeapSlots heapSlots(const VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap);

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

    // `Unsupported` naming the device and the first item it lacks, in this order: Vulkan 1.4, the floor's extensions,
    // its features, the limits behind every `Limits` floor and the guaranteed format cells.
    Result<void> checkFloor(std::string_view deviceName, const FloorQuery& query);

    struct DeviceCandidate
    {
        std::string_view name;
        VkPhysicalDeviceType type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
        Result<void> floor; // `checkFloor`'s answer.
    };

    // The first discrete GPU in the loader's order that meets the floor, else the first of any type (ADR 0050); with
    // none, the first candidate's floor error, or `Unsupported` when there is no candidate.
    Result<size_t> chooseDevice(std::span<const DeviceCandidate> candidates);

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
