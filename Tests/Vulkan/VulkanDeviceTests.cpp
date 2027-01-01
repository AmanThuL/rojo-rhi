//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanDeviceTests.cpp
/// @brief Tests a Vulkan device against what it opened: the device chosen, its queues, its reports and its debug features.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Records.h"
#include "Support/MessageScope.h"
#include "Support/RequireCreated.h"
#include "TestSeams.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    std::vector<VkPhysicalDevice> physicalDevices(const DeviceImpl& impl)
    {
        uint32_t count = 0;
        REQUIRE(impl.vki.vkEnumeratePhysicalDevices(impl.instance, &count, nullptr) == VK_SUCCESS);
        std::vector<VkPhysicalDevice> physicals(count);
        REQUIRE(impl.vki.vkEnumeratePhysicalDevices(impl.instance, &count, physicals.data()) == VK_SUCCESS);
        physicals.resize(count);
        return physicals;
    }

    // What creation asks of a physical device before it makes a `VkDevice`: the floor, then the queues.
    vulkan::DeviceCandidate candidateOf(const DeviceImpl& impl, VkPhysicalDevice physical, const vulkan::PhysicalDeviceReport& report)
    {
        Result<void> floor = vulkan::floorOf(report);
        if (floor)
        {
            uint32_t count = 0;
            impl.vki.vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
            std::vector<VkQueueFamilyProperties> families(count);
            impl.vki.vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
            families.resize(count);
            if (const Result<vulkan::QueueChoice> queues = vulkan::chooseQueues(families); !queues)
            {
                floor = std::unexpected(Error{ ErrorCategory::Unsupported, std::format("{} ({})", queues.error().message, report.name) });
            }
        }
        return { report.name, report.type, std::move(floor) };
    }

    // `createDevice`, counting its `vkCreateDevice` calls; a Release build, which has no capture hook, counts none.
    Result<Device> createCounted([[maybe_unused]] uint32_t& calls)
    {
#if !defined(NDEBUG)
        const vulkan::CaptureDeviceCreateInfo capture([](const VkDeviceCreateInfo&, void* context) { ++*static_cast<uint32_t*>(context); }, &calls);
#endif
        return createDevice({ .pipelineCacheData = false });
    }

    // Destroys the device however the case leaves its scope.
    struct DeviceGuard
    {
        Device device;

        ~DeviceGuard()
        {
            destroyDevice(device);
        }
    };

    void countError(MessageSeverity severity, std::string_view, void* errors)
    {
        *static_cast<uint32_t*>(errors) += severity == MessageSeverity::Error ? 1u : 0u;
    }
} // namespace

TEST_CASE("a Vulkan device is created on the first discrete GPU that meets the floor", "[vulkan]")
{
    [[maybe_unused]] uint32_t calls = 0;
    const Result<Device> created = createCounted(calls);
    REQUIRE(created.has_value());
    const DeviceGuard guard{ *created };
    const DeviceImpl& impl = DeviceImpl::of(*created);
    CHECK(impl.device != VK_NULL_HANDLE);
    CHECK(vulkan::checkFloor(impl.floor.properties.core.properties.deviceName, impl.floor).has_value());

    const std::vector<VkPhysicalDevice> physicals = physicalDevices(impl);
    if (physicals.size() < 2)
    {
        SKIP("one Vulkan physical device: no choice to check");
    }
    std::vector<vulkan::PhysicalDeviceReport> reports;
    std::vector<vulkan::DeviceCandidate> candidates;
    reports.reserve(physicals.size());
    for (VkPhysicalDevice physical : physicals)
    {
        reports.push_back(vulkan::queryPhysicalDevice(impl.vki, physical));
    }
    for (size_t i = 0; i < reports.size(); ++i)
    {
        // Each device's answer, a device below 1.4 queried for its version alone.
        const vulkan::PhysicalDeviceReport& report = reports[i];
        INFO(report.name << ": " << (vulkan::floorOf(report) ? std::string("meets the floor") : vulkan::floorOf(report).error().message));
        CHECK(report.queried.has_value());
        candidates.push_back(candidateOf(impl, physicals[i], report));
    }
    // Whether the heap types refuse a GPU takes a `VkDevice` to ask. So a GPU picked ahead of the created one is accepted
    // as refused only if creation made a device for it too, one `vkCreateDevice` each.
    uint32_t passedOver = 0;
    Result<size_t> expected = vulkan::chooseDevice(candidates);
    REQUIRE(expected.has_value());
    while (physicals[*expected] != impl.physical)
    {
#if defined(NDEBUG)
        SKIP("a GPU picked ahead of the created one was passed over, which a Release build cannot confirm");
#endif
        candidates[*expected].floor = std::unexpected(Error{ ErrorCategory::Unsupported, "passed over" });
        ++passedOver;
        expected = vulkan::chooseDevice(candidates);
        REQUIRE(expected.has_value());
    }
    INFO("chosen: " << reports[*expected].name);
#if !defined(NDEBUG)
    CHECK(calls == passedOver + 1);
#endif
}

