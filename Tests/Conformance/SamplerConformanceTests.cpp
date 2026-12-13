//----------------------------------------------------------------------------------------------------------------------
/// @file SamplerConformanceTests.cpp
/// @brief Checks the values sampled with the filters, address modes, level controls and borders of a sampler on a GPU.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    using Float4 = std::array<float, 4>;
    using Texel = std::array<uint8_t, 4>;

    constexpr Format kFormat = Format::RGBA8Unorm;
    constexpr float kUnormStep = 1.0f / 255.0f;
    constexpr float kHalfCodeTolerance = 0.5f * kUnormStep;
    // D3D12 and Vulkan require only 8 bits of sub-texel weight precision. Allow one code for a linear blend.
    constexpr float kLinearTolerance = kUnormStep;
    constexpr Float4 kUnfilteredTolerance{ kHalfCodeTolerance, kHalfCodeTolerance, kHalfCodeTolerance, kHalfCodeTolerance };
    constexpr Float4 kGreenBlendTolerance{ kHalfCodeTolerance, kLinearTolerance, kHalfCodeTolerance, kHalfCodeTolerance };

    constexpr Texel kBlack{ 0, 0, 0, 255 };
    constexpr Texel kRed{ 255, 0, 0, 255 };
    constexpr Texel kGreen{ 0, 255, 0, 255 };
    constexpr Texel kBlue{ 0, 0, 255, 255 };
    constexpr Texel kWhite{ 255, 255, 255, 255 };

    constexpr Texel kFilterRed{ 252, 0, 0, 255 };
    constexpr Texel kFilterGreen{ 0, 252, 0, 255 };
    constexpr Texel kThreeQuarterRed{ 189, 0, 0, 255 };
    constexpr Texel kThreeQuarterGreen{ 0, 189, 0, 255 };

    constexpr uint32_t kMipEdge = 8;
    constexpr std::array kMipColors{ kRed, kGreen, kBlue, kWhite };

    // The red, green and blue channels name the x, y and z indices of the texel, respectively.
    constexpr std::array kAxisTexels{ kBlack, kRed, kGreen, Texel{ 255, 255, 0, 255 }, kBlue, Texel{ 255, 0, 255, 255 }, Texel{ 0, 255, 255, 255 }, kWhite };

    struct alignas(16) SampleRoot
    {
        uint32_t view;
        uint32_t sampler;
        Addr output;
        float u = 0.5f;
        float v = 0.5f;
        float w = 0.5f;
        float level = 0.0f;
        float targetEdge = 0.0f;
        uint32_t pad0;
        uint32_t pad1;
        uint32_t pad2;
    };

    Float4 unormValue(const Texel& texel)
    {
        return { texel[0] * kUnormStep, texel[1] * kUnormStep, texel[2] * kUnormStep, texel[3] * kUnormStep };
    }

    void checkSample(const Float4& value, const Float4& expected, const Float4& tolerance = kUnfilteredTolerance)
    {
        for (size_t channel = 0; channel < value.size(); ++channel)
        {
            CAPTURE(channel, value[channel], expected[channel]);
            CHECK(std::abs(value[channel] - expected[channel]) <= tolerance[channel]);
        }
    }

    TextureData texelData(std::span<const Texel> texels, uint32_t width, uint32_t rowsPerImage = 0)
    {
        const uint64_t rowBytes = uint64_t{ width } * sizeof(Texel);
        return TextureData{ .bytes = std::as_bytes(texels), .bytesPerRow = rowBytes, .bytesPerImage = rowBytes * rowsPerImage };
    }

    template<class T> T requireValue(const Result<T>& result)
    {
        if (!result)
        {
            FAIL(result.error().message);
        }
        return *result;
    }

    Texture sampledTexture(Device device, Extent3D extent, std::span<const TextureData> initial, TextureType type = TextureType::Tex2D, Format format = kFormat)
    {
        return requireValue(device.createTexture(
            TextureDesc{ .type = type,
                         .format = format,
                         .extent = extent,
                         .mips = static_cast<uint32_t>(initial.size()),
                         .usage = TextureUsage::Sampled,
                         .label = "test.samplerTexture" },
            initial
        ));
    }

    Texture filterTexture(Device device)
    {
        // A 3/4 weight on the coloured texel yields an integral code in either mip.
        constexpr std::array kBase{
            kBlack, kBlack, kFilterRed, kFilterRed, kBlack, kBlack, kFilterRed, kFilterRed,
            kBlack, kBlack, kFilterRed, kFilterRed, kBlack, kBlack, kFilterRed, kFilterRed,
        };
        constexpr std::array kSecond{ kBlack, kFilterGreen, kBlack, kFilterGreen };
        const std::array initial{ texelData(kBase, 4), texelData(kSecond, 2) };
        return sampledTexture(device, { 4, 4, 1 }, initial);
    }

    Texture solidMipTexture(Device device)
    {
        std::array<std::vector<Texel>, kMipColors.size()> texels;
        std::array<TextureData, kMipColors.size()> initial;
        for (uint32_t mip = 0; mip < kMipColors.size(); ++mip)
        {
            const uint32_t edge = kMipEdge >> mip;
            texels[mip].assign(edge * edge, kMipColors[mip]);
            initial[mip] = texelData(texels[mip], edge);
        }
        return sampledTexture(device, { kMipEdge, kMipEdge, 1 }, initial);
    }

    struct Oracle
    {
        explicit Oracle(test::GpuKit& gpu)
            : kit(gpu), library(requireValue(kit.device.loadShaderLibrary(test::shaderLibraryFile("SamplerOracle"), "test.samplerOracle")))
        {
        }

        SamplerIndex sampler(SamplerDesc desc) const
        {
            desc.label = "test.sampler";
            return requireValue(kit.device.createSampler(desc));
        }

        Float4 sample(ViewIndex view, SamplerIndex sampler, SampleRoot root = {}, std::string_view entry = "sample2DMain") const
        {
            const Pipeline pipeline =
                requireValue(kit.device.createPipeline(ComputePipelineDesc{ .compute = { library, entry }, .label = "test.samplerCompute" }));
            constexpr Float4 kUntouched{ -1.0f, -1.0f, -1.0f, -1.0f };
            const Buffer output = requireValue(kit.device.createBuffer(
                BufferDesc{ .size = sizeof(Float4), .usage = BufferUsage::ShaderWrite, .label = "test.samplerOutput" }, std::as_bytes(std::span{ kUntouched })
            ));
            const Buffer readback =
                requireValue(kit.device.createBuffer(BufferDesc{ .size = sizeof(Float4), .memory = Memory::Readback, .label = "test.samplerReadback" }));
            root.view = static_cast<uint32_t>(view);
            root.sampler = static_cast<uint32_t>(sampler);
            root.output = kit.device.address(output);
            CommandList list = kit.list(QueueType::Graphics, "test.samplerDispatch");
            list.setPipeline(pipeline);
            list.pushRoot(root);
            list.dispatch(1, 1, 1);
            const std::array written{ BufferBarrier{ .buffer = output,
                                                     .srcStage = Stage::ComputeShader,
                                                     .srcAccess = Access::ShaderWrite,
                                                     .dstStage = Stage::Copy,
                                                     .dstAccess = Access::CopyRead } };
            list.barrier({}, written);
            list.copyBuffer(output, 0, readback, 0, sizeof(Float4));
            kit.run(std::array{ list });
            const std::byte* bytes = kit.device.cpuPointer(readback);
            REQUIRE(bytes != nullptr);
            Float4 value{};
            std::memcpy(value.data(), bytes, sizeof(value));
            return value;
        }

        Texel sampleFragment(ViewIndex view, SamplerIndex sampler, uint32_t edge) const
        {
            const ShaderLibrary drawLibrary = requireValue(kit.device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "test.samplerDrawOracle"));
            const std::array targets{ ColorTarget{ .format = kFormat } };
            const Pipeline pipeline = requireValue(kit.device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { drawLibrary, "fullscreenVertexMain" },
                                      .fragment = { library, "sampleFragmentMain" },
                                      .colors = targets,
                                      .label = "test.samplerGraphics" }
            ));
            const Texture target = requireValue(kit.device.createTexture(
                TextureDesc{ .format = kFormat, .extent = { edge, edge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.samplerTarget" }
            ));
            const Rect2D area{ 0, 0, edge, edge };
            CommandList list = kit.list(QueueType::Graphics, "test.samplerDraw");
            test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
            const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = StoreOp::Store } };
            list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = area, .label = "test.samplerPass" });
            list.setPipeline(pipeline);
            const float targetEdge = static_cast<float>(edge);
            list.setViewport(Viewport{ .width = targetEdge, .height = targetEdge });
            list.setScissor(area);
            list.pushRoot(SampleRoot{ .view = static_cast<uint32_t>(view), .sampler = static_cast<uint32_t>(sampler), .targetEdge = targetEdge });
            list.draw(3);
            list.endRenderPass();
            test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
            kit.run(std::array{ list });
            const std::vector<std::byte> bytes = kit.readTexture(target, TextureRegion{ .offset = { edge / 2, edge / 2, 0 }, .extent = { 1, 1, 1 } }, kFormat);
            Texel value{};
            std::memcpy(value.data(), bytes.data(), sizeof(value));
            return value;
        }

        test::GpuKit& kit;
        ShaderLibrary library;
    };
} // namespace

