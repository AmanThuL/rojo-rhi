//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanViewTests.cpp
/// @brief Tests Vulkan descriptor mappings and GPU reads after view and sampler rewrites.
//----------------------------------------------------------------------------------------------------------------------

#include "TestSeams.h"
#include "VulkanResources.h"

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

using namespace rojoRHI;
using namespace rojoRHI::vulkan;

namespace {
    using Float4 = std::array<float, 4>;
    constexpr uint32_t kThreads = 64;

    // Matches AbiNonUniform.slang, including the fields textureMain does not use.
    struct NonUniformRoot
    {
        Addr evenBase{};
        Addr oddBase{};
        Addr output;
        uint32_t evenView;
        uint32_t oddView;
        uint32_t evenSampler = 0;
        uint32_t oddSampler = 0;
        uint32_t pad0 = 0;
        uint32_t pad1 = 0;
    };

    // Each binary16 value fills all four channels of one texel, in row order.
    Texture quadTexture(Device device, const std::array<uint16_t, 4>& texels)
    {
        std::array<std::array<uint16_t, 4>, 4> rgba{};
        for (size_t texel = 0; texel < texels.size(); ++texel)
        {
            rgba[texel].fill(texels[texel]);
        }
        return test::requireCreated(
            device.createTexture(
                TextureDesc{ .format = Format::RGBA16Float, .extent = { 2, 2, 1 }, .usage = TextureUsage::Sampled, .label = "test.quad" },
                std::array{ TextureData{ std::as_bytes(std::span{ rgba }), 2 * sizeof(rgba[0]), 0 } }
            ),
            "quad texture"
        );
    }
} // namespace

TEST_CASE("Vulkan maps every texture view type", "[vulkan]")
{
    const auto [type, expected] = GENERATE(
        table<TextureType, VkImageViewType>({
            { TextureType::Tex1D, VK_IMAGE_VIEW_TYPE_1D },
            { TextureType::Tex1DArray, VK_IMAGE_VIEW_TYPE_1D_ARRAY },
            { TextureType::Tex2D, VK_IMAGE_VIEW_TYPE_2D },
            { TextureType::Tex2DArray, VK_IMAGE_VIEW_TYPE_2D_ARRAY },
            { TextureType::Tex3D, VK_IMAGE_VIEW_TYPE_3D },
            { TextureType::Cube, VK_IMAGE_VIEW_TYPE_CUBE },
            { TextureType::CubeArray, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY },
        })
    );
    VkImageViewUsageCreateInfo usage;
    const VkImageViewCreateInfo view = imageViewInfo(VK_NULL_HANDLE, Format::RGBA8Unorm, TextureViewDesc{ .type = type }, usage);
    CHECK(view.viewType == expected);
}