TEST_CASE("a Vulkan device refused for its heap types is destroyed, and the next candidate's is made and works", "[vulkan]")
{
    uint32_t errors = 0;
    const test::MessageScope scope(countError, &errors);
    {
        [[maybe_unused]] uint32_t calls = 0;
        const Result<Device> created = [&] {
            const vulkan::ListPhysicalDevicesTwice twice;
            const vulkan::RefuseHeapTypes seam(1);
            return createCounted(calls);
        }();
        REQUIRE(created.has_value());
        const DeviceGuard guard{ *created };
#if !defined(NDEBUG)
        CHECK(calls == 2);
#endif
        Device device = *created;
        const Heap heap = test::requireCreated(device.createHeap({ .size = 1 << 20, .memory = Memory::Gpu }), "heap");
        const Buffer buffer = test::requireCreated(device.createBuffer({ .size = 4096 }, {}, { .heap = heap }), "placed buffer");
        device.destroy(buffer);
        device.destroy(heap);
    }
    // In a Debug build the validation layer reports a device left alive at vkDestroyInstance.
    CHECK(errors == 0);
}

TEST_CASE("Vulkan creation whose every candidate is refused for its heap types fails as the first one does", "[vulkan]")
{
    uint32_t errors = 0;
    const test::MessageScope scope(countError, &errors);
    const Result<Device> refused = [] {
        const vulkan::ListPhysicalDevicesTwice twice;
        const vulkan::RefuseHeapTypes seam(UINT32_MAX);
        return createDevice({ .pipelineCacheData = false });
    }();
    if (refused)
    {
        destroyDevice(*refused);
    }
    REQUIRE_FALSE(refused.has_value());

    const Result<Device> again = createDevice({ .pipelineCacheData = false });
    REQUIRE(again.has_value());
    const DeviceGuard guard{ *again };
    const DeviceImpl& impl = DeviceImpl::of(*again);
    const VkPhysicalDevice physical = physicalDevices(impl).front();
    const vulkan::PhysicalDeviceReport first = vulkan::queryPhysicalDevice(impl.vki, physical);
    // The first listed GPU's answer is the error: its floor's or its queues', else the heap check's.
    const Result<void> floor = candidateOf(impl, physical, first).floor;
    if (floor)
    {
        CHECK(refused.error().category == ErrorCategory::Unsupported);
        CHECK(refused.error().message.find("is one the allocator takes for Memory::Gpu") != std::string::npos);
        CHECK(refused.error().message.ends_with(std::format("({})", first.name)));
    }
    else
    {
        CHECK(refused.error().category == floor.error().category);
        CHECK(refused.error().message == floor.error().message);
    }
    CHECK(errors == 0);
}