TEST_CASE("minification and magnification use separate filters", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit);
    const Texture texture = filterTexture(kit.device);
    const ViewIndex view = requireValue(kit.device.createView(texture, {}));
    const SamplerIndex linearMag = oracle.sampler(SamplerDesc{ .filter = SamplerFilter::Nearest, .magFilter = SamplerFilter::Linear });
    const SamplerIndex nearestMag = oracle.sampler(SamplerDesc{ .filter = SamplerFilter::Linear, .magFilter = SamplerFilter::Nearest });

    // A 4 by 4 texture on an 8 by 8 target gives a footprint of half a texel and a level of minus one. The read pixel
    // has u = 9/16, which gives the first red texel a weight of 3/4 when filtering mip 0.
    const Texel sampledTexel = oracle.sampleFragment(view, linearMag, 8);
    CHECK(sampledTexel == kThreeQuarterRed);
    const Texel sampledTexel2 = oracle.sampleFragment(view, nearestMag, 8);
    CHECK(sampledTexel2 == kFilterRed);

    // Explicit level 1 is positive and inside the view's mip range. At u = 5/8 the green texel of mip 1 has weight 3/4.
    checkSample(oracle.sample(view, linearMag, { .u = 0.625f, .level = 1.0f }), unormValue(kFilterGreen));
    checkSample(oracle.sample(view, nearestMag, { .u = 0.625f, .level = 1.0f }), unormValue(kThreeQuarterGreen), kGreenBlendTolerance);
}

