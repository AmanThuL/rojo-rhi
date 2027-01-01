//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanFloorTests.cpp
/// @brief Tests the Vulkan hardware floor and the choices of device and queues over reported values, with no device.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/FormatFloor.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;
using namespace rojoRHI::vulkan;

namespace {
    // A device that reports each item of the floor exactly, and nothing more.
    FloorQuery passingQuery()
    {
        FloorQuery query;
#if !defined(ROJORHI_VULKAN_SETS)
        query.extensions = ExtensionSet{ true, true, true, true, true, true, false };
        query.extensions.calibratedTimestamps = true;
#endif
        for (const FloorFeature& feature : floorFeatures())
        {
            if (feature.need != FeatureNeed::Optional)
            {
                feature.set(query.features, VK_TRUE);
            }
        }
        VkPhysicalDeviceProperties& properties = query.properties.core.properties;
#if defined(ROJORHI_VULKAN_SETS)
        properties.apiVersion = VK_API_VERSION_1_3;
#else
        properties.apiVersion = VK_API_VERSION_1_4;
#endif
        VkPhysicalDeviceLimits& limits = properties.limits;
#if defined(ROJORHI_VULKAN_SETS)
        // The least Vulkan 1.3 allows, which is the Android floor.
        limits.minUniformBufferOffsetAlignment = 256;
        limits.maxImageDimension1D = 4'096;
        limits.maxImageDimension2D = 4'096;
        limits.maxFramebufferWidth = 4'096;
        limits.maxFramebufferHeight = 4'096;
        limits.maxImageDimension3D = 256;
        limits.maxImageDimensionCube = 4'096;
        limits.maxImageArrayLayers = 256;
        limits.maxColorAttachments = 4;
        limits.maxSamplerAnisotropy = 16.0f;
        limits.maxSamplerLodBias = 2.0f;
        limits.maxDrawIndirectCount = 1;
        limits.maxComputeWorkGroupCount[0] = 65'535;
        limits.maxComputeWorkGroupCount[1] = 65'535;
        limits.maxComputeWorkGroupCount[2] = 65'535;
        limits.maxComputeWorkGroupInvocations = 128;
        limits.maxComputeWorkGroupSize[0] = 128;
        limits.maxComputeWorkGroupSize[1] = 128;
        limits.maxComputeWorkGroupSize[2] = 64;
        limits.maxComputeSharedMemorySize = 16'384;
#else
        limits.minUniformBufferOffsetAlignment = 256;
        limits.maxImageDimension1D = 16'384;
        limits.maxImageDimension2D = 16'384;
        limits.maxFramebufferWidth = 16'384;
        limits.maxFramebufferHeight = 16'384;
        limits.maxImageDimension3D = 2'048;
        limits.maxImageDimensionCube = 16'384;
        limits.maxImageArrayLayers = 2'048;
        limits.maxColorAttachments = 8;
        limits.maxSamplerAnisotropy = 16.0f;
        limits.maxSamplerLodBias = 15.0f;
        limits.maxDrawIndirectCount = UINT32_MAX;
        limits.maxComputeWorkGroupCount[0] = 65'535;
        limits.maxComputeWorkGroupCount[1] = 65'535;
        limits.maxComputeWorkGroupCount[2] = 65'535;
        limits.maxComputeWorkGroupInvocations = 1'024;
        limits.maxComputeWorkGroupSize[0] = 1'024;
        limits.maxComputeWorkGroupSize[1] = 1'024;
        limits.maxComputeWorkGroupSize[2] = 64;
        limits.maxComputeSharedMemorySize = 32'768;
#endif
        query.properties.v13.maxBufferSize = uint64_t{ 1 } << 29;
#if defined(ROJORHI_VULKAN_SETS)
        query.properties.v11.maxMemoryAllocationSize = uint64_t{ 1 } << 29;
        // The two counts at the floor are the set's limits that a case lowers; every other bound is above them.
        VkPhysicalDeviceVulkan12Properties& v12 = query.properties.v12;
        v12.maxPerStageDescriptorUpdateAfterBindSampledImages = 1u << 20;
        v12.maxPerStageDescriptorUpdateAfterBindStorageImages = 1u << 20;
        v12.maxDescriptorSetUpdateAfterBindSampledImages = 65'536;
        v12.maxDescriptorSetUpdateAfterBindStorageImages = 1u << 20;
        v12.maxPerStageDescriptorUpdateAfterBindSamplers = 4'000;
        v12.maxDescriptorSetUpdateAfterBindSamplers = 996;
        v12.maxPerStageUpdateAfterBindResources = UINT32_MAX;
        v12.maxUpdateAfterBindDescriptorsInAllPools = UINT32_MAX;
        limits.maxSamplerAllocationCount = 4'000;
#else
        VkPhysicalDeviceMeshShaderPropertiesEXT& mesh = query.properties.meshShader;
        for (int i = 0; i < 3; ++i)
        {
            mesh.maxMeshWorkGroupCount[i] = 65'535;
            mesh.maxTaskWorkGroupCount[i] = 65'535;
        }
        mesh.maxMeshWorkGroupTotalCount = 4'194'304;
        mesh.maxTaskWorkGroupTotalCount = 4'194'304;
        VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap = query.properties.descriptorHeap;
        heap.imageDescriptorSize = 32;
        heap.imageDescriptorAlignment = 32;
        heap.maxResourceHeapSize = uint64_t{ 996'926 } * 32;
        heap.samplerDescriptorSize = 32;
        heap.samplerDescriptorAlignment = 32;
        heap.maxSamplerHeapSize = uint64_t{ 996 } * 32;
#endif
        for (const FormatGuarantee& row : formatGuarantees())
        {
            VkFormatFeatureFlags2 features = 0;
            features |= row.sampled ? VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT : 0;
            features |= row.filterLinear ? VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT : 0;
            features |= row.storageRead ? VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT : 0;
            features |= row.storageWrite ? VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT : 0;
            features |= row.colorAttachment ? VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT : 0;
            features |= row.blend ? VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BLEND_BIT : 0;
            features |= row.depthAttachment ? VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT : 0;
            query.formatFeatures[static_cast<size_t>(row.format)] = features;
        }
        return query;
    }

    constexpr uint32_t kLargeTextureExtent = 32'768;

    void raiseTextureExtentLimits(VkPhysicalDeviceLimits& limits)
    {
        limits.maxImageDimension1D = kLargeTextureExtent;
        limits.maxImageDimension2D = kLargeTextureExtent;
        limits.maxImageDimension3D = kLargeTextureExtent;
        limits.maxImageDimensionCube = kLargeTextureExtent;
        limits.maxFramebufferWidth = kLargeTextureExtent;
        limits.maxFramebufferHeight = kLargeTextureExtent;
    }

    // The message of `checkFloor`'s refusal, which must be `Unsupported`.
    std::string refusal(const FloorQuery& query)
    {
        const Result<void> checked = checkFloor("Test GPU", query);
        REQUIRE_FALSE(checked.has_value());
        CHECK(checked.error().category == ErrorCategory::Unsupported);
        CHECK(checked.error().message.starts_with("the Vulkan floor is not met on Test GPU: "));
        return checked.error().message;
    }

    bool contains(std::string_view text, std::string_view part)
    {
        return text.find(part) != std::string_view::npos;
    }

    VkQueueFamilyProperties family(VkQueueFlags flags, uint32_t count)
    {
        VkQueueFamilyProperties properties = {};
        properties.queueFlags = flags;
        properties.queueCount = count;
        return properties;
    }
} // namespace

TEST_CASE("the Vulkan floor accepts a device that reports exactly the floor", "[vulkan]")
{
    CHECK(checkFloor("Test GPU", passingQuery()).has_value());
}

#if defined(ROJORHI_VULKAN_SETS)
TEST_CASE("the Vulkan floor names Vulkan 1.3 when the device reports 1.2", "[vulkan]")
{
    FloorQuery query = passingQuery();
    query.properties.core.properties.apiVersion = VK_API_VERSION_1_2;
    CHECK(contains(refusal(query), "Vulkan 1.3 (the device reports 1.2.0)"));
}
#else
TEST_CASE("the Vulkan floor names Vulkan 1.4 when the device reports 1.3", "[vulkan]")
{
    FloorQuery query = passingQuery();
    query.properties.core.properties.apiVersion = VK_API_VERSION_1_3;
    CHECK(contains(refusal(query), "Vulkan 1.4 (the device reports 1.3.0)"));
}

TEST_CASE("the Vulkan floor names each of its seven extensions the device lacks", "[vulkan]")
{
    const std::pair<bool ExtensionSet::*, std::string_view> extensions[] = {
        { &ExtensionSet::descriptorHeap, "VK_EXT_descriptor_heap" },
        { &ExtensionSet::untypedPointers, "VK_KHR_shader_untyped_pointers" },
        { &ExtensionSet::addressCommands, "VK_KHR_device_address_commands" },
        { &ExtensionSet::meshShader, "VK_EXT_mesh_shader" },
        { &ExtensionSet::accelerationStructure, "VK_KHR_acceleration_structure" },
        { &ExtensionSet::rayQuery, "VK_KHR_ray_query" },
        { &ExtensionSet::calibratedTimestamps, "VK_KHR_calibrated_timestamps" },
    };
    for (const auto& [member, name] : extensions)
    {
        FloorQuery query = passingQuery();
        query.extensions.*member = false;
        INFO(name);
        CHECK(contains(refusal(query), std::string("the device extension ") + std::string(name)));
    }
}

TEST_CASE("the Vulkan floor takes VK_EXT_calibrated_timestamps where the KHR spelling is absent", "[vulkan]")
{
    FloorQuery query = passingQuery();
    query.extensions.calibratedTimestamps = false;
    query.extensions.calibratedTimestampsExt = true;
    CHECK(checkFloor("Test GPU", query).has_value());
}
#endif

TEST_CASE("the Vulkan floor names each required feature the device lacks", "[vulkan]")
{
    size_t required = 0;
    for (const FloorFeature& feature : floorFeatures())
    {
        if (feature.need == FeatureNeed::Optional)
        {
            continue;
        }
        ++required;
        FloorQuery query = passingQuery();
        feature.set(query.features, VK_FALSE);
        INFO(feature.name);
        CHECK(contains(refusal(query), std::string("the feature ") + std::string(feature.name)));
    }
#if defined(ROJORHI_VULKAN_SETS)
    CHECK(required == 43); // The Android floor's required features.
#else
    CHECK(required > 40);
#endif
}

#if defined(ROJORHI_VULKAN_SETS)
TEST_CASE("the Android floor's mask clears the optional features, the extensions but presentation's and the BC formats", "[vulkan]")
{
    FloorQuery query = passingQuery();
    for (const FloorFeature& feature : floorFeatures())
    {
        feature.set(query.features, VK_TRUE);
    }
    query.extensions.memoryBudget = true;
    query.extensions.depthRangeUnrestricted = true;
    query.extensions.calibratedTimestamps = true;
    query.extensions.calibratedTimestampsExt = true;
    query.extensions.dynamicRenderingLocalRead = true;
    query.extensions.unifiedImageLayouts = true;
    query.extensions.maintenance10 = true;
    query.extensions.presentation.swapchain = true;
    query.properties.v11.subgroupSize = 32;
    query.properties.v11.subgroupSupportedStages = VK_SHADER_STAGE_COMPUTE_BIT;
    query.properties.v11.subgroupSupportedOperations =
        VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT;
    const FloorQuery before = query;
    maskToAndroidFloor(query);

    std::vector<std::string_view> cleared;
    for (const FloorFeature& feature : floorFeatures())
    {
        INFO(feature.name);
        CHECK((feature.get(query.features) == VK_FALSE) == (feature.need == FeatureNeed::Optional));
        if (feature.need == FeatureNeed::Optional)
        {
            cleared.push_back(feature.name.substr(feature.name.find("::") + 2));
        }
    }
    std::ranges::sort(cleared);
    CHECK(
        cleared == std::vector<std::string_view>{ "drawIndirectCount",
                                                  "dynamicRenderingLocalRead",
                                                  "fillModeNonSolid",
                                                  "maintenance10",
                                                  "multiDrawIndirect",
                                                  "shaderFloat16",
                                                  "textureCompressionASTC_LDR",
                                                  "textureCompressionBC",
                                                  "textureCompressionETC2",
                                                  "unifiedImageLayouts",
                                                  "vertexPipelineStoresAndAtomics" }
    );
    CHECK_FALSE(query.extensions.memoryBudget);
    CHECK_FALSE(query.extensions.depthRangeUnrestricted);
    CHECK_FALSE(query.extensions.calibratedTimestamps);
    CHECK_FALSE(query.extensions.calibratedTimestampsExt);
    CHECK_FALSE(query.extensions.dynamicRenderingLocalRead);
    CHECK_FALSE(query.extensions.unifiedImageLayouts);
    CHECK_FALSE(query.extensions.maintenance10);
    CHECK(query.extensions.presentation.swapchain);
    CHECK(std::ranges::none_of(enabledExtensions(query.extensions), [](const char* name) {
        return std::string_view(name) == VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME;
    }));
    FeatureChain maskedFeatures;
    maskedFeatures.link(query.extensions);
    for (auto* item = static_cast<const VkBaseInStructure*>(maskedFeatures.core.pNext); item != nullptr; item = item->pNext)
    {
        CHECK(item->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR);
    }
    maskedFeatures.unlink();
    for (const FormatGuarantee& row : formatGuarantees())
    {
        INFO(row.name);
        const size_t index = static_cast<size_t>(row.format);
        CHECK(query.formatFeatures[index] == (row.name.starts_with("BC") ? 0 : before.formatFeatures[index]));
    }
    CHECK(
        query.properties.v11.subgroupSupportedOperations == static_cast<VkSubgroupFeatureFlags>(VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT)
    );
    CHECK(query.properties.v11.subgroupSize == before.properties.v11.subgroupSize);
    CHECK(query.properties.v11.subgroupSupportedStages == before.properties.v11.subgroupSupportedStages);
    // What is left is a device the floor accepts.
    CHECK(checkFloor("Test GPU", query).has_value());
}

TEST_CASE("the Android floor's mask lowers each limit to the floor's bound", "[vulkan]")
{
    FloorQuery query = passingQuery();
    for (const FloorLimit& limit : floorLimits())
    {
        // Better than the floor: twice a count or a size, half an alignment.
        limit.set(query, limit.atMost ? limit.bound / 2 : limit.bound * 2);
    }
    VkPhysicalDeviceLimits& native = query.properties.core.properties.limits;
    native.maxFramebufferWidth = 1u << 20;
    native.maxFramebufferHeight = 1u << 20;
    maskToAndroidFloor(query);

    for (const FloorLimit& limit : floorLimits())
    {
        INFO(limit.name);
        CHECK(limit.get(query) == limit.bound);
    }
    CHECK(checkFloor("Test GPU", query).has_value());
}

// A device is never given more than it has, so a limit short of the floor stays short and the floor still refuses it.
TEST_CASE("the Android floor's mask raises no count or size", "[vulkan]")
{
    for (const FloorLimit& limit : floorLimits())
    {
        INFO(limit.name);
        FloorQuery query = passingQuery();
        const uint64_t past = limit.atMost ? limit.bound * 2 : limit.bound - 1;
        limit.set(query, past);
        maskToAndroidFloor(query);
        CHECK(limit.get(query) == past);
    }
}

TEST_CASE("the Android floor's mask leaves the short limit of several the one named", "[vulkan]")
{
    FloorQuery query = passingQuery();
    query.properties.v12.maxDescriptorSetUpdateAfterBindSampledImages = 100'000;
    query.properties.v12.maxDescriptorSetUpdateAfterBindStorageImages = 32'768;
    maskToAndroidFloor(query);
    CHECK(contains(refusal(query), "maxDescriptorSetUpdateAfterBindStorageImages"));
}

TEST_CASE("a sets build's floor requires exactly its 43 features", "[vulkan]")
{
    constexpr std::array<std::string_view, 43> expected{
        // Vulkan 1.0.
        "VkPhysicalDeviceFeatures::fullDrawIndexUint32",
        "VkPhysicalDeviceFeatures::drawIndirectFirstInstance",
        "VkPhysicalDeviceFeatures::samplerAnisotropy",
        "VkPhysicalDeviceFeatures::shaderStorageImageExtendedFormats",
        "VkPhysicalDeviceFeatures::shaderStorageImageReadWithoutFormat",
        "VkPhysicalDeviceFeatures::shaderStorageImageWriteWithoutFormat",
        "VkPhysicalDeviceFeatures::imageCubeArray",
        "VkPhysicalDeviceFeatures::independentBlend",
        "VkPhysicalDeviceFeatures::fragmentStoresAndAtomics",
        "VkPhysicalDeviceFeatures::shaderInt64",
        "VkPhysicalDeviceFeatures::shaderInt16",
        "VkPhysicalDeviceFeatures::depthClamp",
        "VkPhysicalDeviceFeatures::depthBiasClamp",
        "VkPhysicalDeviceFeatures::shaderImageGatherExtended",
        "VkPhysicalDeviceFeatures::shaderSampledImageArrayDynamicIndexing",
        "VkPhysicalDeviceFeatures::shaderStorageImageArrayDynamicIndexing",
        // Vulkan 1.1.
        "VkPhysicalDeviceVulkan11Features::shaderDrawParameters",
        "VkPhysicalDeviceVulkan11Features::storageBuffer16BitAccess",
        // Vulkan 1.2.
        "VkPhysicalDeviceVulkan12Features::bufferDeviceAddress",
        "VkPhysicalDeviceVulkan12Features::timelineSemaphore",
        "VkPhysicalDeviceVulkan12Features::scalarBlockLayout",
        "VkPhysicalDeviceVulkan12Features::vulkanMemoryModel",
        "VkPhysicalDeviceVulkan12Features::vulkanMemoryModelDeviceScope",
        "VkPhysicalDeviceVulkan12Features::shaderInt8",
        "VkPhysicalDeviceVulkan12Features::storageBuffer8BitAccess",
        "VkPhysicalDeviceVulkan12Features::hostQueryReset",
        "VkPhysicalDeviceVulkan12Features::shaderSampledImageArrayNonUniformIndexing",
        "VkPhysicalDeviceVulkan12Features::shaderStorageImageArrayNonUniformIndexing",
        "VkPhysicalDeviceVulkan12Features::runtimeDescriptorArray",
        "VkPhysicalDeviceVulkan12Features::descriptorBindingSampledImageUpdateAfterBind",
        "VkPhysicalDeviceVulkan12Features::descriptorBindingStorageImageUpdateAfterBind",
        "VkPhysicalDeviceVulkan12Features::descriptorBindingUpdateUnusedWhilePending",
        "VkPhysicalDeviceVulkan12Features::descriptorBindingPartiallyBound",
        "VkPhysicalDeviceVulkan12Features::separateDepthStencilLayouts",
        "VkPhysicalDeviceVulkan12Features::uniformBufferStandardLayout",
        "VkPhysicalDeviceVulkan12Features::subgroupBroadcastDynamicId",
        // Vulkan 1.3.
        "VkPhysicalDeviceVulkan13Features::dynamicRendering",
        "VkPhysicalDeviceVulkan13Features::synchronization2",
        "VkPhysicalDeviceVulkan13Features::maintenance4",
        "VkPhysicalDeviceVulkan13Features::shaderDemoteToHelperInvocation",
        "VkPhysicalDeviceVulkan13Features::subgroupSizeControl",
        "VkPhysicalDeviceVulkan13Features::computeFullSubgroups",
        "VkPhysicalDeviceVulkan13Features::pipelineCreationCacheControl",
    };
    std::vector<std::string_view> required;
    for (const FloorFeature& feature : floorFeatures())
    {
        if (feature.need != FeatureNeed::Optional)
        {
            required.push_back(feature.name);
        }
    }
    CHECK(required.size() == 43);
    for (const std::string_view name : expected)
    {
        CAPTURE(name);
        CHECK(std::ranges::count(required, name) == 1);
    }
}

// An optional row is enabled where the device has it and never refused.
TEST_CASE("a sets device without BC, vertex-stage writes, multi-draw and counted draws meets the floor", "[vulkan]")
{
    for (const std::string_view name : { "VkPhysicalDeviceFeatures::textureCompressionBC",
                                         "VkPhysicalDeviceFeatures::vertexPipelineStoresAndAtomics",
                                         "VkPhysicalDeviceFeatures::multiDrawIndirect",
                                         "VkPhysicalDeviceVulkan12Features::drawIndirectCount" })
    {
        CAPTURE(name);
        const auto feature = std::ranges::find(floorFeatures(), name, &FloorFeature::name);
        REQUIRE(feature != floorFeatures().end());
        CHECK(feature->need == FeatureNeed::Optional);
        FloorQuery query = passingQuery();
        feature->set(query.features, VK_FALSE);
        CHECK(checkFloor("Test GPU", query).has_value());
    }
}
#endif

TEST_CASE("an sRGB resolve is linear where maintenance10 reports the conversion or lets a pass ask for it", "[vulkan]")
{
    FloorQuery query = passingQuery();
    VkPhysicalDeviceMaintenance10PropertiesKHR& properties = query.properties.maintenance10;
    properties.resolveSrgbFormatAppliesTransferFunction = VK_TRUE;
    properties.resolveSrgbFormatSupportsTransferFunctionControl = VK_TRUE;
    // Without the extension and its feature, what the properties hold says nothing.
    CHECK_FALSE(hasLinearSrgbResolve(query));
    CHECK_FALSE(forcesSrgbResolve(query));
    query.extensions.maintenance10 = true;
    CHECK_FALSE(hasLinearSrgbResolve(query));
    query.features.maintenance10.maintenance10 = VK_TRUE;
    CHECK(hasLinearSrgbResolve(query));
    CHECK_FALSE(forcesSrgbResolve(query));
    // A device that applies the conversion needs no control of it.
    properties.resolveSrgbFormatSupportsTransferFunctionControl = VK_FALSE;
    CHECK(hasLinearSrgbResolve(query));
    CHECK_FALSE(forcesSrgbResolve(query));
    properties.resolveSrgbFormatSupportsTransferFunctionControl = VK_TRUE;
    properties.resolveSrgbFormatAppliesTransferFunction = VK_FALSE;
    CHECK(hasLinearSrgbResolve(query));
    CHECK(forcesSrgbResolve(query));
    properties.resolveSrgbFormatSupportsTransferFunctionControl = VK_FALSE;
    CHECK_FALSE(hasLinearSrgbResolve(query));
    CHECK_FALSE(forcesSrgbResolve(query));
    CHECK(checkFloor("Test GPU", query).has_value());
}

TEST_CASE("VK_KHR_maintenance10 is enabled, queried and chained only when listed", "[vulkan]")
{
    VkExtensionProperties listed = {};
    std::ranges::copy(std::string_view(VK_KHR_MAINTENANCE_10_EXTENSION_NAME), listed.extensionName);
    const ExtensionSet with = extensionSet(std::array{ listed });
    CHECK(with.maintenance10);
    const ExtensionSet without{};

    const auto featureRow = std::ranges::find(floorFeatures(), "VkPhysicalDeviceMaintenance10FeaturesKHR::maintenance10", &FloorFeature::name);
    REQUIRE(featureRow != floorFeatures().end());
    CHECK(featureRow->need == FeatureNeed::Optional);

    const auto enables = [](const ExtensionSet& extensions) {
        const std::vector<const char*> names = enabledExtensions(extensions);
        return std::ranges::any_of(names, [](const char* name) { return std::string_view(name) == VK_KHR_MAINTENANCE_10_EXTENSION_NAME; });
    };
    CHECK(enables(with));
    CHECK_FALSE(enables(without));

    const auto chains = [](const void* first, VkStructureType type) {
        for (auto* item = static_cast<const VkBaseInStructure*>(first); item != nullptr; item = item->pNext)
        {
            if (item->sType == type)
            {
                return true;
            }
        }
        return false;
    };
    for (const ExtensionSet& extensions : { with, without })
    {
        FeatureChain features;
        features.link(extensions);
        CHECK(chains(features.core.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_10_FEATURES_KHR) == extensions.maintenance10);
        features.unlink();
        PropertyChain properties;
        properties.link(extensions);
        CHECK(chains(properties.core.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_10_PROPERTIES_KHR) == extensions.maintenance10);
        properties.unlink();
    }
}

TEST_CASE("the Vulkan floor is met without unified image layouts", "[vulkan]")
{
    FloorQuery query = passingQuery();
    query.extensions.unifiedImageLayouts = false;
    query.features.unifiedImageLayouts.unifiedImageLayouts = VK_FALSE;
    CHECK(checkFloor("Test GPU", query).has_value());
}

TEST_CASE("the Vulkan floor is met without shaderFloat16, which it never requires", "[vulkan]")
{
    const auto feature = std::ranges::find(floorFeatures(), "VkPhysicalDeviceVulkan12Features::shaderFloat16", &FloorFeature::name);
    REQUIRE(feature != floorFeatures().end());
    CHECK(feature->need == FeatureNeed::Optional);
    FloorQuery query = passingQuery();
    feature->set(query.features, VK_FALSE);
    CHECK(checkFloor("Test GPU", query).has_value());
}

TEST_CASE("ASTC LDR and ETC2 are optional features that gate their format families independently", "[vulkan]")
{
    constexpr std::array astcFormats{ Format::ASTC4x4Unorm, Format::ASTC4x4Unorm_sRGB, Format::ASTC5x5Unorm, Format::ASTC5x5Unorm_sRGB,
                                      Format::ASTC6x6Unorm, Format::ASTC6x6Unorm_sRGB, Format::ASTC8x8Unorm, Format::ASTC8x8Unorm_sRGB };
    constexpr std::array etc2Formats{ Format::ETC2RGB8Unorm,       Format::ETC2RGB8Unorm_sRGB, Format::ETC2RGBA8Unorm,
                                      Format::ETC2RGBA8Unorm_sRGB, Format::EACR11Unorm,        Format::EACRG11Unorm };
    for (const std::string_view name : { "VkPhysicalDeviceFeatures::textureCompressionASTC_LDR", "VkPhysicalDeviceFeatures::textureCompressionETC2" })
    {
        CAPTURE(name);
        const auto feature = std::ranges::find(floorFeatures(), name, &FloorFeature::name);
        REQUIRE(feature != floorFeatures().end());
        CHECK(feature->need == FeatureNeed::Optional);
    }
    FloorQuery query = passingQuery();
    query.features.core.features.textureCompressionASTC_LDR = VK_FALSE;
    query.features.core.features.textureCompressionETC2 = VK_FALSE;
    for (const Format format : astcFormats)
    {
        query.formatFeatures[static_cast<size_t>(format)] = 0;
    }
    for (const Format format : etc2Formats)
    {
        query.formatFeatures[static_cast<size_t>(format)] = 0;
    }
    CHECK(checkFloor("Test GPU", query).has_value());

    for (const bool astc : { false, true })
    {
        for (const bool etc2 : { false, true })
        {
            CAPTURE(astc, etc2);
            FeatureChain features;
            features.core.features.textureCompressionASTC_LDR = astc ? VK_TRUE : VK_FALSE;
            features.core.features.textureCompressionETC2 = etc2 ? VK_TRUE : VK_FALSE;
            for (const Format format : astcFormats)
            {
                CAPTURE(static_cast<uint32_t>(format));
                CHECK(formatFeatureEnabled(format, features) == astc);
            }
            for (const Format format : etc2Formats)
            {
                CAPTURE(static_cast<uint32_t>(format));
                CHECK(formatFeatureEnabled(format, features) == etc2);
            }
            CHECK(formatFeatureEnabled(Format::RGBA8Unorm, features));
            CHECK(formatFeatureEnabled(Format::BC1Unorm, features));
        }
    }
}

TEST_CASE("reportCapabilities gates ASTC and ETC2 format capabilities by their optional features", "[vulkan]")
{
    constexpr std::array kAstcFormats{ Format::ASTC4x4Unorm, Format::ASTC4x4Unorm_sRGB, Format::ASTC5x5Unorm, Format::ASTC5x5Unorm_sRGB,
                                       Format::ASTC6x6Unorm, Format::ASTC6x6Unorm_sRGB, Format::ASTC8x8Unorm, Format::ASTC8x8Unorm_sRGB };
    constexpr std::array kEtc2Formats{ Format::ETC2RGB8Unorm,       Format::ETC2RGB8Unorm_sRGB, Format::ETC2RGBA8Unorm,
                                       Format::ETC2RGBA8Unorm_sRGB, Format::EACR11Unorm,        Format::EACRG11Unorm };
    constexpr VkFormatFeatureFlags2 kSampledLinear = VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    for (const bool astc : { false, true })
    {
        for (const bool etc2 : { false, true })
        {
            CAPTURE(astc, etc2);
            DeviceImpl impl(DeviceDesc{});
            impl.floor.features.core.features.textureCompressionASTC_LDR = astc ? VK_TRUE : VK_FALSE;
            impl.floor.features.core.features.textureCompressionETC2 = etc2 ? VK_TRUE : VK_FALSE;
            for (const Format format : kAstcFormats)
            {
                impl.floor.formatFeatures[static_cast<size_t>(format)] = kSampledLinear;
            }
            for (const Format format : kEtc2Formats)
            {
                impl.floor.formatFeatures[static_cast<size_t>(format)] = kSampledLinear;
            }
            // With no reported attachment formats, reporting capabilities makes no native queries.
            REQUIRE(reportCapabilities(impl).has_value());
            for (const Format format : kAstcFormats)
            {
                CAPTURE(static_cast<uint32_t>(format));
                const FormatCapabilities caps = impl.core.formatCapabilities(format);
                CHECK(caps.sampled == astc);
                CHECK(caps.filterLinear == astc);
            }
            for (const Format format : kEtc2Formats)
            {
                CAPTURE(static_cast<uint32_t>(format));
                const FormatCapabilities caps = impl.core.formatCapabilities(format);
                CHECK(caps.sampled == etc2);
                CHECK(caps.filterLinear == etc2);
            }
        }
    }
}

TEST_CASE("the Vulkan floor names each limit it checks past its bound", "[vulkan]")
{
    for (const FloorLimit& limit : floorLimits())
    {
        INFO(limit.name);
        FloorQuery query = passingQuery();
        REQUIRE(limit.get(query) == limit.bound);
        const uint64_t past = limit.atMost ? limit.bound * 2 : limit.bound - 1;
        limit.set(query, past);
        CHECK(limit.get(query) == past);
        const std::string_view side = limit.atMost ? "above its ceiling of" : "below its floor of";
        CHECK(contains(refusal(query), std::format("{} is {}, {} {}", limit.name, past, side, limit.bound)));
    }
    // One row for each limit chapter 02's cell names, the two slot counts and the LOD bias among them.
#if defined(ROJORHI_VULKAN_SETS)
    // No mesh shading, so neither of its two rows; no draw count, which may be 1; no LOD bias, which the backend never sets.
    CHECK(floorLimits().size() == 18);
#else
    CHECK(floorLimits().size() == 21);
#endif
}

#if defined(ROJORHI_VULKAN_SETS)
TEST_CASE("a sets build's floor accepts a native draw count of one record or of 65535", "[vulkan]")
{
    FloorQuery query = passingQuery();
    for (const uint32_t count : std::array<uint32_t, 3>{ 1, 65'535, UINT32_MAX })
    {
        CAPTURE(count);
        query.properties.core.properties.limits.maxDrawIndirectCount = count;
        CHECK(checkFloor("Test GPU", query).has_value());
    }
}
#else
TEST_CASE("the Vulkan floor refuses a device whose native draw count is below UINT32_MAX", "[vulkan]")
{
    FloorQuery query = passingQuery();
    VkPhysicalDeviceLimits& native = query.properties.core.properties.limits;
    for (const uint32_t count : std::array<uint32_t, 2>{ UINT32_MAX - 1, 65'535 })
    {
        CAPTURE(count);
        native.maxDrawIndirectCount = count;
        CHECK(contains(refusal(query), std::format("maxDrawIndirectCount (a GPU count up to UINT32_MAX) is {}, below its floor of 4294967295", count)));
    }
    native.maxDrawIndirectCount = UINT32_MAX;
    CHECK(checkFloor("Test GPU", query).has_value());
}
#endif

TEST_CASE("the Vulkan floor refuses a device whose framebuffer is shorter than its 2D images", "[vulkan]")
{
    FloorQuery query = passingQuery();
#if defined(ROJORHI_VULKAN_SETS)
    query.properties.core.properties.limits.maxFramebufferHeight = 2'048;
    CHECK(contains(
        refusal(query), "maxImageDimension2D, maxFramebufferWidth and maxFramebufferHeight (Limits::maxTextureDimension2D) is 2048, below its floor of 4096"
    ));
#else
    query.properties.core.properties.limits.maxFramebufferHeight = 8'192;
    CHECK(contains(
        refusal(query), "maxImageDimension2D, maxFramebufferWidth and maxFramebufferHeight (Limits::maxTextureDimension2D) is 8192, below its floor of 16384"
    ));
#endif
}

TEST_CASE("the Vulkan floor refuses a device whose framebuffer is narrower than its 1D images", "[vulkan]")
{
    FloorQuery query = passingQuery();
#if defined(ROJORHI_VULKAN_SETS)
    query.properties.core.properties.limits.maxFramebufferWidth = 2'048;
    CHECK(contains(refusal(query), "maxImageDimension1D and maxFramebufferWidth (Limits::maxTextureDimension1D) is 2048, below its floor of 4096"));
#else
    query.properties.core.properties.limits.maxFramebufferWidth = 8'192;
    CHECK(contains(refusal(query), "maxImageDimension1D and maxFramebufferWidth (Limits::maxTextureDimension1D) is 8192, below its floor of 16384"));
#endif
}

TEST_CASE("each Vulkan texture extent row takes the least of its image and framebuffer limits", "[vulkan]")
{
    constexpr std::string_view extent1D = "maxImageDimension1D and maxFramebufferWidth (Limits::maxTextureDimension1D)";
    constexpr std::string_view extent2D = "maxImageDimension2D, maxFramebufferWidth and maxFramebufferHeight (Limits::maxTextureDimension2D)";
    constexpr std::string_view extent3D = "maxImageDimension3D, maxFramebufferWidth and maxFramebufferHeight (Limits::maxTextureDimension3D)";
    constexpr std::string_view extentCube = "maxImageDimensionCube, maxFramebufferWidth and maxFramebufferHeight (Limits::maxTextureDimensionCube)";
    struct Operand
    {
        std::string_view name;
        uint32_t VkPhysicalDeviceLimits::* member;
        uint32_t value;
    };
    const Operand operands[] = {
        { extent1D, &VkPhysicalDeviceLimits::maxImageDimension1D, 20'000 },     { extent1D, &VkPhysicalDeviceLimits::maxFramebufferWidth, 24'000 },
        { extent2D, &VkPhysicalDeviceLimits::maxImageDimension2D, 20'000 },     { extent2D, &VkPhysicalDeviceLimits::maxFramebufferWidth, 24'000 },
        { extent2D, &VkPhysicalDeviceLimits::maxFramebufferHeight, 28'000 },    { extent3D, &VkPhysicalDeviceLimits::maxImageDimension3D, 3'000 },
        { extent3D, &VkPhysicalDeviceLimits::maxFramebufferWidth, 20'000 },     { extent3D, &VkPhysicalDeviceLimits::maxFramebufferHeight, 24'000 },
        { extentCube, &VkPhysicalDeviceLimits::maxImageDimensionCube, 20'000 }, { extentCube, &VkPhysicalDeviceLimits::maxFramebufferWidth, 24'000 },
        { extentCube, &VkPhysicalDeviceLimits::maxFramebufferHeight, 28'000 },
    };
    const std::span<const FloorLimit> limits = floorLimits();
    for (const auto& [name, member, value] : operands)
    {
        INFO(name << " with an operand lowered to " << value);
        const auto limit = std::ranges::find(limits, name, &FloorLimit::name);
        REQUIRE(limit != limits.end());
        FloorQuery query = passingQuery();
        VkPhysicalDeviceLimits& native = query.properties.core.properties.limits;
        raiseTextureExtentLimits(native);
        native.*member = value;
        CHECK(limit->get(query) == value);
        // Every operand stays at or above its floor, so a row with the wrong bound direction refuses here.
        CHECK(checkFloor("Test GPU", query).has_value());
    }
}

TEST_CASE("Vulkan reports the least of the image and framebuffer extents as each texture extent", "[vulkan]")
{
    DeviceImpl impl(DeviceDesc{});
    impl.floor.properties.v13.maxBufferSize = uint64_t{ 1 } << 29;
#if defined(ROJORHI_VULKAN_SETS)
    impl.floor.properties.v11.maxMemoryAllocationSize = uint64_t{ 1 } << 30;
#endif
    VkPhysicalDeviceLimits& native = impl.floor.properties.core.properties.limits;
    raiseTextureExtentLimits(native);
    uint32_t expected1D = kLargeTextureExtent;
    uint32_t expected2D = kLargeTextureExtent;
    uint32_t expected3D = kLargeTextureExtent;
    uint32_t expectedCube = kLargeTextureExtent;

    SECTION("the 1D image dimension is smallest")
    {
        native.maxImageDimension1D = 20'000;
        expected1D = native.maxImageDimension1D;
    }
    SECTION("the 2D image dimension is smallest")
    {
        native.maxImageDimension2D = 21'000;
        expected2D = native.maxImageDimension2D;
    }
    SECTION("the cube image dimension is smallest")
    {
        native.maxImageDimensionCube = 22'000;
        expectedCube = native.maxImageDimensionCube;
    }
    SECTION("the 3D image dimension is smallest")
    {
        native.maxImageDimension3D = 3'000;
        expected3D = native.maxImageDimension3D;
    }
    SECTION("the framebuffer width is smallest")
    {
        native.maxFramebufferWidth = 24'000;
        expected1D = native.maxFramebufferWidth;
        expected2D = native.maxFramebufferWidth;
        expected3D = native.maxFramebufferWidth;
        expectedCube = native.maxFramebufferWidth;
    }
    SECTION("the framebuffer height is smallest")
    {
        native.maxFramebufferHeight = 26'000;
        expected2D = native.maxFramebufferHeight;
        expected3D = native.maxFramebufferHeight;
        expectedCube = native.maxFramebufferHeight;
    }

    // With no reported attachment formats, reporting capabilities makes no native queries.
    REQUIRE(reportCapabilities(impl).has_value());
    const Limits& limits = impl.core.capabilities().limits;
    CHECK(limits.maxTextureDimension1D == expected1D);
    CHECK(limits.maxTextureDimension2D == expected2D);
    CHECK(limits.maxTextureDimension3D == expected3D);
    CHECK(limits.maxTextureDimensionCube == expectedCube);
}

#if defined(ROJORHI_VULKAN_SETS)
TEST_CASE("a sets build reports one indirect draw on a device without multiDrawIndirect", "[vulkan]")
{
    for (const bool multiDraw : { false, true })
    {
        CAPTURE(multiDraw);
        DeviceImpl impl(DeviceDesc{});
        impl.floor.features.core.features.multiDrawIndirect = multiDraw ? VK_TRUE : VK_FALSE;
        impl.floor.properties.core.properties.limits.maxDrawIndirectCount = 65'535;
        REQUIRE(reportCapabilities(impl).has_value());
        CHECK(impl.core.capabilities().limits.maxDrawIndirectCount == (multiDraw ? 65'535u : 1u));
    }
}

TEST_CASE("a sets build reports as maxBufferSize the smaller of the buffer and memory allocation sizes, aligned down", "[vulkan]")
{
    constexpr uint64_t oneGiB = uint64_t{ 1 } << 30;
    constexpr uint64_t alignment = 4'096;
    struct Sizes
    {
        uint64_t buffer;
        uint64_t allocation;
        uint64_t expected;
    };
    constexpr Sizes cases[] = {
        { 4 * oneGiB, oneGiB, oneGiB },
        { oneGiB, 4 * oneGiB, oneGiB },
        { 4 * oneGiB, oneGiB + 100, oneGiB },
        { 4 * oneGiB, oneGiB - 1, oneGiB - alignment },
        { oneGiB - 1, 4 * oneGiB, oneGiB - alignment },
    };
    for (const auto& [buffer, allocation, expected] : cases)
    {
        CAPTURE(buffer, allocation);
        DeviceImpl impl(DeviceDesc{});
        impl.bufferAlignment = alignment;
        impl.floor.properties.v13.maxBufferSize = buffer;
        impl.floor.properties.v11.maxMemoryAllocationSize = allocation;
        REQUIRE(reportCapabilities(impl).has_value());
        const Limits& limits = impl.core.capabilities().limits;
        CHECK(limits.maxBufferSize == expected);
        CHECK(limits.maxAddrOffset == expected - 1);
    }
}
#endif

TEST_CASE("the heaps' slots are the size less the reserved range over the descriptor's stride", "[vulkan]")
{
    // The RTX 3080 Ti on driver 621.14.
    VkPhysicalDeviceDescriptorHeapPropertiesEXT heap{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_PROPERTIES_EXT };
    heap.maxResourceHeapSize = 32ull << 20;
    heap.minResourceHeapReservedRange = 96'768;
    heap.imageDescriptorSize = 32;
    heap.imageDescriptorAlignment = 32;
    heap.maxSamplerHeapSize = 128ull << 10;
    heap.minSamplerHeapReservedRange = 512;
    heap.samplerDescriptorSize = 32;
    heap.samplerDescriptorAlignment = 32;
    const HeapSlots slots = heapSlots(heap);
    CHECK(slots.views == 1'045'552);
    CHECK(slots.samplers == 4'080);

    // A size and its alignment are each a power of two, the alignment at most the size
    // (VkPhysicalDeviceDescriptorHeapPropertiesEXT), so the stride is the size: 64 bytes at an alignment of 32 take 64.
    heap.imageDescriptorSize = 64;
    CHECK(heapSlots(heap).views == 522'776);
}

TEST_CASE("the heaps' slots are at most 1,048,576 views and 4,096 samplers", "[vulkan]")
{
    VkPhysicalDeviceDescriptorHeapPropertiesEXT heap{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_PROPERTIES_EXT };
    heap.maxResourceHeapSize = 2ull << 30;
    heap.minResourceHeapReservedRange = 96'768;
    heap.imageDescriptorSize = 64;
    heap.imageDescriptorAlignment = 64;
    heap.maxSamplerHeapSize = 2ull << 30;
    heap.minSamplerHeapReservedRange = 512;
    heap.samplerDescriptorSize = 32;
    heap.samplerDescriptorAlignment = 32;
    HeapSlots slots = heapSlots(heap);
    CHECK(slots.views == 1'048'576);
    CHECK(slots.samplers == 4'096);

    // Heaps with room for one descriptor less than each cap are not cut further.
    heap.maxResourceHeapSize = uint64_t{ 1'048'575 } * 64 + 96'768;
    heap.maxSamplerHeapSize = uint64_t{ 4'095 } * 32 + 512;
    slots = heapSlots(heap);
    CHECK(slots.views == 1'048'575);
    CHECK(slots.samplers == 4'095);
}

#if !defined(ROJORHI_VULKAN_SETS)
TEST_CASE("a device whose heaps hold more reports 1,048,576 views and 4,096 samplers", "[vulkan]")
{
    DeviceImpl impl(DeviceDesc{});
    impl.floor.properties.v13.maxBufferSize = 4ull << 30;
    VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap = impl.floor.properties.descriptorHeap;
    heap.maxResourceHeapSize = 2ull << 30;
    heap.imageDescriptorSize = 32;
    heap.imageDescriptorAlignment = 32;
    heap.maxSamplerHeapSize = 2ull << 30;
    heap.samplerDescriptorSize = 16;
    heap.samplerDescriptorAlignment = 16;
    // With no reported attachment formats, reporting capabilities makes no native queries.
    REQUIRE(reportCapabilities(impl).has_value());
    const Capabilities& capabilities = impl.core.capabilities();
    CHECK(capabilities.maxViews == 1'048'576);
    CHECK(capabilities.maxSamplers == 4'096);
    CHECK(capabilities.limits.maxViews == 1'048'576);
    CHECK(capabilities.limits.maxSamplers == 4'096);
}
#endif

#if defined(ROJORHI_VULKAN_SETS)
TEST_CASE("the global set's slots are the least of the update-after-bind limits, within the set's own sizes", "[vulkan]")
{
    PropertyChain properties;
    VkPhysicalDeviceVulkan12Properties& v12 = properties.v12;
    v12.maxPerStageDescriptorUpdateAfterBindSampledImages = UINT32_MAX;
    v12.maxPerStageDescriptorUpdateAfterBindStorageImages = UINT32_MAX;
    v12.maxDescriptorSetUpdateAfterBindSampledImages = UINT32_MAX;
    v12.maxDescriptorSetUpdateAfterBindStorageImages = UINT32_MAX;
    v12.maxPerStageDescriptorUpdateAfterBindSamplers = UINT32_MAX;
    v12.maxDescriptorSetUpdateAfterBindSamplers = UINT32_MAX;
    v12.maxPerStageUpdateAfterBindResources = UINT32_MAX;
    v12.maxUpdateAfterBindDescriptorsInAllPools = UINT32_MAX;
    properties.core.properties.limits.maxSamplerAllocationCount = 4'000;
    CHECK(setSlots(properties).views == 1u << 20);
    CHECK(setSlots(properties).samplers == 3'984); // 16 of the device's allocations are no slots

    // A stage's resources count the 8 color attachments too, and a view slot is two of the rest.
    v12.maxPerStageUpdateAfterBindResources = 1'000'008;
    CHECK(setSlots(properties).views == 500'000);
    // The pool holds the samplers as well.
    v12.maxUpdateAfterBindDescriptorsInAllPools = 603'984;
    CHECK(setSlots(properties).views == 300'000);
}

TEST_CASE("a sets build enables no forbidden extension and chains no forbidden structure", "[vulkan]")
{
    const auto named = [](const char* name) {
        VkExtensionProperties properties = {};
        std::ranges::copy(std::string_view(name), properties.extensionName);
        return properties;
    };
    const std::array forbidden{ VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME,
                                VK_KHR_SHADER_UNTYPED_POINTERS_EXTENSION_NAME,
                                VK_KHR_DEVICE_ADDRESS_COMMANDS_EXTENSION_NAME,
                                VK_KHR_MAINTENANCE_5_EXTENSION_NAME,
                                VK_KHR_MAINTENANCE_6_EXTENSION_NAME };
    // A device that advertises every extension the backend knows, the forbidden ones among them.
    std::vector<VkExtensionProperties> advertised;
    for (const char* name : forbidden)
    {
        advertised.push_back(named(name));
    }
    for (const char* name : { VK_EXT_MESH_SHADER_EXTENSION_NAME,
                              VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
                              VK_KHR_RAY_QUERY_EXTENSION_NAME,
                              VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME,
                              VK_EXT_MEMORY_BUDGET_EXTENSION_NAME,
                              VK_EXT_DEPTH_RANGE_UNRESTRICTED_EXTENSION_NAME,
                              VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME,
                              VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME })
    {
        advertised.push_back(named(name));
    }
    const ExtensionSet all = extensionSet(advertised);
    const std::vector<const char*> enabled = enabledExtensions(all);
    CHECK(enabled.size() == 4); // calibrated timestamps, unified image layouts, the memory budget and the unrestricted depth range
    for (const char* extension : enabled)
    {
        CAPTURE(extension);
        CHECK(std::ranges::none_of(forbidden, [extension](const char* name) { return std::string_view(extension) == name; }));
    }

    const auto chained = [](const void* next) {
        std::vector<VkStructureType> types;
        for (auto* item = static_cast<const VkBaseInStructure*>(next); item != nullptr; item = item->pNext)
        {
            types.push_back(item->sType);
        }
        return types;
    };
    FeatureChain features;
    features.link(all);
    CHECK(
        chained(features.core.pNext) == std::vector{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
                                                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR }
    );
    features.unlink();
    PropertyChain properties;
    properties.link(all);
    CHECK(
        chained(properties.core.pNext) == std::vector{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES,
                                                       VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES,
                                                       VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES }
    );
    properties.unlink();

    // No row of the floor sets a feature of those, or one a `sets` build keeps off.
    FeatureChain every;
    for (const FloorFeature& feature : floorFeatures())
    {
        feature.set(every, VK_TRUE);
    }
    CHECK(every.v14.maintenance5 == VK_FALSE);
    CHECK(every.v14.maintenance6 == VK_FALSE);
    CHECK(every.descriptorHeap.descriptorHeap == VK_FALSE);
    CHECK(every.untypedPointers.shaderUntypedPointers == VK_FALSE);
    CHECK(every.addressCommands.deviceAddressCommands == VK_FALSE);
    CHECK(every.meshShader.meshShader == VK_FALSE);
    CHECK(every.meshShader.taskShader == VK_FALSE);
    CHECK(every.core.features.depthBounds == VK_FALSE);
    CHECK(every.v12.shaderBufferInt64Atomics == VK_FALSE);
    CHECK(every.v12.shaderSharedInt64Atomics == VK_FALSE);
}

TEST_CASE("a sets build loads no command of the forbidden extensions or of Vulkan 1.4", "[vulkan]")
{
    std::vector<std::string_view> loaded;
#define ROJORHI_TEST_NAME(name) loaded.emplace_back(#name);
    ROJORHI_VULKAN_INSTANCE_FUNCTIONS(ROJORHI_TEST_NAME);
    ROJORHI_VULKAN_DEVICE_FUNCTIONS(ROJORHI_TEST_NAME);
    ROJORHI_VULKAN_BLOCK_FUNCTIONS(ROJORHI_TEST_NAME);
    ROJORHI_VULKAN_SWAPCHAIN_FUNCTIONS(ROJORHI_TEST_NAME);
    ROJORHI_VULKAN_PRESENT_WAIT2_FUNCTIONS(ROJORHI_TEST_NAME);
    ROJORHI_VULKAN_PRESENT_FENCE_FUNCTIONS(ROJORHI_TEST_NAME);
#undef ROJORHI_TEST_NAME
    constexpr std::string_view kForbidden[]{ "vkCmdPushDataEXT",
                                             "vkCmdBindResourceHeapEXT",
                                             "vkCmdBindSamplerHeapEXT",
                                             "vkWriteResourceDescriptorsEXT",
                                             "vkWriteSamplerDescriptorsEXT",
                                             "vkCmdCopyMemoryKHR",
                                             "vkCmdCopyMemoryToImageKHR",
                                             "vkCmdCopyImageToMemoryKHR",
                                             "vkCmdFillMemoryKHR",
                                             "vkCmdBindIndexBuffer3KHR",
                                             "vkCmdDrawIndirect2KHR",
                                             "vkCmdDrawIndirectCount2KHR",
                                             "vkCmdDrawIndexedIndirect2KHR",
                                             "vkCmdDrawIndexedIndirectCount2KHR",
                                             "vkCmdDispatchIndirect2KHR",
                                             "vkCmdDrawMeshTasksEXT",
                                             "vkCmdBindIndexBuffer2",
                                             "vkCmdBindDescriptorSets2",
                                             "vkCmdPushConstants2",
                                             "vkCmdPushDescriptorSet",
                                             "vkMapMemory2",
                                             "vkGetRenderingAreaGranularity",
                                             "vkGetImageSubresourceLayout2",
                                             "vkGetDeviceImageSubresourceLayout" };
    for (const std::string_view name : kForbidden)
    {
        CAPTURE(name);
        CHECK(std::ranges::find(loaded, name) == loaded.end());
    }
}
#endif

TEST_CASE("formatGuarantees matches every Yes cell of chapter 15's guaranteed-capabilities table", "[vulkan]")
{
    const std::span<const FormatGuarantee> guarantees = formatGuarantees();
    CHECK(guarantees.size() == test::kFloor.size());
    for (const test::FloorRow& expected : test::kFloor)
    {
        const auto found = std::ranges::find(guarantees, expected.format, &FormatGuarantee::format);
        CAPTURE(static_cast<uint32_t>(expected.format));
        REQUIRE(found != guarantees.end());
        INFO(found->name);
        CHECK(found->sampled == (expected.sampled == test::Cell::Yes));
        CHECK(found->filterLinear == (expected.filterLinear == test::Cell::Yes));
        CHECK(found->storageRead == (expected.storageRead == test::Cell::Yes));
        CHECK(found->storageWrite == (expected.storageWrite == test::Cell::Yes));
        CHECK(found->colorAttachment == (expected.color == test::Cell::Yes));
        CHECK(found->blend == (expected.blend == test::Cell::Yes));
        CHECK(found->depthAttachment == (expected.depth == test::Cell::Yes));
    }
}

#if defined(ROJORHI_VULKAN_SETS)
TEST_CASE("a sets build's floor requires nothing of BC or the 16-bit unorms", "[vulkan]")
{
    FloorQuery query = passingQuery();
    for (const Format format : { Format::R16Unorm,
                                 Format::RG16Unorm,
                                 Format::RGBA16Unorm,
                                 Format::BC1Unorm,
                                 Format::BC1Unorm_sRGB,
                                 Format::BC3Unorm,
                                 Format::BC3Unorm_sRGB,
                                 Format::BC4Unorm,
                                 Format::BC5Unorm,
                                 Format::BC6HUfloat,
                                 Format::BC6HFloat,
                                 Format::BC7Unorm,
                                 Format::BC7Unorm_sRGB })
    {
        query.formatFeatures[static_cast<size_t>(format)] = 0;
    }
    CHECK(checkFloor("Test GPU", query).has_value());
}

// Vulkan 1.3 requires neither depth attachment, nor sampling of D32FloatS8: the floor requires them by design.
TEST_CASE("a sets build's floor requires D32Float and D32FloatS8 sampled and as depth attachments", "[vulkan]")
{
    const std::pair<Format, std::string_view> formats[] = {
        { Format::D32Float, "D32Float (VK_FORMAT_D32_SFLOAT)" },
        { Format::D32FloatS8, "D32FloatS8 (VK_FORMAT_D32_SFLOAT_S8_UINT)" },
    };
    const std::pair<VkFormatFeatureFlags2, std::string_view> cells[] = {
        { VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT, "sampling" },
        { VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT, "a depth attachment" },
    };
    for (const auto& [format, name] : formats)
    {
        for (const auto& [bit, cell] : cells)
        {
            CAPTURE(name, cell);
            FloorQuery query = passingQuery();
            query.formatFeatures[static_cast<size_t>(format)] &= ~bit;
            CHECK(contains(refusal(query), std::format("{} lacks {}, a guaranteed cell of chapter 15", name, cell)));
        }
    }
}
#endif

TEST_CASE("the Vulkan floor names each guaranteed format cell the device lacks", "[vulkan]")
{
    struct Kind
    {
        bool FormatGuarantee::* cell;
        VkFormatFeatureFlags2 bit; // The one native bit the cell needs that no earlier cell does.
        std::string_view name;
    };
    const Kind kinds[] = {
        { &FormatGuarantee::sampled, VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT, "sampling" },
        { &FormatGuarantee::filterLinear, VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT, "a linear filter" },
        { &FormatGuarantee::storageRead, VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT, "storage reads without a format" },
        { &FormatGuarantee::storageWrite, VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT, "storage writes without a format" },
        { &FormatGuarantee::colorAttachment, VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT, "a color attachment" },
        { &FormatGuarantee::blend, VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BLEND_BIT, "blending" },
        { &FormatGuarantee::depthAttachment, VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT, "a depth attachment" },
    };
    std::vector<size_t> perKind(std::size(kinds));
    for (const FormatGuarantee& row : formatGuarantees())
    {
#if defined(ROJORHI_VULKAN_SETS)
        if (row.name.starts_with("BC"))
        {
            continue; // Not guaranteed: the floor accepts a device that lacks the cell.
        }
#endif
        for (size_t k = 0; k < std::size(kinds); ++k)
        {
            if (!(row.*kinds[k].cell))
            {
                continue;
            }
            ++perKind[k];
            INFO(row.name << " lacking " << kinds[k].name);
            FloorQuery query = passingQuery();
            query.formatFeatures[static_cast<size_t>(row.format)] &= ~kinds[k].bit;
            CHECK(contains(refusal(query), std::format("{} ({}) lacks {}, a guaranteed cell of chapter 15", row.name, row.nativeName, kinds[k].name)));
        }
    }
    for (size_t k = 0; k < std::size(kinds); ++k)
    {
        INFO(kinds[k].name);
        CHECK(perKind[k] > 0);
    }

    // A "reported" cell is not required: R32Float's color attachment and RGB9E5Float's color attachment and storage write
    // are all reported.
    FloorQuery reported = passingQuery();
    reported.formatFeatures[static_cast<size_t>(Format::R32Float)] &= ~VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT;
    reported.formatFeatures[static_cast<size_t>(Format::RGB9E5Float)] &=
        ~(VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT);
    CHECK(checkFloor("Test GPU", reported).has_value());
}

TEST_CASE("a Vulkan storage image counts for reads and writes only without a declared format", "[vulkan]")
{
    const FormatCapabilities typed = nativeFormatCapabilities(VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT);
    CHECK_FALSE(typed.storageRead);
    CHECK_FALSE(typed.storageWrite);
    const FormatCapabilities untyped = nativeFormatCapabilities(
        VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT | VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT
    );
    CHECK(untyped.storageRead);
    CHECK(untyped.storageWrite);
}

TEST_CASE("every Format but Undefined has a Vulkan format", "[vulkan]")
{
    CHECK(nativeFormat(Format::Undefined) == VK_FORMAT_UNDEFINED);
    for (const FormatGuarantee& row : formatGuarantees())
    {
        INFO(row.name);
        CHECK(nativeFormat(row.format) == row.native);
        CHECK(row.native != VK_FORMAT_UNDEFINED);
    }
}

TEST_CASE("the device chosen is the first discrete GPU that meets the floor, else the first of any type", "[vulkan]")
{
    const Error below{ ErrorCategory::Unsupported, "the Vulkan floor is not met on A: VK_EXT_descriptor_heap" };
    using Candidates = std::vector<DeviceCandidate>;

    const Candidates discreteSecond = { { "A", VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, {} }, { "B", VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, {} } };
    CHECK(chooseDevice(discreteSecond) == size_t{ 1 });

    const Candidates twoDiscrete = { { "A", VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, {} },
                                     { "B", VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, {} },
                                     { "C", VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, {} } };
    CHECK(chooseDevice(twoDiscrete) == size_t{ 1 });

    const Candidates discreteBelow = { { "A", VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, std::unexpected(below) },
                                       { "B", VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, {} } };
    CHECK(chooseDevice(discreteBelow) == size_t{ 1 });

    const Candidates noDiscrete = { { "A", VK_PHYSICAL_DEVICE_TYPE_CPU, {} }, { "B", VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, {} } };
    CHECK(chooseDevice(noDiscrete) == size_t{ 0 });

    const Error other{ ErrorCategory::Unsupported, "the Vulkan floor is not met on B: Vulkan 1.4" };
    const Candidates noneMeet = { { "A", VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, std::unexpected(below) },
                                  { "B", VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, std::unexpected(other) } };
    const Result<size_t> refused = chooseDevice(noneMeet);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message == below.message);

    const Result<size_t> empty = chooseDevice({});
    REQUIRE_FALSE(empty.has_value());
    CHECK(empty.error().category == ErrorCategory::Unsupported);
}

TEST_CASE("a Vulkan device the heap check refuses gives way to the next one picked, and any other failure ends", "[vulkan]")
{
    constexpr auto kDiscrete = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    constexpr auto kIntegrated = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    const auto refusal = [](const char* message, ErrorCategory category = ErrorCategory::Unsupported) {
        return Result<void>(std::unexpected(Error{ category, message }));
    };
    struct Run
    {
        Result<size_t> opened;
        std::vector<size_t> attempts;
    };
    // Each candidate's attempt gives its answer; `heapCheck` says whether a failure is the heap check's.
    const auto run = [](std::vector<DeviceCandidate> candidates, const std::vector<Result<void>>& answers, bool heapCheck = true) {
        std::vector<size_t> attempts;
        Result<size_t> opened = openFirstDevice(candidates, [&](size_t index, bool& passOver) {
            attempts.push_back(index);
            passOver = heapCheck && !answers[index].has_value();
            return answers[index];
        });
        return Run{ std::move(opened), std::move(attempts) };
    };

    const Run second = run({ { "A", kDiscrete, {} }, { "B", kDiscrete, {} } }, { refusal("A"), {} });
    CHECK(second.opened == size_t{ 1 });
    CHECK(second.attempts == std::vector<size_t>{ 0, 1 });

    const Run integrated = run({ { "A", kIntegrated, {} }, { "B", kDiscrete, {} } }, { {}, refusal("B") });
    CHECK(integrated.opened == size_t{ 0 });
    CHECK(integrated.attempts == std::vector<size_t>{ 1, 0 });

    // The first candidate's error, although the second was refused first.
    const Run none = run({ { "A", kIntegrated, {} }, { "B", kDiscrete, {} } }, { refusal("A"), refusal("B") });
    REQUIRE_FALSE(none.opened.has_value());
    CHECK(none.opened.error().message == "A");
    CHECK(none.attempts == std::vector<size_t>{ 1, 0 });

    const Run lost = run({ { "A", kDiscrete, {} }, { "B", kDiscrete, {} } }, { refusal("lost", ErrorCategory::DriverFailure), {} });
    REQUIRE_FALSE(lost.opened.has_value());
    CHECK(lost.opened.error().category == ErrorCategory::DriverFailure);
    CHECK(lost.attempts == std::vector<size_t>{ 0 });

    // `vkCreateDevice` and a missing entry can be `Unsupported` too.
    const Run missing = run({ { "A", kDiscrete, {} }, { "B", kDiscrete, {} } }, { refusal("missing"), {} }, false);
    REQUIRE_FALSE(missing.opened.has_value());
    CHECK(missing.opened.error().message == "missing");
    CHECK(missing.attempts == std::vector<size_t>{ 0 });
}

TEST_CASE("every queue is in the graphics family, with its own index in the order graphics, compute, copy, upload while there is one", "[vulkan]")
{
    constexpr VkQueueFlags all = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
    const auto indices = [](const QueueChoice& choice) {
        return std::array{ choice.slots[static_cast<size_t>(QueueType::Graphics)].index,
                           choice.slots[static_cast<size_t>(QueueType::Compute)].index,
                           choice.slots[static_cast<size_t>(QueueType::Copy)].index,
                           choice.upload.index };
    };
    const auto inFamily = [](const QueueChoice& choice, uint32_t family) {
        return std::ranges::all_of(choice.slots, [&](const QueueSlot& slot) { return slot.family == family; }) && choice.upload.family == family;
    };

    // The RTX 3080 Ti's families, as gpuinfo 53724 lists the RTX 3070's: graphics and compute, transfer alone, compute and
    // transfer. The compute-only and transfer-only families go unused.
    const std::vector<VkQueueFamilyProperties> nvidia = { family(all, 16),
                                                          family(VK_QUEUE_TRANSFER_BIT, 2),
                                                          family(VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT, 8) };
    const Result<QueueChoice> split = chooseQueues(nvidia);
    REQUIRE(split.has_value());
    CHECK(inFamily(*split, 0));
    CHECK(indices(*split) == std::array<uint32_t, 4>{ 0, 1, 2, 3 });
    CHECK(split->count(0) == 4);
    CHECK(split->count(1) == 0);
    CHECK(split->count(2) == 0);

    // A graphics family after another, as on no surveyed device, still takes every queue.
    const Result<QueueChoice> later = chooseQueues(std::vector{ family(VK_QUEUE_TRANSFER_BIT, 2), family(all, 4) });
    REQUIRE(later.has_value());
    CHECK(inFamily(*later, 1));
    CHECK(indices(*later) == std::array<uint32_t, 4>{ 0, 1, 2, 3 });

    // Past its queues, a queue shares the graphics queue: Intel's Windows driver (gpuinfo 53443) and RADV (gpuinfo 53745)
    // have one, as Mesa's ANV (gpuinfo 53528) does in its only family.
    const Result<QueueChoice> one = chooseQueues(std::vector{ family(all, 1), family(VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT, 4) });
    REQUIRE(one.has_value());
    CHECK(inFamily(*one, 0));
    CHECK(indices(*one) == std::array<uint32_t, 4>{ 0, 0, 0, 0 });
    CHECK(one->count(0) == 1);

    const Result<QueueChoice> two = chooseQueues(std::vector{ family(all, 2) });
    REQUIRE(two.has_value());
    CHECK(indices(*two) == std::array<uint32_t, 4>{ 0, 1, 0, 0 });
    CHECK(two->count(0) == 2);

    const Result<QueueChoice> three = chooseQueues(std::vector{ family(all, 3) });
    REQUIRE(three.has_value());
    CHECK(indices(*three) == std::array<uint32_t, 4>{ 0, 1, 2, 0 });
    CHECK(three->count(0) == 3);

    const Result<QueueChoice> four = chooseQueues(std::vector{ family(all, 4) });
    REQUIRE(four.has_value());
    CHECK(indices(*four) == std::array<uint32_t, 4>{ 0, 1, 2, 3 });
    CHECK(four->count(0) == 4);

    // ForceSharedQueues: the RTX 3080 Ti's families, every queue on the graphics queue.
    const Result<QueueChoice> shared = chooseQueues(nvidia, true);
    REQUIRE(shared.has_value());
    CHECK(inFamily(*shared, 0));
    CHECK(indices(*shared) == std::array<uint32_t, 4>{ 0, 0, 0, 0 });
    CHECK(shared->count(0) == 1);

    const Result<QueueChoice> none = chooseQueues(std::vector{ family(VK_QUEUE_TRANSFER_BIT, 1) });
    REQUIRE_FALSE(none.has_value());
    CHECK(none.error().category == ErrorCategory::Unsupported);
}

#if !defined(ROJORHI_VULKAN_SETS)
TEST_CASE("the optional extensions are enabled where the device has them and never required", "[vulkan]")
{
    const auto named = [](const char* name) {
        VkExtensionProperties properties = {};
        std::ranges::copy(std::string_view(name), properties.extensionName);
        return properties;
    };
    const std::vector<VkExtensionProperties> floor = { named(VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME),
                                                       named(VK_KHR_SHADER_UNTYPED_POINTERS_EXTENSION_NAME),
                                                       named(VK_KHR_DEVICE_ADDRESS_COMMANDS_EXTENSION_NAME),
                                                       named(VK_EXT_MESH_SHADER_EXTENSION_NAME),
                                                       named(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) };
    const ExtensionSet without = extensionSet(floor);
    CHECK_FALSE(without.memoryBudget);
    CHECK(enabledExtensions(without).size() == 5);

    std::vector<VkExtensionProperties> more = floor;
    more.push_back(named(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME));
    more.push_back(named(VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME));
    const ExtensionSet with = extensionSet(more);
    CHECK(with.memoryBudget);
    const std::vector<const char*> enabled = enabledExtensions(with);
    REQUIRE(enabled.size() == 7);
    CHECK(std::string_view(enabled[4]) == VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    CHECK(std::string_view(enabled[5]) == VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);
    CHECK(std::string_view(enabled[6]) == VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);

    // Calibrated timestamps, which the floor requires: the KHR spelling where both are present, else the EXT one.
    std::vector<VkExtensionProperties> calibrated(floor.begin(), floor.end() - 1);
    calibrated.push_back(named(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME));
    const std::vector<const char*> ext = enabledExtensions(extensionSet(calibrated));
    REQUIRE(ext.size() == 5);
    CHECK(std::string_view(ext[4]) == VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    calibrated.push_back(named(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME));
    const std::vector<const char*> khr = enabledExtensions(extensionSet(calibrated));
    REQUIRE(khr.size() == 5);
    CHECK(std::string_view(khr[4]) == VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
}
#endif

TEST_CASE("VK_KHR_unified_image_layouts is enabled and chained only when listed, keeping the feature as reported", "[vulkan]")
{
    const auto named = [](const char* name) {
        VkExtensionProperties properties = {};
        std::ranges::copy(std::string_view(name), properties.extensionName);
        return properties;
    };
    const auto hasExtension = [](const std::vector<const char*>& enabled) {
        return std::ranges::any_of(enabled, [](const char* name) { return std::string_view(name) == VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME; });
    };
    const auto hasFeatureStruct = [](const ExtensionSet& extensions) {
        FeatureChain features;
        features.link(extensions);
        bool found = false;
        for (auto* item = static_cast<const VkBaseInStructure*>(features.core.pNext); item != nullptr; item = item->pNext)
        {
            found |= item->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR;
        }
        features.unlink();
        return found;
    };
    const auto featureRow = std::ranges::find(floorFeatures(), "VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR::unifiedImageLayouts", &FloorFeature::name);
    REQUIRE(featureRow != floorFeatures().end());
    CHECK(featureRow->need == FeatureNeed::Optional);

    const ExtensionSet advertised = extensionSet(std::array{ named(VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME) });
    CHECK(advertised.unifiedImageLayouts);

    // Listed and feature reported true.
    {
        FloorQuery query = passingQuery();
        query.extensions.unifiedImageLayouts = true;
        featureRow->set(query.features, VK_TRUE);
        CHECK(checkFloor("Test GPU", query).has_value());
        CHECK(hasExtension(enabledExtensions(query.extensions)));
        CHECK(hasFeatureStruct(query.extensions));
        CHECK(featureRow->get(query.features) == VK_TRUE);
    }
    // Listed, feature reported false: the device meets the floor and the feature stays false.
    {
        FloorQuery query = passingQuery();
        query.extensions.unifiedImageLayouts = true;
        featureRow->set(query.features, VK_FALSE);
        CHECK(checkFloor("Test GPU", query).has_value());
        CHECK(hasExtension(enabledExtensions(query.extensions)));
        CHECK(hasFeatureStruct(query.extensions));
        CHECK(featureRow->get(query.features) == VK_FALSE);
    }
    // Absent: neither the extension nor its feature structure is enabled or chained.
    {
        FloorQuery query = passingQuery();
        query.extensions.unifiedImageLayouts = false;
        featureRow->set(query.features, VK_FALSE);
        CHECK(checkFloor("Test GPU", query).has_value());
        CHECK_FALSE(hasExtension(enabledExtensions(query.extensions)));
        CHECK_FALSE(hasFeatureStruct(query.extensions));
    }
}

#if defined(ROJORHI_VULKAN_SETS)
namespace {
    void setUpdateAfterBindLimits(VkPhysicalDeviceVulkan12Properties& v12, uint32_t value)
    {
        v12.maxPerStageDescriptorUpdateAfterBindSampledImages = value;
        v12.maxPerStageDescriptorUpdateAfterBindStorageImages = value;
        v12.maxDescriptorSetUpdateAfterBindSampledImages = value;
        v12.maxDescriptorSetUpdateAfterBindStorageImages = value;
        v12.maxPerStageDescriptorUpdateAfterBindSamplers = value;
        v12.maxDescriptorSetUpdateAfterBindSamplers = value;
        v12.maxPerStageUpdateAfterBindResources = value;
        v12.maxUpdateAfterBindDescriptorsInAllPools = value;
    }
} // namespace

TEST_CASE("a sets device that reports descriptorIndexing gets 4096 samplers and 247952 views at Vulkan's minimums", "[vulkan]")
{
    FloorQuery query = passingQuery();
    setUpdateAfterBindLimits(query.properties.v12, 500'000);
    query.properties.core.properties.limits.maxSamplerAllocationCount = UINT32_MAX;
    CHECK(setSlots(query.properties).samplers == 4'096);
    CHECK(setSlots(query.properties).views == 247'952);
    CHECK(checkFloor("Test GPU", query).has_value());
}

TEST_CASE("the RTX 3080 Ti's limits give a sets build 3984 samplers and 1048576 views", "[vulkan]")
{
    // Driver 621.14.
    PropertyChain properties;
    setUpdateAfterBindLimits(properties.v12, 1u << 20);
    properties.v12.maxPerStageUpdateAfterBindResources = UINT32_MAX;
    properties.v12.maxUpdateAfterBindDescriptorsInAllPools = UINT32_MAX;
    properties.core.properties.limits.maxSamplerAllocationCount = 4'000;
    CHECK(setSlots(properties).samplers == 3'984);
    CHECK(setSlots(properties).views == 1u << 20);
}

TEST_CASE("a refused set slot count names the limit that bounds it", "[vulkan]")
{
    struct Short
    {
        uint32_t VkPhysicalDeviceVulkan12Properties::* member;
        uint32_t value;
        std::string_view refusal;
    };
    const Short cases[] = {
        { &VkPhysicalDeviceVulkan12Properties::maxPerStageUpdateAfterBindResources,
          131'000,
          "view slots (Limits::maxViews) is 65496, below its floor of 65536; maxPerStageUpdateAfterBindResources is 131000 and bounds it" },
        { &VkPhysicalDeviceVulkan12Properties::maxDescriptorSetUpdateAfterBindStorageImages,
          65'535,
          "view slots (Limits::maxViews) is 65535, below its floor of 65536; maxDescriptorSetUpdateAfterBindStorageImages is 65535 and bounds it" },
        { &VkPhysicalDeviceVulkan12Properties::maxUpdateAfterBindDescriptorsInAllPools,
          132'000,
          "view slots (Limits::maxViews) is 65502, below its floor of 65536; maxUpdateAfterBindDescriptorsInAllPools is 132000 and bounds it" },
        { &VkPhysicalDeviceVulkan12Properties::maxPerStageDescriptorUpdateAfterBindSamplers,
          500,
          "sampler slots (Limits::maxSamplers) is 500, below its floor of 996; maxPerStageDescriptorUpdateAfterBindSamplers is 500 and bounds it" },
    };
    for (const auto& [member, value, expected] : cases)
    {
        INFO(expected);
        FloorQuery query = passingQuery();
        query.properties.v12.*member = value;
        CHECK(contains(refusal(query), expected));
    }

    // The samplers' own allocations, which the 16 spare come out of.
    FloorQuery query = passingQuery();
    query.properties.core.properties.limits.maxSamplerAllocationCount = 1'000;
    CHECK(contains(refusal(query), "sampler slots (Limits::maxSamplers) is 984, below its floor of 996; maxSamplerAllocationCount is 1000 and bounds it"));
}

TEST_CASE("setSlots takes 12 per-stage resources with local read only while 65536 views remain", "[vulkan][colorread]")
{
    PropertyChain properties;
    setUpdateAfterBindLimits(properties.v12, UINT32_MAX);
    properties.core.properties.limits.maxSamplerAllocationCount = 4'000;

    // When maxPerStageUpdateAfterBindResources bounds views, local read lowers maxViews by 2.
    properties.v12.maxPerStageUpdateAfterBindResources = 200'000;
    const HeapSlots without = setSlots(properties, false);
    CHECK(without.views == 99'996);
    CHECK_FALSE(without.colorAttachmentRead);
    const HeapSlots with = setSlots(properties, true);
    CHECK(with.views == 99'994);
    CHECK(with.colorAttachmentRead);

    // Exact room for 65,536 views after 12 resources (2 * 65,536 + 12 = 131,084).
    properties.v12.maxPerStageUpdateAfterBindResources = 131'084;
    const HeapSlots exact = setSlots(properties, true);
    CHECK(exact.views == 65'536);
    CHECK(exact.colorAttachmentRead);

    // Taking 12 leaves fewer than 65,536 views, so the count falls back to 8 and colorAttachmentRead is false.
    for (const uint32_t limit : { 131'080u, 131'083u })
    {
        CAPTURE(limit);
        properties.v12.maxPerStageUpdateAfterBindResources = limit;
        const HeapSlots fallback = setSlots(properties, true);
        CHECK(fallback.views == (limit - 8) / 2);
        CHECK_FALSE(fallback.colorAttachmentRead);
    }

    // A device accepted before is still accepted when local read is advertised without enough room for the extra 4.
    FloorQuery query = passingQuery();
    query.extensions.dynamicRenderingLocalRead = true;
    query.features.dynamicRenderingLocalRead.dynamicRenderingLocalRead = VK_TRUE;
    query.properties.v12.maxPerStageUpdateAfterBindResources = 131'080;
    CHECK(checkFloor("Test GPU", query).has_value());
    DeviceImpl impl(DeviceDesc{});
    impl.floor = query;
    impl.floor.formatFeatures = {};
    REQUIRE(reportCapabilities(impl).has_value());
    CHECK_FALSE(impl.core.capabilities().colorAttachmentRead);
    CHECK(impl.core.capabilities().maxViews == 65'536);

    impl.floor.properties.v12.maxPerStageUpdateAfterBindResources = 131'084;
    REQUIRE(reportCapabilities(impl).has_value());
    CHECK(impl.core.capabilities().colorAttachmentRead);
    CHECK(impl.core.capabilities().maxViews == 65'536);

    // Vulkan 1.3 descriptor-indexing minimums leave 247,952 views with local read enabled.
    setUpdateAfterBindLimits(properties.v12, 500'000);
    properties.core.properties.limits.maxSamplerAllocationCount = UINT32_MAX;
    const HeapSlots minimum = setSlots(properties, true);
    CHECK(minimum.views == 247'952);
    CHECK(minimum.colorAttachmentRead);
}

TEST_CASE("a sets build enables VK_KHR_dynamic_rendering_local_read and chains its feature when advertised", "[vulkan][colorread]")
{
    VkExtensionProperties ext{};
    std::ranges::copy(std::string_view(VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME), ext.extensionName);
    const ExtensionSet present = extensionSet(std::array{ ext });
    CHECK(present.dynamicRenderingLocalRead);
    const std::vector<const char*> enabled = enabledExtensions(present);
    REQUIRE(enabled.size() == 1);
    CHECK(std::string_view(enabled[0]) == VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME);

    FeatureChain features;
    features.link(present);
    std::vector<VkStructureType> chained;
    for (auto* item = static_cast<const VkBaseInStructure*>(features.core.pNext); item != nullptr; item = item->pNext)
    {
        chained.push_back(item->sType);
    }
    CHECK(
        chained == std::vector{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
                                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR }
    );
    features.unlink();
}
#else
TEST_CASE("heapSlots reserves 4096 color-read slots only when local read fits above the floor", "[vulkan][colorread]")
{
    VkPhysicalDeviceDescriptorHeapPropertiesEXT heap{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_PROPERTIES_EXT };
    heap.resourceHeapAlignment = 0x40;
    heap.maxResourceHeapSize = 32ull << 20;
    heap.minResourceHeapReservedRange = 96'768;
    heap.imageDescriptorSize = 32;
    heap.imageDescriptorAlignment = 32;
    heap.bufferDescriptorAlignment = 8;
    heap.samplerDescriptorSize = 32;
    heap.samplerDescriptorAlignment = 32;
    heap.maxSamplerHeapSize = 128ull << 10;
    heap.minSamplerHeapReservedRange = 512;
    heap.maxPushDataSize = 256;

    // RTX 3080 Ti: 1,045,552 total image slots split into 1,041,456 views and 4,096 color-read slots.
    const HeapSlots rtx = heapSlots(heap, true);
    CHECK(rtx.views == 1'041'456);
    CHECK(rtx.colorReads == kColorReadSlots);
    CHECK(rtx.colorAttachmentRead);
    const HeapLayout rtxLayout = resourceHeapLayout(heap, true);
    CHECK(rtxLayout.slots == 1'041'456);
    CHECK(rtxLayout.colorReadSlots == kColorReadSlots);
    CHECK(rtxLayout.colorReadOffset == uint64_t{ 1'041'456 } * 32);
    CHECK(rtxLayout.reservedOffset == uint64_t{ 1'045'552 } * 32);
    CHECK(rtxLayout.size == heap.maxResourceHeapSize);

    // Without local read, no range is reserved.
    const HeapSlots off = heapSlots(heap, false);
    CHECK(off.views == 1'045'552);
    CHECK(off.colorReads == 0);
    CHECK_FALSE(off.colorAttachmentRead);

    // Insufficient push data keeps colorAttachmentRead false without cutting maxViews.
    heap.maxPushDataSize = kPushColorReadEnd - 1;
    const HeapSlots shortPush = heapSlots(heap, true);
    CHECK(shortPush.views == 1'045'552);
    CHECK(shortPush.colorReads == 0);
    CHECK_FALSE(shortPush.colorAttachmentRead);
    heap.maxPushDataSize = 256;

    // A large heap caps views at 1,048,576 and still adds the 4,096 color-read slots beside them.
    heap.maxResourceHeapSize = 2ull << 30;
    heap.imageDescriptorSize = 64;
    heap.imageDescriptorAlignment = 64;
    const HeapSlots large = heapSlots(heap, true);
    CHECK(large.views == 1'048'576);
    CHECK(large.colorReads == kColorReadSlots);
    CHECK(large.colorAttachmentRead);
    const HeapLayout largeLayout = resourceHeapLayout(heap, true);
    CHECK(largeLayout.slots == 1'048'576);
    CHECK(largeLayout.colorReadSlots == kColorReadSlots);
    CHECK(largeLayout.colorReadOffset == uint64_t{ 1'048'576 } * 64);
    CHECK(largeLayout.reservedOffset == (uint64_t{ 1'048'576 } + kColorReadSlots) * 64);

    // Exact room above the floor (996,926 + 4,096) enables the feature; one slot fewer disables it and still meets the floor.
    heap.imageDescriptorSize = 32;
    heap.imageDescriptorAlignment = 32;
    heap.minResourceHeapReservedRange = 0;
    heap.maxResourceHeapSize = (uint64_t{ 996'926 } + kColorReadSlots) * 32;
    const HeapSlots exact = heapSlots(heap, true);
    CHECK(exact.views == 996'926);
    CHECK(exact.colorReads == kColorReadSlots);
    CHECK(exact.colorAttachmentRead);

    heap.maxResourceHeapSize = (uint64_t{ 996'926 } + kColorReadSlots - 1) * 32;
    const HeapSlots tight = heapSlots(heap, true);
    CHECK(tight.views == 996'926 + kColorReadSlots - 1);
    CHECK(tight.colorReads == 0);
    CHECK_FALSE(tight.colorAttachmentRead);
    const HeapLayout tightLayout = resourceHeapLayout(heap, true);
    CHECK(tightLayout.colorReadSlots == 0);
    CHECK(tightLayout.colorReadOffset == 0);

    FloorQuery query = passingQuery();
    query.features.v14.dynamicRenderingLocalRead = VK_TRUE;
    query.properties.descriptorHeap.maxPushDataSize = 256;
    CHECK(checkFloor("Test GPU", query).has_value());
    DeviceImpl impl(DeviceDesc{});
    impl.floor = query;
    impl.floor.formatFeatures = {};
    REQUIRE(reportCapabilities(impl).has_value());
    CHECK_FALSE(impl.core.capabilities().colorAttachmentRead);
    CHECK(impl.core.capabilities().maxViews == 996'926);

    impl.floor.properties.descriptorHeap.maxResourceHeapSize = (uint64_t{ 996'926 } + kColorReadSlots) * 32;
    REQUIRE(reportCapabilities(impl).has_value());
    CHECK(impl.core.capabilities().colorAttachmentRead);
    CHECK(impl.core.capabilities().maxViews == 996'926);
}
#endif

TEST_CASE("barriers into AttachmentRead and global ColorAttachmentRead barriers add fragment input-attachment reads", "[vulkan][colorread]")
{
    NativeTexture texture;
    texture.image = reinterpret_cast<VkImage>(0x2001);
    texture.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    ListNative batch;

    const TextureBarrier intoRead{ .srcStage = Stage::ColorAttachment,
                                   .srcAccess = Access::ColorAttachmentWrite,
                                   .dstStage = Stage::ColorAttachment,
                                   .dstAccess = Access::ColorAttachmentRead | Access::ColorAttachmentWrite,
                                   .oldLayout = Layout::ColorAttachment,
                                   .newLayout = Layout::AttachmentRead };
    appendTextureBarrier(intoRead, texture, batch);
    REQUIRE(batch.images.size() == 1);
    CHECK((batch.images[0].dstStageMask & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) != 0);
    CHECK((batch.images[0].dstAccessMask & VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT) != 0);
    CHECK(batch.images[0].newLayout == VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ);

    batch.images.clear();
    TextureBarrier keepRead = intoRead;
    keepRead.oldLayout = Layout::AttachmentRead;
    appendTextureBarrier(keepRead, texture, batch);
    REQUIRE(batch.images.size() == 1);
    CHECK((batch.images[0].dstStageMask & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) != 0);
    CHECK((batch.images[0].dstAccessMask & VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT) != 0);

    batch.images.clear();
    TextureBarrier intoColor = intoRead;
    intoColor.newLayout = Layout::ColorAttachment;
    appendTextureBarrier(intoColor, texture, batch);
    REQUIRE(batch.images.size() == 1);
    CHECK((batch.images[0].dstStageMask & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) == 0);
    CHECK((batch.images[0].dstAccessMask & VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT) == 0);

    const GlobalBarrier colorRead{ .srcStage = Stage::ColorAttachment,
                                   .srcAccess = Access::ColorAttachmentWrite,
                                   .dstStage = Stage::ColorAttachment,
                                   .dstAccess = Access::ColorAttachmentRead };
    const VkMemoryBarrier2 enabled = globalBarrierOf(colorRead, true);
    CHECK((enabled.dstStageMask & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) != 0);
    CHECK((enabled.dstAccessMask & VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT) != 0);

    const VkMemoryBarrier2 disabled = globalBarrierOf(colorRead, false);
    CHECK((disabled.dstStageMask & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) == 0);
    CHECK((disabled.dstAccessMask & VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT) == 0);

    const GlobalBarrier writeOnly{ .srcStage = Stage::ColorAttachment,
                                   .srcAccess = Access::ColorAttachmentWrite,
                                   .dstStage = Stage::ColorAttachment,
                                   .dstAccess = Access::ColorAttachmentWrite };
    const VkMemoryBarrier2 writeOnlyNative = globalBarrierOf(writeOnly, true);
    CHECK((writeOnlyNative.dstStageMask & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) == 0);
    CHECK((writeOnlyNative.dstAccessMask & VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT) == 0);

    const GlobalBarrier allGraphics{
        .srcStage = Stage::ColorAttachment, .srcAccess = Access::ColorAttachmentWrite, .dstStage = Stage::AllGraphics, .dstAccess = Access::ColorAttachmentRead
    };
    const VkMemoryBarrier2 allGraphicsNative = globalBarrierOf(allGraphics, true);
    CHECK((allGraphicsNative.dstStageMask & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) != 0);
    CHECK((allGraphicsNative.dstAccessMask & VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT) != 0);
}

TEST_CASE("attachmentViewInfo adds VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT only for AttachmentRead textures", "[vulkan][colorread]")
{
    const NativeTexture plain{ .format = Format::RGBA8Unorm, .type = TextureType::Tex2D, .attachmentRead = false };
    VkImageViewUsageCreateInfo plainUsage;
    (void)attachmentViewInfo(plain, 0, 0, VK_IMAGE_ASPECT_COLOR_BIT, plainUsage);
    CHECK(plainUsage.usage == VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);

    const NativeTexture readable{ .format = Format::RGBA8Unorm, .type = TextureType::Tex2D, .attachmentRead = true };
    VkImageViewUsageCreateInfo readableUsage;
    (void)attachmentViewInfo(readable, 0, 0, VK_IMAGE_ASPECT_COLOR_BIT, readableUsage);
    CHECK(readableUsage.usage == (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT));
}