TEST_CASE("a Vulkan device reports its adapter, the API version and the heaps' slots", "[vulkan]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    const DeviceImpl& impl = DeviceImpl::of(*created);
    const Capabilities& capabilities = created->capabilities();
    CHECK(capabilities.adapterName == std::string_view(impl.floor.properties.core.properties.deviceName));
    CHECK(capabilities.floorName.starts_with("Vulkan 1."));
#if defined(ROJORHI_VULKAN_SETS)
    const vulkan::HeapSlots slots = vulkan::setSlots(impl.floor.properties, vulkan::hasLocalRead(impl.floor));
#else
    const vulkan::HeapSlots slots = vulkan::heapSlots(impl.floor.properties.descriptorHeap, vulkan::hasLocalRead(impl.floor));
#endif
    CHECK(capabilities.maxViews == slots.views);
    CHECK(capabilities.maxSamplers == slots.samplers);
    CHECK(capabilities.limits.maxViews == slots.views);
#if defined(ROJORHI_VULKAN_SETS)
    CHECK(capabilities.maxViews >= 65'536);
#else
    CHECK(capabilities.maxViews >= 996'926);
#endif
    CHECK(capabilities.maxSamplers >= 996);
#if defined(ROJORHI_VULKAN_SETS)
    CHECK_FALSE(capabilities.meshTasks);
    CHECK_FALSE(capabilities.meshTasksIndirect);
    CHECK(capabilities.limits.maxMeshTaskGroups == 0);
    CHECK(impl.core.requiresPointSizeWrite());
#else
    CHECK(capabilities.meshTasks);
    CHECK(capabilities.meshTasksIndirect);
    CHECK_FALSE(impl.core.requiresPointSizeWrite());
#endif
#if defined(__ANDROID__)
    CHECK(capabilities.sdrSwapchainFormat == Format::RGBA8Unorm);
#else
    CHECK(capabilities.sdrSwapchainFormat == Format::BGRA8Unorm);
#endif
    CHECK(capabilities.upscalers.empty());
    // Left optional on every floor, so the device reports what it has.
    CHECK(capabilities.float16 == (impl.floor.features.v12.shaderFloat16 == VK_TRUE));
    const VkPhysicalDeviceVulkan11Properties& v11 = impl.floor.properties.v11;
    const bool computeSubgroups =
        (v11.subgroupSupportedStages & VK_SHADER_STAGE_COMPUTE_BIT) != 0 && (v11.subgroupSupportedOperations & VK_SUBGROUP_FEATURE_BASIC_BIT) != 0;
    const bool waveBallot = computeSubgroups && (v11.subgroupSupportedOperations & VK_SUBGROUP_FEATURE_BALLOT_BIT) != 0;
    const bool waveArithmetic = computeSubgroups && (v11.subgroupSupportedOperations & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT) != 0;
    CHECK(capabilities.waveOps == (waveBallot && waveArithmetic));
    CHECK(capabilities.limits.minWaveSize == v11.subgroupSize);
    CHECK(capabilities.limits.maxWaveSize == v11.subgroupSize);
    CHECK(((impl.core.waveClasses() & core::kWaveBallot) != 0) == waveBallot);
    CHECK(((impl.core.waveClasses() & core::kWaveArithmetic) != 0) == waveArithmetic);
    const VkPhysicalDeviceLimits& nativeLimits = impl.floor.properties.core.properties.limits;
#if defined(ROJORHI_VULKAN_SETS)
    // A `sets` device reports what it has of what the Android floor leaves optional.
    const VkPhysicalDeviceFeatures& features = impl.floor.features.core.features;
    const bool multiDraw = features.multiDrawIndirect == VK_TRUE;
    const bool countedDraws = impl.floor.features.v12.drawIndirectCount == VK_TRUE && nativeLimits.maxDrawIndirectCount == UINT32_MAX;
    const bool calibrated = impl.floor.extensions.calibratedTimestamps || impl.floor.extensions.calibratedTimestampsExt;
    CHECK(capabilities.wireframe == (features.fillModeNonSolid == VK_TRUE));
    CHECK(capabilities.vertexStageWrites == (features.vertexPipelineStoresAndAtomics == VK_TRUE));
    CHECK(capabilities.indirectDrawCount == countedDraws);
    CHECK(capabilities.scopeTimings == (calibrated && impl.timestamps.frequency(QueueType::Graphics) != 0.0));
    CHECK(capabilities.limits.maxDrawIndirectCount == (multiDraw ? std::min<uint32_t>(nativeLimits.maxDrawIndirectCount, 16'777'216) : 1u));
    // Without `textureCompressionBC` a device may still sample single BC formats, as the format's own features say.
    const VkFormatFeatureFlags2 bc1 = impl.floor.formatFeatures[static_cast<size_t>(Format::BC1Unorm)];
    const bool samplesBc1 = features.textureCompressionBC == VK_TRUE || (bc1 & VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT) != 0;
    CHECK(created->formatCapabilities(Format::BC1Unorm).sampled == samplesBc1);
#if defined(ROJORHI_VULKAN_FEATURES_FLOOR)
    CHECK_FALSE(capabilities.wireframe);
    CHECK_FALSE(capabilities.vertexStageWrites);
    CHECK_FALSE(capabilities.indirectDrawCount);
    CHECK_FALSE(capabilities.float16);
    CHECK_FALSE(capabilities.waveOps);
    CHECK(impl.core.waveClasses() == 0);
    CHECK_FALSE(capabilities.scopeTimings);
    CHECK(capabilities.limits.maxDrawIndirectCount == 1);
    CHECK_FALSE(created->formatCapabilities(Format::BC1Unorm).sampled);
    CHECK_FALSE(created->formatCapabilities(Format::ASTC4x4Unorm).sampled);
    CHECK_FALSE(created->formatCapabilities(Format::ETC2RGB8Unorm).sampled);
    // Every limit of the floor's table is at its bound, whatever the device has above it.
    for (const vulkan::FloorLimit& limit : vulkan::floorLimits())
    {
        INFO(limit.name);
        CHECK(limit.get(impl.floor) == limit.bound);
    }
#endif
#else
    CHECK(capabilities.wireframe);
    CHECK(capabilities.vertexStageWrites);
    CHECK(capabilities.indirectDrawCount);
    CHECK(capabilities.scopeTimings);
    CHECK(capabilities.limits.maxDrawIndirectCount == 16'777'216);
    CHECK(nativeLimits.maxDrawIndirectCount == UINT32_MAX);
    CHECK(created->formatCapabilities(Format::BC1Unorm).sampled);
#endif
    CHECK(capabilities.limits.maxStorageClearsPerFrame == UINT32_MAX);
    CHECK(capabilities.limits.maxAddrOffset == capabilities.limits.maxBufferSize - 1);
    // A guaranteed cell, and one the core's ceiling clears whatever the device says.
#if defined(ROJORHI_VULKAN_SETS)
    // The alignment came from the driver: a storage buffer's is a multiple of the storage offset alignment.
    CHECK(impl.bufferAlignment % nativeLimits.minStorageBufferOffsetAlignment == 0);
    const uint64_t largest = std::min(impl.floor.properties.v13.maxBufferSize, impl.floor.properties.v11.maxMemoryAllocationSize);
    CHECK(capabilities.limits.maxBufferSize == largest - largest % impl.bufferAlignment);
    CHECK(created->formatCapabilities(Format::RGBA8Unorm).sampled);
#endif
    CHECK_FALSE(created->formatCapabilities(Format::R32Uint).blend);
    CHECK_FALSE(created->formatCapabilities(Format::RGBA8Unorm).sparse);
    destroyDevice(*created);
}

TEST_CASE("each queue type of a Vulkan device has a native queue", "[vulkan]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    for (const QueueType type : { QueueType::Graphics, QueueType::Compute, QueueType::Copy })
    {
        const QueueImpl& queue = QueueImpl::of(created->queue(type));
        INFO("queue type " << static_cast<int>(type));
        CHECK(queue.native != VK_NULL_HANDLE);
        CHECK(queue.type == type);
    }
    destroyDevice(*created);
}

TEST_CASE("two Vulkan devices coexist and are destroyed in either order", "[vulkan]")
{
    Result<Device> first = createDevice({ .label = "first" });
    Result<Device> second = createDevice({ .label = "second" });
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    CHECK(DeviceImpl::of(*first).device != DeviceImpl::of(*second).device);
    CHECK(DeviceImpl::of(*first).instance != DeviceImpl::of(*second).instance);
    destroyDevice(*first);
    CHECK(second->capabilities().maxViews > 0);
    destroyDevice(*second);
}

TEST_CASE("a Vulkan device has VK_EXT_debug_utils in Debug and the layer its build selects", "[vulkan]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    const DeviceImpl& impl = DeviceImpl::of(*created);
    const vulkan::DebugSelection selection = vulkan::debugSelection();
    // The instance was created with the layer exactly when the build selects it: vkCreateInstance fails rather than
    // drop a layer it was given.
    CHECK(impl.validationLayer == selection.validationLayer);
    if (selection.debugUtilsRequired || selection.validationLayer)
    {
        CHECK(impl.vki.vkCreateDebugUtilsMessengerEXT != nullptr);
        CHECK(impl.vki.vkSetDebugUtilsObjectNameEXT != nullptr);
    }
    destroyDevice(*created);
}

TEST_CASE("the loader's warnings about a layer are not forwarded, every other message is with its own severity", "[vulkan]")
{
    constexpr auto kGeneral = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
    constexpr auto kValidation = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    constexpr auto kWarning = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
    constexpr auto kError = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    // A machine's overlay layers, as the loader reports them on the tested machine.
    constexpr std::string_view kOld = "Layer VK_LAYER_RTSS uses API version 1.3 which is older than the application specified API version of 1.4.";
    constexpr std::string_view kDuplicate = "Removing layer VK_LAYER_EOS_Overlay (a.json) because it is a duplicate of VK_LAYER_EOS_Overlay (b.json)";
    CHECK_FALSE(vulkan::forwardedSeverity(kWarning, kGeneral, "Loader Message", kOld).has_value());
    CHECK_FALSE(vulkan::forwardedSeverity(kWarning, kGeneral, "Loader Message", kDuplicate).has_value());
    // A driver the loader skipped, and any loader error, are the device's business.
    CHECK(vulkan::forwardedSeverity(kWarning, kGeneral, "Loader Message", "loader_scanned_icd_add: skipping driver") == MessageSeverity::Warning);
    CHECK(vulkan::forwardedSeverity(kError, kGeneral, "Loader Message", kOld) == MessageSeverity::Error);
    CHECK(vulkan::forwardedSeverity(kWarning, kGeneral, "WARNING-CreateInstance-status-message", kOld) == MessageSeverity::Warning);
    CHECK(vulkan::forwardedSeverity(kWarning, kValidation, "Loader Message", kOld) == MessageSeverity::Warning);
    CHECK(vulkan::forwardedSeverity(kError, kValidation, "VUID-vkCmdDispatch-None-11308", "") == MessageSeverity::Error);
}

TEST_CASE("the Vulkan debug messenger skips formatting and emission for a dropped loader message", "[vulkan]")
{
    VkDebugUtilsMessengerCallbackDataEXT data{ VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT };
    data.pMessageIdName = "Loader Message";
    data.pMessage = "Removing layer VK_LAYER_EOS_Overlay (a.json) because it is a duplicate of VK_LAYER_EOS_Overlay (b.json)";

    static uint32_t formatCalls;
    formatCalls = 0;
    uint32_t sinkCalls = 0;
    {
        const test::MessageScope scope([](MessageSeverity, std::string_view, void* user) { ++*static_cast<uint32_t*>(user); }, &sinkCalls);
        vulkan::forwardDebugMessage(
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT, VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, data, [](std::string_view, std::string_view) {
                ++formatCalls;
                return std::string{};
            }
        );
    }

    CHECK(formatCalls == 0);
    CHECK(sinkCalls == 0);
}

TEST_CASE("a Vulkan device enables VK_KHR_unified_image_layouts when listed and allowed by its floor mode", "[vulkan]")
{
#if defined(NDEBUG)
    SKIP("VkDeviceCreateInfo capture seam is compiled in Debug builds only");
#else
    struct CapturedDeviceCreate
    {
        bool called = false;
        uint32_t unifiedExtensionCount = 0;
        uint32_t unifiedStructCount = 0;
        VkBool32 unifiedFeature = VK_FALSE;
    };
    CapturedDeviceCreate captured;
    Result<Device> created;
    {
        const vulkan::CaptureDeviceCreateInfo capture(
            [](const VkDeviceCreateInfo& info, void* context) {
                auto& out = *static_cast<CapturedDeviceCreate*>(context);
                // Creation may try more than one GPU; the last call made the device.
                out = {};
                out.called = true;
                for (uint32_t i = 0; i < info.enabledExtensionCount; ++i)
                {
                    if (std::string_view(info.ppEnabledExtensionNames[i]) == VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME)
                    {
                        ++out.unifiedExtensionCount;
                    }
                }
                for (auto* item = static_cast<const VkBaseInStructure*>(info.pNext); item != nullptr; item = item->pNext)
                {
                    if (item->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR)
                    {
                        ++out.unifiedStructCount;
                        out.unifiedFeature = reinterpret_cast<const VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR*>(item)->unifiedImageLayouts;
                    }
                }
            },
            &captured
        );
        created = createDevice();
    }
    REQUIRE(created.has_value());
    REQUIRE(captured.called);
    const DeviceImpl& impl = DeviceImpl::of(*created);

#if defined(ROJORHI_VULKAN_FEATURES_FLOOR)
    CHECK_FALSE(impl.floor.extensions.unifiedImageLayouts);
    CHECK(impl.floor.features.unifiedImageLayouts.unifiedImageLayouts == VK_FALSE);
    CHECK(captured.unifiedExtensionCount == 0u);
    CHECK(captured.unifiedStructCount == 0u);
    CHECK(captured.unifiedFeature == VK_FALSE);
#else
    const Result<std::vector<VkExtensionProperties>> advertised =
        vulkan::enumerate<VkExtensionProperties>("vkEnumerateDeviceExtensionProperties", [&](uint32_t* count, VkExtensionProperties* data) {
            return impl.vki.vkEnumerateDeviceExtensionProperties(impl.physical, nullptr, count, data);
        });
    REQUIRE(advertised.has_value());
    const bool advertisedUnified = vulkan::extensionSet(*advertised).unifiedImageLayouts;
    VkBool32 reportedUnified = VK_FALSE;
    if (advertisedUnified)
    {
        VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR unified{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR };
        VkPhysicalDeviceFeatures2 queried{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &unified };
        impl.vki.vkGetPhysicalDeviceFeatures2(impl.physical, &queried);
        reportedUnified = unified.unifiedImageLayouts;
    }
    CHECK(impl.floor.extensions.unifiedImageLayouts == advertisedUnified);
    CHECK(impl.floor.features.unifiedImageLayouts.unifiedImageLayouts == reportedUnified);
    CHECK(captured.unifiedExtensionCount == (advertisedUnified ? 1u : 0u));
    CHECK(captured.unifiedStructCount == (advertisedUnified ? 1u : 0u));
    CHECK(captured.unifiedFeature == reportedUnified);
#endif
    destroyDevice(*created);
#endif
}

TEST_CASE("a Vulkan device enables VK_KHR_maintenance10 and its feature only when listed", "[vulkan]")
{
#if defined(NDEBUG)
    SKIP("VkDeviceCreateInfo capture seam is compiled in Debug builds only");
#else
    const bool hide = GENERATE(false, true);
    CAPTURE(hide);
    struct CapturedDeviceCreate
    {
        bool called = false;
        uint32_t extensionCount = 0;
        uint32_t structCount = 0;
        VkBool32 feature = VK_FALSE;
    };
    CapturedDeviceCreate captured;
    Result<Device> created;
    {
        std::optional<vulkan::HideMaintenance10> hidden;
        if (hide)
        {
            hidden.emplace();
        }
        const vulkan::CaptureDeviceCreateInfo capture(
            [](const VkDeviceCreateInfo& info, void* context) {
                auto& out = *static_cast<CapturedDeviceCreate*>(context);
                // Creation may try more than one GPU; the last call made the device.
                out = {};
                out.called = true;
                for (uint32_t i = 0; i < info.enabledExtensionCount; ++i)
                {
                    if (std::string_view(info.ppEnabledExtensionNames[i]) == VK_KHR_MAINTENANCE_10_EXTENSION_NAME)
                    {
                        ++out.extensionCount;
                    }
                }
                for (auto* item = static_cast<const VkBaseInStructure*>(info.pNext); item != nullptr; item = item->pNext)
                {
                    if (item->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_10_FEATURES_KHR)
                    {
                        ++out.structCount;
                        out.feature = reinterpret_cast<const VkPhysicalDeviceMaintenance10FeaturesKHR*>(item)->maintenance10;
                    }
                }
            },
            &captured
        );
        created = createDevice({ .pipelineCacheData = false });
    }
    REQUIRE(created.has_value());
    REQUIRE(captured.called);
    const DeviceImpl& impl = DeviceImpl::of(*created);

    const Result<std::vector<VkExtensionProperties>> advertised =
        vulkan::enumerate<VkExtensionProperties>("vkEnumerateDeviceExtensionProperties", [&](uint32_t* count, VkExtensionProperties* data) {
            return impl.vki.vkEnumerateDeviceExtensionProperties(impl.physical, nullptr, count, data);
        });
    REQUIRE(advertised.has_value());
    const bool listed = vulkan::extensionSet(*advertised).maintenance10;
    VkPhysicalDeviceMaintenance10FeaturesKHR features{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_10_FEATURES_KHR };
    VkPhysicalDeviceMaintenance10PropertiesKHR properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_10_PROPERTIES_KHR };
    if (listed)
    {
        VkPhysicalDeviceFeatures2 queriedFeatures{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &features };
        impl.vki.vkGetPhysicalDeviceFeatures2(impl.physical, &queriedFeatures);
        VkPhysicalDeviceProperties2 queriedProperties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &properties };
        impl.vki.vkGetPhysicalDeviceProperties2(impl.physical, &queriedProperties);
    }
#if defined(ROJORHI_VULKAN_FEATURES_FLOOR)
    const bool enabled = false;
#else
    const bool enabled = listed && !hide;
#endif
    if (enabled)
    {
        CHECK(impl.floor.properties.maintenance10.resolveSrgbFormatAppliesTransferFunction == properties.resolveSrgbFormatAppliesTransferFunction);
        CHECK(
            impl.floor.properties.maintenance10.resolveSrgbFormatSupportsTransferFunctionControl == properties.resolveSrgbFormatSupportsTransferFunctionControl
        );
    }
    CHECK(impl.floor.extensions.maintenance10 == enabled);
    CHECK(impl.floor.features.maintenance10.maintenance10 == (enabled ? features.maintenance10 : VK_FALSE));
    CHECK(captured.extensionCount == (enabled ? 1u : 0u));
    CHECK(captured.structCount == (enabled ? 1u : 0u));
    CHECK(captured.feature == (enabled ? features.maintenance10 : VK_FALSE));
    destroyDevice(*created);
#endif
}