TEST_CASE("a sampler can address each axis independently", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit);
    const Texture image = sampledTexture(kit.device, { 2, 2, 1 }, std::array{ texelData(std::span{ kAxisTexels }.first<4>(), 2) });
    const Texture volume = sampledTexture(kit.device, { 2, 2, 2 }, std::array{ texelData(kAxisTexels, 2, 2) }, TextureType::Tex3D);
    const ViewIndex imageView = requireValue(kit.device.createView(image, {}));
    const ViewIndex volumeView = requireValue(kit.device.createView(volume, TextureViewDesc{ .type = TextureType::Tex3D }));
    SamplerDesc desc{ .filter = SamplerFilter::Nearest, .address = SamplerAddress::Repeat, .addressV = SamplerAddress::ClampToEdge };

    // Only Repeat selects column 1 at this U, and only ClampToEdge selects row 1 at this V among the three modes.
    checkSample(oracle.sample(imageView, oracle.sampler(desc), { .u = -0.25f, .v = 2.25f }), unormValue(kAxisTexels[3]));

    // U repeats to texel 0 and W mirrors to texel 0. At this V, clamping selects row 1 (green) and mirroring selects row 0 (black).
    desc.addressW = SamplerAddress::MirrorRepeat;
    checkSample(oracle.sample(volumeView, oracle.sampler(desc), { .u = 1.25f, .v = 2.25f, .w = 1.75f }, "sample3DMain"), unormValue(kGreen));

    const SamplerIndex borderV = oracle.sampler(
        SamplerDesc{ .filter = SamplerFilter::Nearest,
                     .address = SamplerAddress::Repeat,
                     .addressV = SamplerAddress::ClampToBorder,
                     .border = SamplerBorder::OpaqueWhite }
    );
    // W inherits Repeat, so the first sample wraps to slice 0 and reads opaque black at texel (0, 0, 0).
    // The second sample is outside on V alone and returns the opaque-white border.
    checkSample(oracle.sample(volumeView, borderV, { .u = 0.25f, .v = 0.25f, .w = 1.25f }, "sample3DMain"), unormValue(kBlack));
    checkSample(oracle.sample(volumeView, borderV, { .u = 0.25f, .v = 1.25f, .w = 0.25f }, "sample3DMain"), unormValue(kWhite));
}

