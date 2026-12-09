//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanFloorTests.cpp
/// @brief Tests the Vulkan floor of ADR 0050 and the choices of device and queues over reported values, with no device.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/FormatFloor.h"
#include "VulkanCapabilities.h"
#include "VulkanDevice.h"
#include "VulkanFloor.h"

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
        query.extensions = ExtensionSet{ true, true, true, true, true, true, false };
        query.extensions.calibratedTimestamps = true;
        for (const FloorFeature& feature : floorFeatures())
        {
            if (feature.need != FeatureNeed::Optional)
            {
                feature.set(query.features, VK_TRUE);
            }
        }
        VkPhysicalDeviceProperties& properties = query.properties.core.properties;
        properties.apiVersion = VK_API_VERSION_1_4;
        VkPhysicalDeviceLimits& limits = properties.limits;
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
        query.properties.v13.maxBufferSize = uint64_t{ 1 } << 29;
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
    CHECK(required > 40);
}

TEST_CASE("the Vulkan floor is met without unified image layouts", "[vulkan]")
{
    FloorQuery query = passingQuery();
    query.extensions.unifiedImageLayouts = false;
    query.features.unifiedImageLayouts.unifiedImageLayouts = VK_FALSE;
    CHECK(checkFloor("Test GPU", query).has_value());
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
    // One row for each limit chapter 02's cell names, the two heaps' slots and the LOD bias among them.
    CHECK(floorLimits().size() == 21);
}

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

TEST_CASE("the Vulkan floor refuses a device whose framebuffer is shorter than its 2D images", "[vulkan]")
{
    FloorQuery query = passingQuery();
    query.properties.core.properties.limits.maxFramebufferHeight = 8'192;
    CHECK(contains(
        refusal(query), "maxImageDimension2D, maxFramebufferWidth and maxFramebufferHeight (Limits::maxTextureDimension2D) is 8192, below its floor of 16384"
    ));
}

TEST_CASE("the Vulkan floor refuses a device whose framebuffer is narrower than its 1D images", "[vulkan]")
{
    FloorQuery query = passingQuery();
    query.properties.core.properties.limits.maxFramebufferWidth = 8'192;
    CHECK(contains(refusal(query), "maxImageDimension1D and maxFramebufferWidth (Limits::maxTextureDimension1D) is 8192, below its floor of 16384"));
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