TEST_CASE("Vulkan maps view formats and chains the requested usage", "[vulkan]")
{
    VkImageViewUsageCreateInfo usage;
    const VkImageViewCreateInfo sampled = imageViewInfo(VK_NULL_HANDLE, Format::RGBA8Unorm, TextureViewDesc{ .format = Format::RGBA8Unorm_sRGB }, usage);
    CHECK(sampled.sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    CHECK(sampled.pNext == &usage);
    CHECK(usage.sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO);
    CHECK(usage.usage == VK_IMAGE_USAGE_SAMPLED_BIT);
    CHECK(sampled.format == VK_FORMAT_R8G8B8A8_SRGB);
    CHECK(sampled.components.r == VK_COMPONENT_SWIZZLE_IDENTITY);
    CHECK(sampled.components.g == VK_COMPONENT_SWIZZLE_IDENTITY);
    CHECK(sampled.components.b == VK_COMPONENT_SWIZZLE_IDENTITY);
    CHECK(sampled.components.a == VK_COMPONENT_SWIZZLE_IDENTITY);

    const VkImageViewCreateInfo storage = imageViewInfo(VK_NULL_HANDLE, Format::RGBA8Unorm, TextureViewDesc{ .usage = TextureUsage::Storage }, usage);
    CHECK(storage.format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(storage.pNext == &usage);
    CHECK(usage.usage == VK_IMAGE_USAGE_STORAGE_BIT);
}

TEST_CASE("Vulkan maps a view mip and layer range and selects one depth-stencil aspect", "[vulkan]")
{
    const auto [aspect, expected] = GENERATE(
        table<TextureAspect, VkImageAspectFlags>({
            { TextureAspect::Depth, VK_IMAGE_ASPECT_DEPTH_BIT },
            { TextureAspect::Stencil, VK_IMAGE_ASPECT_STENCIL_BIT },
        })
    );
    VkImageViewUsageCreateInfo usage;
    const VkImageViewCreateInfo view =
        imageViewInfo(VK_NULL_HANDLE, Format::D32FloatS8, TextureViewDesc{ .type = TextureType::Tex2DArray, .range = { 1, 2, 3, 4 }, .aspect = aspect }, usage);
    CHECK(view.format == VK_FORMAT_D32_SFLOAT_S8_UINT);
    CHECK(view.subresourceRange.aspectMask == expected);
    CHECK(view.subresourceRange.baseMipLevel == 1);
    CHECK(view.subresourceRange.levelCount == 2);
    CHECK(view.subresourceRange.baseArrayLayer == 3);
    CHECK(view.subresourceRange.layerCount == 4);
}

TEST_CASE("Vulkan maps sampler filters and every address mode", "[vulkan]")
{
    const auto [filter, expectedFilter] =
        GENERATE(table<SamplerFilter, VkFilter>({ { SamplerFilter::Nearest, VK_FILTER_NEAREST }, { SamplerFilter::Linear, VK_FILTER_LINEAR } }));
    const auto [mip, expectedMip] = GENERATE(
        table<SamplerFilter, VkSamplerMipmapMode>({
            { SamplerFilter::Nearest, VK_SAMPLER_MIPMAP_MODE_NEAREST },
            { SamplerFilter::Linear, VK_SAMPLER_MIPMAP_MODE_LINEAR },
        })
    );
    const auto [address, expectedAddress] = GENERATE(
        table<SamplerAddress, VkSamplerAddressMode>({
            { SamplerAddress::Repeat, VK_SAMPLER_ADDRESS_MODE_REPEAT },
            { SamplerAddress::MirrorRepeat, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT },
            { SamplerAddress::ClampToEdge, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE },
            { SamplerAddress::ClampToBorder, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER },
        })
    );
    const VkSamplerCreateInfo sampler = samplerInfo(SamplerDesc{ .filter = filter, .mipFilter = mip, .address = address });
    CHECK(sampler.sType == VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    CHECK(sampler.minFilter == expectedFilter);
    CHECK(sampler.magFilter == expectedFilter);
    CHECK(sampler.mipmapMode == expectedMip);
    CHECK(sampler.addressModeU == expectedAddress);
    CHECK(sampler.addressModeV == expectedAddress);
    CHECK(sampler.addressModeW == expectedAddress);
    CHECK(sampler.minLod == 0.0f);
    CHECK(sampler.maxLod == VK_LOD_CLAMP_NONE);
    CHECK(sampler.mipLodBias == 0.0f);
    CHECK(sampler.unnormalizedCoordinates == VK_FALSE);
}

TEST_CASE("Vulkan sampler defaults and explicit fields map to native values", "[vulkan]")
{
    SECTION("defaults")
    {
        const VkSamplerCreateInfo sampler = samplerInfo({});
        CHECK(sampler.sType == VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
        CHECK(sampler.pNext == nullptr);
        CHECK(sampler.flags == 0);
        CHECK(sampler.minFilter == VK_FILTER_LINEAR);
        CHECK(sampler.magFilter == VK_FILTER_LINEAR);
        CHECK(sampler.mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR);
        CHECK(sampler.addressModeU == VK_SAMPLER_ADDRESS_MODE_REPEAT);
        CHECK(sampler.addressModeV == VK_SAMPLER_ADDRESS_MODE_REPEAT);
        CHECK(sampler.addressModeW == VK_SAMPLER_ADDRESS_MODE_REPEAT);
        CHECK(sampler.mipLodBias == 0.0f);
        CHECK(sampler.anisotropyEnable == VK_FALSE);
        CHECK(sampler.maxAnisotropy == 1.0f);
        CHECK(sampler.compareEnable == VK_FALSE);
        CHECK(sampler.compareOp == VK_COMPARE_OP_NEVER);
        CHECK(sampler.minLod == 0.0f);
        CHECK(sampler.maxLod == VK_LOD_CLAMP_NONE);
        CHECK(sampler.borderColor == VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK);
        CHECK(sampler.unnormalizedCoordinates == VK_FALSE);
    }

    SECTION("explicit fields")
    {
        const auto [border, expectedBorder] = GENERATE(
            table<SamplerBorder, VkBorderColor>({
                { SamplerBorder::TransparentBlack, VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK },
                { SamplerBorder::OpaqueBlack, VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK },
                { SamplerBorder::OpaqueWhite, VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE },
            })
        );
        const VkSamplerCreateInfo sampler = samplerInfo(
            {
                .address = SamplerAddress::ClampToEdge,
                .magFilter = SamplerFilter::Nearest,
                .addressV = SamplerAddress::ClampToBorder,
                .addressW = SamplerAddress::MirrorRepeat,
                .minLod = 2.0f,
                .maxLod = 3.0f,
                .border = border,
            }
        );
        CHECK(sampler.minFilter == VK_FILTER_LINEAR);
        CHECK(sampler.magFilter == VK_FILTER_NEAREST);
        CHECK(sampler.addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
        CHECK(sampler.addressModeV == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
        CHECK(sampler.addressModeW == VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT);
        CHECK(sampler.minLod == 2.0f);
        CHECK(sampler.maxLod == 3.0f);
        CHECK(sampler.borderColor == expectedBorder);
    }

    SECTION("no upper LOD clamp")
    {
        CHECK(samplerInfo({ .maxLod = 1200.0f }).maxLod == VK_LOD_CLAMP_NONE);
    }

    SECTION("minimum LOD above the Vulkan unclamped value")
    {
        const VkSamplerCreateInfo sampler = samplerInfo({ .minLod = 1001.0f, .maxLod = 1200.0f });
        CHECK(sampler.minLod == VK_LOD_CLAMP_NONE);
        CHECK(sampler.maxLod == VK_LOD_CLAMP_NONE);
    }

    SECTION("each address override leaves the other axes at the base mode")
    {
        const VkSamplerCreateInfo borderV = samplerInfo({ .address = SamplerAddress::ClampToEdge, .addressV = SamplerAddress::ClampToBorder });
        CHECK(borderV.addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
        CHECK(borderV.addressModeV == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
        CHECK(borderV.addressModeW == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);

        const VkSamplerCreateInfo mirrorW = samplerInfo({ .address = SamplerAddress::Repeat, .addressW = SamplerAddress::MirrorRepeat });
        CHECK(mirrorW.addressModeV == VK_SAMPLER_ADDRESS_MODE_REPEAT);
        CHECK(mirrorW.addressModeW == VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT);
    }

    SECTION("border color applies when only U or W clamps to the border")
    {
        const VkSamplerCreateInfo borderU = samplerInfo(
            {
                .address = SamplerAddress::ClampToBorder,
                .addressV = SamplerAddress::Repeat,
                .addressW = SamplerAddress::Repeat,
                .border = SamplerBorder::OpaqueWhite,
            }
        );
        CHECK(borderU.borderColor == VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE);

        const VkSamplerCreateInfo borderW =
            samplerInfo({ .address = SamplerAddress::Repeat, .addressW = SamplerAddress::ClampToBorder, .border = SamplerBorder::OpaqueWhite });
        CHECK(borderW.borderColor == VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE);
    }

    SECTION("border color is ignored when every axis repeats")
    {
        const SamplerBorder border = GENERATE(SamplerBorder::OpaqueWhite, static_cast<SamplerBorder>(255));
        const VkSamplerCreateInfo sampler = samplerInfo({ .address = SamplerAddress::Repeat, .border = border });
        CHECK(
            (sampler.borderColor == VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK || sampler.borderColor == VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK ||
             sampler.borderColor == VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE)
        );
    }
}

TEST_CASE("Vulkan maps sampler anisotropy and comparison toggles", "[vulkan]")
{
    const VkSamplerCreateInfo plain = samplerInfo(SamplerDesc{});
    CHECK(plain.anisotropyEnable == VK_FALSE);
    CHECK(plain.maxAnisotropy == 1.0f);
    CHECK(plain.compareEnable == VK_FALSE);
    CHECK(plain.compareOp == VK_COMPARE_OP_NEVER);

    const VkSamplerCreateInfo comparison = samplerInfo(SamplerDesc{ .maxAnisotropy = 8, .compareEnable = true, .compare = CompareOp::GreaterOrEqual });
    CHECK(comparison.anisotropyEnable == VK_TRUE);
    CHECK(comparison.maxAnisotropy == 8.0f);
    CHECK(comparison.compareEnable == VK_TRUE);
    CHECK(comparison.compareOp == VK_COMPARE_OP_GREATER_OR_EQUAL);

    // Chapter 04: compare applies only when compareEnable is set, so an out-of-range value is not read.
    const VkSamplerCreateInfo ignoredCompare = samplerInfo(SamplerDesc{ .compareEnable = false, .compare = static_cast<CompareOp>(255) });
    CHECK(ignoredCompare.compareEnable == VK_FALSE);
    CHECK(ignoredCompare.compareOp == VK_COMPARE_OP_NEVER);
}

#if !defined(ROJORHI_VULKAN_SETS)
TEST_CASE("Vulkan descriptor slots use their heap stride for address and size", "[vulkan]")
{
    std::array<std::byte, 256> bytes{};
    const HeapLayout layout{ .slots = 4, .stride = 64 };
    const VkHostAddressRangeEXT first = descriptorSlot(bytes.data(), layout, 0);
    const VkHostAddressRangeEXT last = descriptorSlot(bytes.data(), layout, 3);
    CHECK(first.address == bytes.data());
    CHECK(first.size == layout.stride);
    CHECK(last.address == bytes.data() + 192);
    CHECK(last.size == layout.stride);
}
#endif

TEST_CASE("a failed descriptor write gives back its slot and its write count", "[vulkan]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Result<Texture> texture =
        kit.device.createTexture({ .format = Format::RGBA8Unorm, .extent = { 2, 2, 1 }, .usage = TextureUsage::Sampled, .label = "test.descriptorRollback" });
    REQUIRE(texture.has_value());

    Counters before = kit.device.counters();
    const Result<ViewIndex> firstView = kit.device.createView(*texture, {});
    REQUIRE(firstView.has_value());
    CHECK(kit.device.counters().descriptorWrites == before.descriptorWrites + 1);

    before = kit.device.counters();
    {
        const FailDescriptorWrites fail(1);
        const Result<ViewIndex> failed = kit.device.createView(*texture, {});
        REQUIRE_FALSE(failed.has_value());
        CHECK(failed.error().category == ErrorCategory::OutOfMemory);
        CHECK(failed.error().message.contains("VK_ERROR_OUT_OF_HOST_MEMORY"));
        const Counters after = kit.device.counters();
        CHECK(after.descriptorWrites == before.descriptorWrites);
#if defined(ROJORHI_VULKAN_SETS)
        // The native object is made before the slot is taken, so a failure reaches no slot and no count.
        CHECK(after.nativeCreateCalls == before.nativeCreateCalls);
#else
        CHECK(after.nativeCreateCalls == before.nativeCreateCalls + 1);
#endif
    }

    before = kit.device.counters();
    const Result<ViewIndex> nextView = kit.device.createView(*texture, {});
    REQUIRE(nextView.has_value());
    // A fresh device hands out slots in order. The abandoned slot, or on `sets` the one never taken, is the next one.
    CHECK(static_cast<uint32_t>(*nextView) == static_cast<uint32_t>(*firstView) + 1);
    CHECK(kit.device.counters().descriptorWrites == before.descriptorWrites + 1);

    before = kit.device.counters();
    const Result<SamplerIndex> firstSampler = kit.device.createSampler({});
    REQUIRE(firstSampler.has_value());
    CHECK(kit.device.counters().descriptorWrites == before.descriptorWrites + 1);

    before = kit.device.counters();
    {
        const FailDescriptorWrites fail(1);
        const Result<SamplerIndex> failed = kit.device.createSampler({});
        REQUIRE_FALSE(failed.has_value());
        CHECK(failed.error().category == ErrorCategory::OutOfMemory);
        CHECK(failed.error().message.contains("VK_ERROR_OUT_OF_HOST_MEMORY"));
        const Counters after = kit.device.counters();
        CHECK(after.descriptorWrites == before.descriptorWrites);
#if defined(ROJORHI_VULKAN_SETS)
        // The native object is made before the slot is taken, so a failure reaches no slot and no count.
        CHECK(after.nativeCreateCalls == before.nativeCreateCalls);
#else
        CHECK(after.nativeCreateCalls == before.nativeCreateCalls + 1);
#endif
    }

    before = kit.device.counters();
    const Result<SamplerIndex> nextSampler = kit.device.createSampler({});
    REQUIRE(nextSampler.has_value());
    CHECK(static_cast<uint32_t>(*nextSampler) == static_cast<uint32_t>(*firstSampler) + 1);
    CHECK(kit.device.counters().descriptorWrites == before.descriptorWrites + 1);

    kit.device.destroy(*nextSampler);
    kit.device.destroy(*firstSampler);
    kit.device.destroy(*nextView);
    kit.device.destroy(*firstView);
    kit.device.destroy(*texture);
}

TEST_CASE("a view slot rewritten by writeView is read as the new view by later work", "[vulkan]")
{
    test::requireGpu();
    test::GpuKit kit;
    constexpr uint16_t kHalfThree = 0x4200;
    constexpr uint16_t kHalfFour = 0x4400;
    constexpr uint16_t kHalfSeven = 0x4700;
    const Texture n = quadTexture(kit.device, { kHalfThree, kHalfThree, kHalfThree, kHalfThree });
    const Texture a = quadTexture(kit.device, { kHalfFour, kHalfFour, kHalfFour, kHalfFour });
    const Texture b = quadTexture(kit.device, { kHalfSeven, kHalfSeven, kHalfSeven, kHalfSeven });
    // Reserve a 1-view range first and keep it so the 2-view range under test starts at a nonzero base.
    const IndexRange offset = test::requireCreated(kit.device.reserveViews(1), "view offset range");
    const IndexRange range = test::requireCreated(kit.device.reserveViews(2), "view range");
    REQUIRE(range.base > 0);

    const std::vector<std::byte> blob = test::shaderLibraryFile("AbiNonUniform");
    const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(blob, "AbiNonUniform"), "AbiNonUniform library");
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(ComputePipelineDesc{ .compute = { library, "textureMain" }, .label = "test.compute" }), "compute pipeline"
    );
    std::array<Float4, kThreads> untouched;
    untouched.fill(Float4{ -1, -1, -1, -1 });

    const auto checkViews = [&](const Float4& expectedEven, const Float4& expectedOdd) {
        const Buffer output = kit.buffer(sizeof(untouched), Memory::Gpu, BufferUsage::ShaderWrite, std::as_bytes(std::span{ untouched }));
        CommandList list = kit.list(QueueType::Graphics, "test.viewRewrite");
        list.setPipeline(pipeline);
        list.pushRoot(NonUniformRoot{ .output = kit.device.address(output), .evenView = range.base + 1, .oddView = range.base });
        list.dispatch(1, 1, 1);
        kit.run(std::array{ list });

        const std::vector<std::byte> bytes = kit.readBuffer(output);
        std::array<Float4, kThreads> values;
        REQUIRE(bytes.size() == sizeof(values));
        std::memcpy(values.data(), bytes.data(), bytes.size());
        for (uint32_t thread = 0; thread < kThreads; ++thread)
        {
            CAPTURE(thread);
            CHECK(values[thread] == ((thread & 1) != 0 ? expectedOdd : expectedEven));
        }
    };

    kit.device.writeView(range, 0, n, {});
    kit.device.writeView(range, 1, a, {});
    checkViews(Float4{ 4, 4, 4, 4 }, Float4{ 3, 3, 3, 3 });
    kit.device.writeView(range, 1, b, {});
    checkViews(Float4{ 7, 7, 7, 7 }, Float4{ 3, 3, 3, 3 });
    kit.device.release(range);
    kit.device.release(offset);
}

TEST_CASE("a sampler slot rewritten by writeSampler is read as the new sampler by later work", "[vulkan]")
{
    test::requireGpu();
    test::GpuKit kit;
    // quadTexture lays out the 2x2 RGBA16Float texels in row order: (0, 0) = 2, (1, 0) = 2, (0, 1) = 2, (1, 1) = 6 in
    // every channel (all exact in binary16). samplerMain samples at (0.5, 0.5) level 0, unnormalized (1.0, 1.0):
    // - Linear (ClampToEdge) averages all four texels with equal 0.25 weights: (2 + 2 + 2 + 6) / 4 = 3.0 (exact in
    //   binary16 and binary fixed-point weights).
    // - Nearest (ClampToEdge) selects texel (floor(1.0), floor(1.0)) = (1, 1) = 6.0 (or 2.0 if a GPU breaks the exact
    //   texel-boundary tie toward 0), never the linear mean 3.0 and never 0.0.
    constexpr uint16_t kHalfTwo = 0x4000;
    constexpr uint16_t kHalfSix = 0x4600;
    const Texture texture = quadTexture(kit.device, { kHalfTwo, kHalfTwo, kHalfTwo, kHalfSix });
    const ViewIndex view = test::requireCreated(kit.device.createView(texture, TextureViewDesc{}), "texture view");

    // Reserve a 1-sampler range first and keep it so the 2-sampler range under test starts at a nonzero base.
    const IndexRange offset = test::requireCreated(kit.device.reserveSamplers(1), "sampler offset range");
    const IndexRange range = test::requireCreated(kit.device.reserveSamplers(2), "sampler range");
    REQUIRE(range.base > 0);

    const SamplerDesc nearest{
        .filter = SamplerFilter::Nearest, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge, .label = "test.nearest"
    };
    const SamplerDesc linear{
        .filter = SamplerFilter::Linear, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge, .label = "test.linear"
    };

    const std::vector<std::byte> blob = test::shaderLibraryFile("AbiNonUniform");
    const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(blob, "AbiNonUniform"), "AbiNonUniform library");
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(ComputePipelineDesc{ .compute = { library, "samplerMain" }, .label = "test.compute" }), "compute pipeline"
    );
    std::array<Float4, kThreads> untouched;
    untouched.fill(Float4{ -1, -1, -1, -1 });

    const auto dispatch = [&] {
        const Buffer output = kit.buffer(sizeof(untouched), Memory::Gpu, BufferUsage::ShaderWrite, std::as_bytes(std::span{ untouched }));
        CommandList list = kit.list(QueueType::Graphics, "test.samplerRewrite");
        list.setPipeline(pipeline);
        list.pushRoot(
            NonUniformRoot{ .output = kit.device.address(output),
                            .evenView = static_cast<uint32_t>(view),
                            .oddView = 0,
                            .evenSampler = range.base + 1,
                            .oddSampler = range.base }
        );
        list.dispatch(1, 1, 1);
        kit.run(std::array{ list });

        const std::vector<std::byte> bytes = kit.readBuffer(output);
        std::array<Float4, kThreads> values;
        REQUIRE(bytes.size() == sizeof(values));
        std::memcpy(values.data(), bytes.data(), bytes.size());
        return values;
    };

    constexpr Float4 kLinearMean{ 3, 3, 3, 3 };
    kit.device.writeSampler(range, 0, linear);
    kit.device.writeSampler(range, 1, linear);
    const std::array<Float4, kThreads> first = dispatch();
    for (uint32_t thread = 0; thread < kThreads; ++thread)
    {
        CAPTURE(thread);
        CHECK(first[thread] == kLinearMean);
    }

    kit.device.writeSampler(range, 1, nearest);
    const std::array<Float4, kThreads> second = dispatch();
    const Float4 nearestValue = second[0];
    CHECK((nearestValue == Float4{ 2, 2, 2, 2 } || nearestValue == Float4{ 6, 6, 6, 6 }));
    for (uint32_t thread = 0; thread < kThreads; ++thread)
    {
        CAPTURE(thread);
        CHECK(second[thread] == ((thread & 1) != 0 ? kLinearMean : nearestValue));
    }

    kit.device.release(range);
    kit.device.release(offset);
}