TEST_CASE("minLod and maxLod clamp explicit levels of detail", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit);
    const Texture texture = solidMipTexture(kit.device);
    const ViewIndex view = requireValue(kit.device.createView(texture, {}));
    const SamplerIndex clamped = oracle.sampler(SamplerDesc{ .mipFilter = SamplerFilter::Nearest, .minLod = 1.0f, .maxLod = 2.0f });
    const SamplerIndex noUpperClamp = oracle.sampler(SamplerDesc{ .mipFilter = SamplerFilter::Nearest, .minLod = 1.0f });

    checkSample(oracle.sample(view, clamped, { .level = 0.0f }), unormValue(kMipColors[1]));
    checkSample(oracle.sample(view, clamped, { .level = 3.0f }), unormValue(kMipColors[2]));
    checkSample(oracle.sample(view, noUpperClamp, { .level = 3.0f }), unormValue(kMipColors[3]));
}

TEST_CASE("sampler levels count from the first mip of a view", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit);
    const Texture texture = solidMipTexture(kit.device);
    const ViewIndex view = requireValue(kit.device.createView(texture, TextureViewDesc{ .range = { .baseMip = 1, .mipCount = 3 } }));
    const SamplerIndex unclamped = oracle.sampler(SamplerDesc{ .mipFilter = SamplerFilter::Nearest });
    const SamplerIndex clamped = oracle.sampler(SamplerDesc{ .mipFilter = SamplerFilter::Nearest, .minLod = 1.0f });
    const SamplerIndex fractionalClamp = oracle.sampler(SamplerDesc{ .mipFilter = SamplerFilter::Linear, .minLod = 0.25f, .maxLod = 0.75f });

    checkSample(oracle.sample(view, unclamped), unormValue(kMipColors[1]));
    checkSample(oracle.sample(view, clamped), unormValue(kMipColors[2]));
    // Level 1 of the view names texture mip 2 with the default sampler as well.
    checkSample(oracle.sample(view, oracle.sampler({}), { .level = 1.0f }), unormValue(kMipColors[2]));

    // The green and blue blends detect truncation of either fractional clamp to a whole mip.
    constexpr Float4 kMipBlendTolerance{ kHalfCodeTolerance, kLinearTolerance, kLinearTolerance, kHalfCodeTolerance };
    checkSample(oracle.sample(view, fractionalClamp, { .level = 0.0f }), { 0.0f, 0.75f, 0.25f, 1.0f }, kMipBlendTolerance);
    checkSample(oracle.sample(view, fractionalClamp, { .level = 2.0f }), { 0.0f, 0.25f, 0.75f, 1.0f }, kMipBlendTolerance);
}

TEST_CASE("nearest sampling returns each border color outside the texture", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit);
    const Texture texture = sampledTexture(kit.device, { 1, 1, 1 }, std::array{ texelData(std::span{ &kRed, 1 }, 1) });
    const ViewIndex view = requireValue(kit.device.createView(texture, {}));
    constexpr SampleRoot kOutside{ .u = -0.25f };
    SamplerDesc desc{ .filter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToBorder };

    checkSample(oracle.sample(view, oracle.sampler(desc), kOutside), { 0.0f, 0.0f, 0.0f, 0.0f });
    desc.border = SamplerBorder::OpaqueBlack;
    checkSample(oracle.sample(view, oracle.sampler(desc), kOutside), unormValue(kBlack));
    desc.border = SamplerBorder::OpaqueWhite;
    checkSample(oracle.sample(view, oracle.sampler(desc), kOutside), unormValue(kWhite));
    desc.address = SamplerAddress::ClampToEdge;
    desc.border = SamplerBorder::TransparentBlack;
    checkSample(oracle.sample(view, oracle.sampler(desc), kOutside), unormValue(kRed));
}

TEST_CASE("nearest border sampling fills missing components as a texel does", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit);
    constexpr uint8_t kRedCode = 64;
    const std::array initial{ TextureData{ .bytes = std::as_bytes(std::span{ &kRedCode, 1 }), .bytesPerRow = sizeof(kRedCode) } };
    const Texture texture = sampledTexture(kit.device, { 1, 1, 1 }, initial, TextureType::Tex2D, Format::R8Unorm);
    const ViewIndex view = requireValue(kit.device.createView(texture, {}));
    const SamplerIndex sampler =
        oracle.sampler(SamplerDesc{ .filter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToBorder, .border = SamplerBorder::OpaqueWhite });

    // The border color supplies the components present in the view's format. Missing components read as they do from
    // any texel of that format, with zero for green and blue and one for alpha.
    checkSample(oracle.sample(view, sampler, { .u = -0.25f, .v = 0.5f, .level = 0.0f }), { 1.0f, 0.0f, 0.0f, 1.0f });
    checkSample(oracle.sample(view, sampler, { .u = 0.5f, .v = 0.5f, .level = 0.0f }), { kRedCode * kUnormStep, 0.0f, 0.0f, 1.0f });

    const SamplerIndex transparentBlackSampler =
        oracle.sampler(SamplerDesc{ .filter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToBorder, .border = SamplerBorder::TransparentBlack });
    // The transparent-black probe distinguishes the format's alpha of one from the border's zero.
    // In the opaque-white probe, both alpha values are one.
    checkSample(oracle.sample(view, transparentBlackSampler, { .u = -0.25f, .v = 0.5f, .level = 0.0f }), { 0.0f, 0.0f, 0.0f, 1.0f });
}

TEST_CASE("linear sampling blends the border with the edge texel", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit);
    constexpr Texel kTransparentWhite{ 255, 255, 255, 0 };
    const Texture texture = sampledTexture(kit.device, { 1, 1, 1 }, std::array{ texelData(std::span{ &kTransparentWhite, 1 }, 1) });
    const ViewIndex view = requireValue(kit.device.createView(texture, {}));
    const SamplerIndex sampler =
        oracle.sampler(SamplerDesc{ .filter = SamplerFilter::Linear, .address = SamplerAddress::ClampToBorder, .border = SamplerBorder::OpaqueBlack });

    constexpr Float4 kBorderBlendTolerance{ kLinearTolerance, kLinearTolerance, kLinearTolerance, kLinearTolerance };
    // At u = -1/4 the transparent white texel has weight 1/4 and the opaque black border has weight 3/4.
    checkSample(oracle.sample(view, sampler, { .u = -0.25f }), { 0.25f, 0.25f, 0.25f, 0.75f }, kBorderBlendTolerance);
    // At u = 1/4 the texel has weight 3/4 and the border has weight 1/4.
    checkSample(oracle.sample(view, sampler, { .u = 0.25f }), { 0.75f, 0.75f, 0.75f, 0.25f }, kBorderBlendTolerance);
}

TEST_CASE("a 1.0 SamplerDesc keeps linear filtering and clamps on every axis", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit);
    const SamplerIndex sampler = oracle.sampler(SamplerDesc{ .filter = SamplerFilter::Linear, .address = SamplerAddress::ClampToEdge });
    const Texture texture = filterTexture(kit.device);
    const ViewIndex view = requireValue(kit.device.createView(texture, {}));
    const Texture volume = sampledTexture(kit.device, { 2, 2, 2 }, std::array{ texelData(kAxisTexels, 2, 2) }, TextureType::Tex3D);
    const ViewIndex volumeView = requireValue(kit.device.createView(volume, TextureViewDesc{ .type = TextureType::Tex3D }));

    const Texel sampledTexel = oracle.sampleFragment(view, sampler, 8);
    CHECK(sampledTexel == kThreeQuarterRed);
    checkSample(oracle.sample(view, sampler, { .u = 0.625f, .level = 1.0f }), unormValue(kThreeQuarterGreen), kGreenBlendTolerance);

    // Clamp selects texel (1, 0, 1). Repeat and MirrorRepeat would each select the opposite end on any axis.
    checkSample(oracle.sample(volumeView, sampler, { .u = 2.25f, .v = -1.25f, .w = 2.25f }, "sample3DMain"), { 1.0f, 0.0f, 1.0f, 1.0f });
}
