//----------------------------------------------------------------------------------------------------------------------
/// @file ColorReadConformanceTests.cpp
/// @brief Observes in-pass color attachment reads on a GPU across draws, targets, helpers, rounds, formats and passes.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/FormatFloor.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kEdge = 8;
    constexpr uint32_t kPixels = kEdge * kEdge;
    constexpr uint64_t kOutputBytes = uint64_t{ kPixels } * 4u * sizeof(float);
    constexpr Viewport kViewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) };
    constexpr Rect2D kArea{ 0, 0, kEdge, kEdge };
    constexpr Extent3D kExtent{ kEdge, kEdge, 1 };

    using Float4 = std::array<float, 4>;
    using Half4 = std::array<uint16_t, 4>;

    struct ColorRoot
    {
        Float4 color;
    };
    static_assert(sizeof(ColorRoot) == 16);
    static_assert(std::is_trivially_copyable_v<ColorRoot>);
    static_assert(std::is_standard_layout_v<ColorRoot>);

    struct PixelColorRoot
    {
        uint32_t edge;
        uint32_t seed;
        uint32_t pad0 = 0;
        uint32_t pad1 = 0;
    };
    static_assert(sizeof(PixelColorRoot) == 16);
    static_assert(offsetof(PixelColorRoot, edge) == 0);
    static_assert(offsetof(PixelColorRoot, seed) == 4);
    static_assert(std::is_trivially_copyable_v<PixelColorRoot>);
    static_assert(std::is_standard_layout_v<PixelColorRoot>);

    struct ReadStoreRoot
    {
        Addr destination;
        uint32_t edge;
        uint32_t pad = 0;
    };
    static_assert(sizeof(ReadStoreRoot) == 16);
    static_assert(offsetof(ReadStoreRoot, destination) == 0);
    static_assert(offsetof(ReadStoreRoot, edge) == 8);
    static_assert(std::is_trivially_copyable_v<ReadStoreRoot>);
    static_assert(std::is_standard_layout_v<ReadStoreRoot>);

    struct SampleRoot
    {
        uint32_t view;
        uint32_t sampler;
        uint32_t edge;
        uint32_t pad = 0;
    };
    static_assert(sizeof(SampleRoot) == 16);
    static_assert(offsetof(SampleRoot, view) == 0);
    static_assert(offsetof(SampleRoot, sampler) == 4);
    static_assert(offsetof(SampleRoot, edge) == 8);
    static_assert(std::is_trivially_copyable_v<SampleRoot>);
    static_assert(std::is_standard_layout_v<SampleRoot>);

    // Destroys created objects in dependency order while the kit's frame is still open.
    struct ColorReadObjects
    {
        Device device;
        ShaderLibrary library{};
        std::vector<Pipeline> pipelines;
        std::vector<ViewIndex> views;
        std::vector<SamplerIndex> samplers;
        std::vector<Texture> textures;

        explicit ColorReadObjects(Device owner) : device(owner)
        {
        }

        ColorReadObjects(const ColorReadObjects&) = delete;
        ColorReadObjects& operator=(const ColorReadObjects&) = delete;

        ~ColorReadObjects()
        {
            for (const Pipeline pipeline : pipelines)
            {
                device.destroy(pipeline);
            }
            if (library.bits != 0)
            {
                device.destroy(library);
            }
            for (const ViewIndex view : views)
            {
                device.destroy(view);
            }
            for (const SamplerIndex sampler : samplers)
            {
                device.destroy(sampler);
            }
            for (const Texture texture : textures)
            {
                device.destroy(texture);
            }
        }

        ShaderLibrary loadOracle()
        {
            library = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("ColorReadOracle"), "ColorReadOracle"), "shader library");
            return library;
        }

        Pipeline pipeline(std::string_view fragment, std::span<const ColorTarget> targets, std::string_view label)
        {
            const Pipeline created = test::requireCreated(
                device.createPipeline(
                    GraphicsPipelineDesc{ .vertex = { library, "fullscreenVertexMain" }, .fragment = { library, fragment }, .colors = targets, .label = label }
                ),
                "graphics pipeline"
            );
            pipelines.push_back(created);
            return created;
        }

        Texture texture(Format format, TextureUsage usage, std::string_view label)
        {
            const Texture created =
                test::requireCreated(device.createTexture(TextureDesc{ .format = format, .extent = kExtent, .usage = usage, .label = label }), "texture");
            textures.push_back(created);
            return created;
        }

        ViewIndex sampledView(Texture target)
        {
            const ViewIndex created = test::requireCreated(device.createView(target, TextureViewDesc{ .usage = TextureUsage::Sampled }), "sampled view");
            views.push_back(created);
            return created;
        }

        SamplerIndex nearestSampler()
        {
            const SamplerIndex created = test::requireCreated(
                device.createSampler(
                    SamplerDesc{ .filter = SamplerFilter::Nearest,
                                 .mipFilter = SamplerFilter::Nearest,
                                 .address = SamplerAddress::ClampToEdge,
                                 .label = "test.colorRead.nearest",
                                 .magFilter = SamplerFilter::Nearest,
                                 .addressV = SamplerAddress::ClampToEdge,
                                 .addressW = SamplerAddress::ClampToEdge }
                ),
                "nearest sampler"
            );
            samplers.push_back(created);
            return created;
        }
    };

    void requireColorAttachmentRead(Device device)
    {
        if (!device.capabilities().colorAttachmentRead)
        {
            SKIP("the device reports no colorAttachmentRead");
        }
    }

    // Matches pixelColor in ColorReadOracle.slang: exact multiples of 1/256 in [1/256, 255/256].
    Float4 pixelColor(uint32_t x, uint32_t y, uint32_t edge, uint32_t seed)
    {
        const uint32_t base = y * edge + x + seed;
        const uint32_t r = ((base * 37u + 17u) % 255u) + 1u;
        const uint32_t g = ((base * 73u + 53u) % 255u) + 1u;
        const uint32_t b = ((base * 131u + 97u) % 255u) + 1u;
        const uint32_t a = ((base * 29u + 211u) % 255u) + 1u;
        constexpr float kScale = 1.0f / 256.0f;
        return { static_cast<float>(r) * kScale, static_cast<float>(g) * kScale, static_cast<float>(b) * kScale, static_cast<float>(a) * kScale };
    }

    std::vector<Float4> pixelGrid(uint32_t seed)
    {
        std::vector<Float4> grid;
        grid.reserve(kPixels);
        for (uint32_t y = 0; y < kEdge; ++y)
        {
            for (uint32_t x = 0; x < kEdge; ++x)
            {
                grid.push_back(pixelColor(x, y, kEdge, seed));
            }
        }
        return grid;
    }

    std::vector<Float4> constantGrid(const Float4& color)
    {
        return std::vector<Float4>(kPixels, color);
    }

    // `value` is zero or a normal half-precision value held exactly.
    uint16_t halfOf(float value)
    {
        if (value == 0.0f)
        {
            return 0;
        }
        const auto bits = std::bit_cast<uint32_t>(value);
        const uint32_t sign = (bits >> 16) & 0x8000u;
        const auto exponent = static_cast<uint32_t>(static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15);
        return static_cast<uint16_t>(sign | (exponent << 10) | ((bits >> 13) & 0x3FFu));
    }

    // IEC 61966-2-1.
    float decodeSrgb(float value)
    {
        const double encoded = value;
        return static_cast<float>(encoded <= 0.04045 ? encoded / 12.92 : std::pow((encoded + 0.055) / 1.055, 2.4));
    }

    // IEC 61966-2-1.
    double encodeSrgb(double value)
    {
        return value <= 0.0031308 ? value * 12.92 : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
    }

    constexpr float unorm16(uint32_t code)
    {
        return static_cast<float>(code) / 65535.0f;
    }

    std::array<uint16_t, 2> unorm16Codes(float value)
    {
        const double scaled = static_cast<double>(value) * 65535.0;
        return { static_cast<uint16_t>(std::floor(scaled)), static_cast<uint16_t>(std::ceil(scaled)) };
    }

    std::vector<std::byte> sentinelFloat4Bytes(size_t count)
    {
        const std::vector<Float4> sentinels(count, Float4{ -1.0f, -2.0f, -3.0f, -4.0f });
        std::vector<std::byte> bytes(sentinels.size() * sizeof(Float4));
        std::memcpy(bytes.data(), sentinels.data(), bytes.size());
        return bytes;
    }

    std::vector<Float4> readFloat4s(test::GpuKit& kit, Buffer buffer, size_t count)
    {
        const std::vector<std::byte> bytes = kit.readBuffer(buffer);
        REQUIRE(bytes.size() == count * sizeof(Float4));
        std::vector<Float4> values(count);
        std::memcpy(values.data(), bytes.data(), bytes.size());
        return values;
    }

    void checkFloat4Exact(std::span<const Float4> actual, std::span<const Float4> expected)
    {
        REQUIRE(actual.size() == expected.size());
        std::string diff;
        uint32_t found = 0;
        for (size_t i = 0; i < expected.size(); ++i)
        {
            const auto actualBits = std::bit_cast<std::array<uint32_t, 4>>(actual[i]);
            const auto expectedBits = std::bit_cast<std::array<uint32_t, 4>>(expected[i]);
            if (actualBits == expectedBits)
            {
                continue;
            }
            if (++found <= 8)
            {
                diff += std::format(
                    "({}, {}): ({}, {}, {}, {}), expected ({}, {}, {}, {})\n",
                    i % kEdge,
                    i / kEdge,
                    actual[i][0],
                    actual[i][1],
                    actual[i][2],
                    actual[i][3],
                    expected[i][0],
                    expected[i][1],
                    expected[i][2],
                    expected[i][3]
                );
            }
        }
        if (found > 0)
        {
            diff += std::format("{} pixels differ", found);
        }
        INFO(diff);
        CHECK(diff.empty());
    }

    void checkRgba16FloatExact(std::span<const std::byte> bytes, std::span<const Float4> expected)
    {
        REQUIRE(bytes.size() == expected.size() * sizeof(Half4));
        std::string diff;
        uint32_t found = 0;
        for (size_t i = 0; i < expected.size(); ++i)
        {
            Half4 actualHalf{};
            std::memcpy(actualHalf.data(), bytes.data() + i * sizeof(Half4), sizeof(Half4));
            const Half4 expectedHalf{ halfOf(expected[i][0]), halfOf(expected[i][1]), halfOf(expected[i][2]), halfOf(expected[i][3]) };
            if (std::memcmp(actualHalf.data(), expectedHalf.data(), sizeof(Half4)) == 0)
            {
                continue;
            }
            if (++found <= 8)
            {
                diff += std::format(
                    "({}, {}): {:04x} {:04x} {:04x} {:04x}, expected {:04x} {:04x} {:04x} {:04x}\n",
                    i % kEdge,
                    i / kEdge,
                    actualHalf[0],
                    actualHalf[1],
                    actualHalf[2],
                    actualHalf[3],
                    expectedHalf[0],
                    expectedHalf[1],
                    expectedHalf[2],
                    expectedHalf[3]
                );
            }
        }
        if (found > 0)
        {
            diff += std::format("{} pixels differ", found);
        }
        INFO(diff);
        CHECK(diff.empty());
    }

    void setFullArea(CommandList list)
    {
        list.setViewport(kViewport);
        list.setScissor(kArea);
    }

    void declareFragmentWrite(CommandList list, Buffer buffer, uint64_t size, uint64_t offset = 0)
    {
        const std::array accesses{ ResourceAccess{
            .buffer = buffer, .offset = offset, .size = size, .stage = Stage::FragmentShader, .access = Access::ShaderWrite } };
        list.declareAccess(accesses);
    }

    void bufferToCopy(CommandList list, Buffer buffer, uint64_t size)
    {
        const std::array barriers{ BufferBarrier{ .buffer = buffer,
                                                  .size = size,
                                                  .srcStage = Stage::FragmentShader,
                                                  .srcAccess = Access::ShaderWrite,
                                                  .dstStage = Stage::Copy,
                                                  .dstAccess = Access::CopyRead } };
        list.barrier({}, barriers);
    }

    struct FormatSpec
    {
        Format format;
        std::string_view name;
        uint32_t channels;
        bool srgb;
        std::array<uint32_t, 4> maxCode; // 0 for floating-point channels.
        Float4 written;                  // Linear value passed to writeColorFragmentMain.
        Float4 stored;                   // Stored value before sRGB decoding.
    };

    std::vector<FormatSpec> readableFormats()
    {
        constexpr std::array<uint32_t, 4> kUnorm8{ 255, 255, 255, 255 };
        constexpr std::array<uint32_t, 4> kUnorm16{ 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF };
        constexpr std::array<uint32_t, 4> kFloat{ 0, 0, 0, 0 };

        constexpr Float4 kRgba8{ 1.0f / 3.0f, 0.0f, 2.0f / 3.0f, 1.0f / 3.0f };
        constexpr Float4 kSrgbStored{ 1.0f / 3.0f, 2.0f / 3.0f, 1.0f, 2.0f / 3.0f };
        const Float4 kSrgbWritten{ decodeSrgb(kSrgbStored[0]), decodeSrgb(kSrgbStored[1]), decodeSrgb(kSrgbStored[2]), kSrgbStored[3] };
        constexpr Float4 kHalf4{ 0.25f, -1.5f, 3.0f, 0.5f };
        constexpr Float4 kHalf2{ 0.25f, -1.5f, 0.0f, 0.0f };
        constexpr Float4 kHalf1{ -1.5f, 0.0f, 0.0f, 0.0f };
        constexpr Float4 kFloat4{ 0.375f, -2.25f, 5.5f, 0.125f };
        constexpr Float4 kFloat2{ 0.375f, -2.25f, 0.0f, 0.0f };
        constexpr Float4 kFloat1{ 0.375f, 0.0f, 0.0f, 0.0f };
        constexpr Float4 kRgb10A2{ 1.0f / 3.0f, 2.0f / 3.0f, 1.0f, 1.0f / 3.0f };
        constexpr Float4 kRg8{ 1.0f / 3.0f, 2.0f / 3.0f, 0.0f, 0.0f };
        constexpr Float4 kR8{ 2.0f / 3.0f, 0.0f, 0.0f, 0.0f };
        constexpr Float4 kRg11B10{ 0.25f, 1.5f, 0.75f, 0.0f };
        constexpr Float4 kR16Unorm{ unorm16(0x1235), 0.0f, 0.0f, 0.0f };
        constexpr Float4 kRg16Unorm{ unorm16(0x1235), unorm16(0x8ACF), 0.0f, 0.0f };
        constexpr Float4 kRgba16Unorm{ unorm16(0x1235), unorm16(0x2469), unorm16(0x369D), unorm16(0x4827) };

        return {
            { Format::BGRA8Unorm, "BGRA8Unorm", 4, false, kUnorm8, kRgba8, kRgba8 },
            { Format::RGBA8Unorm, "RGBA8Unorm", 4, false, kUnorm8, kRgba8, kRgba8 },
            { Format::RGBA8Unorm_sRGB, "RGBA8Unorm_sRGB", 4, true, kUnorm8, kSrgbWritten, kSrgbStored },
            { Format::RGBA16Float, "RGBA16Float", 4, false, kFloat, kHalf4, kHalf4 },
            { Format::RG16Float, "RG16Float", 2, false, kFloat, kHalf2, kHalf2 },
            { Format::R8Unorm, "R8Unorm", 1, false, { 255, 0, 0, 0 }, kR8, kR8 },
            { Format::R16Float, "R16Float", 1, false, kFloat, kHalf1, kHalf1 },
            { Format::R32Float, "R32Float", 1, false, kFloat, kFloat1, kFloat1 },
            { Format::RGB10A2Unorm, "RGB10A2Unorm", 4, false, { 1023, 1023, 1023, 3 }, kRgb10A2, kRgb10A2 },
            { Format::RG8Unorm, "RG8Unorm", 2, false, { 255, 255, 0, 0 }, kRg8, kRg8 },
            { Format::R16Unorm, "R16Unorm", 1, false, { 0xFFFF, 0, 0, 0 }, kR16Unorm, kR16Unorm },
            { Format::RG16Unorm, "RG16Unorm", 2, false, { 0xFFFF, 0xFFFF, 0, 0 }, kRg16Unorm, kRg16Unorm },
            { Format::RGBA16Unorm, "RGBA16Unorm", 4, false, kUnorm16, kRgba16Unorm, kRgba16Unorm },
            { Format::RG32Float, "RG32Float", 2, false, kFloat, kFloat2, kFloat2 },
            { Format::RGBA32Float, "RGBA32Float", 4, false, kFloat, kFloat4, kFloat4 },
            { Format::RG11B10Float, "RG11B10Float", 3, false, kFloat, kRg11B10, kRg11B10 },
        };
    }

    bool floorGuaranteesColor(Format format)
    {
        return std::ranges::any_of(test::kFloor, [&](const test::FloorRow& row) { return row.format == format && row.color == test::Cell::Yes; });
    }
} // namespace

TEST_CASE("a read after a color read barrier observes each pixel written in the same pass", "[conformance][colorread]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireColorAttachmentRead(kit.device);
    ColorReadObjects objects{ kit.device };
    objects.loadOracle();

    const std::array writeTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All } };
    const std::array readTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None } };
    const Pipeline writer = objects.pipeline("writePixelColorFragmentMain", writeTargets, "test.colorRead.writer");
    const Pipeline reader = objects.pipeline("readStoreFragmentMain", readTargets, "test.colorRead.readStore");
    const Texture target = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.target");
    const Buffer output = kit.buffer(kOutputBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelFloat4Bytes(kPixels));

    CommandList list = kit.list(QueueType::Graphics, "test.colorRead.perPixel");
    test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = true } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "test.colorRead.perPixel" });
    setFullArea(list);
    list.setPipeline(writer);
    list.pushRoot(PixelColorRoot{ .edge = kEdge, .seed = 0 });
    list.draw(3);
    list.colorReadBarrier();
    list.setPipeline(reader);
    list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(output), .edge = kEdge });
    declareFragmentWrite(list, output, kOutputBytes);
    list.draw(3);
    list.endRenderPass();
    bufferToCopy(list, output, kOutputBytes);
    test::transition(list, target, Layout::AttachmentRead, Layout::CopySrc);
    kit.run(std::array{ list });

    const std::vector<Float4> expected = pixelGrid(0);
    checkFloat4Exact(readFloat4s(kit, output, kPixels), expected);
    checkRgba16FloatExact(kit.readTexture(target, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), expected);
}

TEST_CASE("a draw reads attachments 0 and 1, sums them into attachment 2, and leaves 0 and 1 unchanged", "[conformance][colorread]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireColorAttachmentRead(kit.device);
    ColorReadObjects objects{ kit.device };
    objects.loadOracle();

    const std::array write0Targets{
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
    };
    const std::array write1Targets{
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
    };
    const std::array readTargets{
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All },
    };
    const Pipeline writer0 = objects.pipeline("writePixelColorFragmentMain", write0Targets, "test.colorRead.write0");
    const Pipeline writer1 = objects.pipeline("writePixelColorTarget1FragmentMain", write1Targets, "test.colorRead.write1");
    const Pipeline reader = objects.pipeline("readTwoWriteTarget2FragmentMain", readTargets, "test.colorRead.readTwo");
    const Texture target0 = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.target0");
    const Texture target1 = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.target1");
    const Texture target2 = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget, "test.colorRead.target2");

    CommandList list = kit.list(QueueType::Graphics, "test.colorRead.sum");
    test::transition(list, target0, Layout::Undefined, Layout::AttachmentRead);
    test::transition(list, target1, Layout::Undefined, Layout::AttachmentRead);
    test::transition(list, target2, Layout::Undefined, Layout::ColorAttachment);
    const std::array colors{
        ColorAttachment{ .texture = target0, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = true },
        ColorAttachment{ .texture = target1, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = true },
        ColorAttachment{ .texture = target2, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = false },
    };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "test.colorRead.sum" });
    setFullArea(list);
    list.setPipeline(writer0);
    list.pushRoot(PixelColorRoot{ .edge = kEdge, .seed = 0 });
    list.draw(3);
    list.setPipeline(writer1);
    list.pushRoot(PixelColorRoot{ .edge = kEdge, .seed = 17 });
    list.draw(3);
    list.colorReadBarrier();
    list.setPipeline(reader);
    list.draw(3);
    list.endRenderPass();
    test::transition(list, target0, Layout::AttachmentRead, Layout::CopySrc);
    test::transition(list, target1, Layout::AttachmentRead, Layout::CopySrc);
    test::transition(list, target2, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    const std::vector<Float4> expected0 = pixelGrid(0);
    const std::vector<Float4> expected1 = pixelGrid(17);
    std::vector<Float4> expected2(kPixels);
    for (size_t i = 0; i < kPixels; ++i)
    {
        for (size_t c = 0; c < 4; ++c)
        {
            expected2[i][c] = expected0[i][c] + expected1[i][c];
        }
    }
    checkRgba16FloatExact(kit.readTexture(target0, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), expected0);
    checkRgba16FloatExact(kit.readTexture(target1, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), expected1);
    checkRgba16FloatExact(kit.readTexture(target2, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), expected2);
}

TEST_CASE("a color attachment read through an inlined helper matches a direct read", "[conformance][colorread]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireColorAttachmentRead(kit.device);
    ColorReadObjects objects{ kit.device };
    objects.loadOracle();

    const std::array writeTargets{
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
    };
    const std::array helperTargets{
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All },
    };
    const std::array storeTargets{
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
    };
    const Pipeline writer = objects.pipeline("writePixelColorFragmentMain", writeTargets, "test.colorRead.writer");
    const Pipeline helper = objects.pipeline("readHelperFragmentMain", helperTargets, "test.colorRead.helper");
    const Pipeline direct = objects.pipeline("readStoreFragmentMain", storeTargets, "test.colorRead.direct");
    const Texture target0 = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.target0");
    const Texture target1 = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget, "test.colorRead.target1");
    const Buffer output = kit.buffer(kOutputBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelFloat4Bytes(kPixels));

    CommandList list = kit.list(QueueType::Graphics, "test.colorRead.helper");
    test::transition(list, target0, Layout::Undefined, Layout::AttachmentRead);
    test::transition(list, target1, Layout::Undefined, Layout::ColorAttachment);
    const std::array colors{
        ColorAttachment{ .texture = target0, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = true },
        ColorAttachment{ .texture = target1, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = false },
    };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "test.colorRead.helper" });
    setFullArea(list);
    list.setPipeline(writer);
    list.pushRoot(PixelColorRoot{ .edge = kEdge, .seed = 3 });
    list.draw(3);
    list.colorReadBarrier();
    list.setPipeline(helper);
    list.draw(3);
    list.setPipeline(direct);
    list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(output), .edge = kEdge });
    declareFragmentWrite(list, output, kOutputBytes);
    list.draw(3);
    list.endRenderPass();
    bufferToCopy(list, output, kOutputBytes);
    test::transition(list, target1, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    const std::vector<Float4> expected = pixelGrid(3);
    const std::vector<Float4> directValues = readFloat4s(kit, output, kPixels);
    const std::vector<std::byte> helperBytes = kit.readTexture(target1, TextureRegion{ .extent = kExtent }, Format::RGBA16Float);
    checkFloat4Exact(directValues, expected);
    checkRgba16FloatExact(helperBytes, directValues);
}

TEST_CASE("a fragment entry that ignores its color attachment read draws its constant", "[conformance][colorread]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireColorAttachmentRead(kit.device);
    ColorReadObjects objects{ kit.device };
    objects.loadOracle();

    const std::array targets{
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All },
    };
    const Pipeline ignored = objects.pipeline("readIgnoreFragmentMain", targets, "test.colorRead.ignore");
    const Texture target0 = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.target0");
    const Texture target1 = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget, "test.colorRead.target1");

    constexpr ClearColor kTarget0Clear{ 0.875f, 0.125f, 0.5f, 0.25f };
    constexpr Float4 kTarget0Expected{ 0.875f, 0.125f, 0.5f, 0.25f };
    // Matches the constant returned by readIgnoreFragmentMain in ColorReadOracle.slang.
    constexpr Float4 kConstant{ 0.25f, 0.5f, 0.75f, 1.0f };

    CommandList list = kit.list(QueueType::Graphics, "test.colorRead.ignore");
    test::transition(list, target0, Layout::Undefined, Layout::AttachmentRead);
    test::transition(list, target1, Layout::Undefined, Layout::ColorAttachment);
    const std::array colors{
        ColorAttachment{ .texture = target0, .load = LoadOp::Clear, .store = StoreOp::Store, .clear = kTarget0Clear, .readInPass = true },
        ColorAttachment{ .texture = target1, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = false },
    };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "test.colorRead.ignore" });
    setFullArea(list);
    list.colorReadBarrier();
    list.setPipeline(ignored);
    list.draw(3);
    list.endRenderPass();
    test::transition(list, target0, Layout::AttachmentRead, Layout::CopySrc);
    test::transition(list, target1, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    checkRgba16FloatExact(kit.readTexture(target0, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), constantGrid(kTarget0Expected));
    checkRgba16FloatExact(kit.readTexture(target1, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), constantGrid(kConstant));
}

TEST_CASE("repeated write, barrier and read rounds in one pass each observe the previous write", "[conformance][colorread]")
{
    test::requireGpu();
    constexpr uint32_t kRounds = 4;
    test::GpuKit kit;
    requireColorAttachmentRead(kit.device);
    ColorReadObjects objects{ kit.device };
    objects.loadOracle();

    const std::array writeTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All } };
    const std::array readTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None } };
    const Pipeline writer = objects.pipeline("writePixelColorFragmentMain", writeTargets, "test.colorRead.writer");
    const Pipeline reader = objects.pipeline("readStoreFragmentMain", readTargets, "test.colorRead.readStore");
    const Texture target = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.target");
    const uint64_t totalBytes = uint64_t{ kRounds } * kOutputBytes;
    const Buffer output = kit.buffer(totalBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelFloat4Bytes(size_t{ kRounds } * kPixels));

    CommandList list = kit.list(QueueType::Graphics, "test.colorRead.rounds");
    test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = true } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "test.colorRead.rounds" });
    setFullArea(list);
    for (uint32_t round = 0; round < kRounds; ++round)
    {
        if (round > 0)
        {
            list.colorReadBarrier();
        }
        list.setPipeline(writer);
        list.pushRoot(PixelColorRoot{ .edge = kEdge, .seed = round * 31u });
        list.draw(3);
        list.colorReadBarrier();
        const uint64_t offset = uint64_t{ round } * kOutputBytes;
        list.setPipeline(reader);
        list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(output, offset), .edge = kEdge });
        declareFragmentWrite(list, output, kOutputBytes, offset);
        list.draw(3);
    }
    list.endRenderPass();
    bufferToCopy(list, output, totalBytes);
    test::transition(list, target, Layout::AttachmentRead, Layout::CopySrc);
    kit.run(std::array{ list });

    const std::vector<Float4> observed = readFloat4s(kit, output, size_t{ kRounds } * kPixels);
    for (uint32_t round = 0; round < kRounds; ++round)
    {
        CAPTURE(round);
        const std::span<const Float4> slice(observed.data() + size_t{ round } * kPixels, kPixels);
        checkFloat4Exact(slice, pixelGrid(round * 31u));
    }
    checkRgba16FloatExact(kit.readTexture(target, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), pixelGrid((kRounds - 1u) * 31u));
}

TEST_CASE("the first color attachment read in a pass observes the cleared or loaded contents", "[conformance][colorread]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireColorAttachmentRead(kit.device);
    ColorReadObjects objects{ kit.device };
    objects.loadOracle();

    const std::array writeTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All } };
    const std::array readTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None } };
    const Pipeline writer = objects.pipeline("writePixelColorFragmentMain", writeTargets, "test.colorRead.writer");
    const Pipeline reader = objects.pipeline("readStoreFragmentMain", readTargets, "test.colorRead.readStore");
    const Texture target = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.target");
    const Buffer output = kit.buffer(kOutputBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelFloat4Bytes(kPixels));

    CommandList list = kit.list(QueueType::Graphics, "test.colorRead.initial");
    SECTION("cleared at the start of the pass")
    {
        constexpr ClearColor kClear{ 0.125f, 0.375f, 0.625f, 0.875f };
        constexpr Float4 kExpected{ 0.125f, 0.375f, 0.625f, 0.875f };
        test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
        const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = StoreOp::Store, .clear = kClear, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "test.colorRead.cleared" });
        setFullArea(list);
        list.colorReadBarrier();
        list.setPipeline(reader);
        list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(output), .edge = kEdge });
        declareFragmentWrite(list, output, kOutputBytes);
        list.draw(3);
        list.endRenderPass();
        bufferToCopy(list, output, kOutputBytes);
        kit.run(std::array{ list });

        checkFloat4Exact(readFloat4s(kit, output, kPixels), constantGrid(kExpected));
    }
    SECTION("loaded at the start of the pass")
    {
        test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
        const std::array seedColors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = false } };
        list.beginRenderPass(RenderPassDesc{ .colors = seedColors, .area = kArea, .label = "test.colorRead.seed" });
        setFullArea(list);
        list.setPipeline(writer);
        list.pushRoot(PixelColorRoot{ .edge = kEdge, .seed = 5 });
        list.draw(3);
        list.endRenderPass();
        test::transition(list, target, Layout::ColorAttachment, Layout::AttachmentRead);
        const std::array loadColors{ ColorAttachment{ .texture = target, .load = LoadOp::Load, .store = StoreOp::Store, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = loadColors, .area = kArea, .label = "test.colorRead.loaded" });
        setFullArea(list);
        list.colorReadBarrier();
        list.setPipeline(reader);
        list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(output), .edge = kEdge });
        declareFragmentWrite(list, output, kOutputBytes);
        list.draw(3);
        list.endRenderPass();
        bufferToCopy(list, output, kOutputBytes);
        kit.run(std::array{ list });

        checkFloat4Exact(readFloat4s(kit, output, kPixels), pixelGrid(5));
    }
}

TEST_CASE("an attachment read in its pass can be sampled in a later pass", "[conformance][colorread]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireColorAttachmentRead(kit.device);
    ColorReadObjects objects{ kit.device };
    objects.loadOracle();

    const std::array writeTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All } };
    const std::array readTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None } };
    const Pipeline writer = objects.pipeline("writePixelColorFragmentMain", writeTargets, "test.colorRead.writer");
    const Pipeline reader = objects.pipeline("readStoreFragmentMain", readTargets, "test.colorRead.readStore");
    const Pipeline samplerPipe = objects.pipeline("sampleColorFragmentMain", writeTargets, "test.colorRead.sample");
    const Texture target =
        objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead | TextureUsage::Sampled, "test.colorRead.target");
    const Texture sampledOut = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget, "test.colorRead.sampledOut");
    const ViewIndex view = objects.sampledView(target);
    const SamplerIndex nearest = objects.nearestSampler();
    const Buffer output = kit.buffer(kOutputBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelFloat4Bytes(kPixels));

    CommandList list = kit.list(QueueType::Graphics, "test.colorRead.thenSample");
    test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
    const std::array firstColors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = true } };
    list.beginRenderPass(RenderPassDesc{ .colors = firstColors, .area = kArea, .label = "test.colorRead.first" });
    setFullArea(list);
    list.setPipeline(writer);
    list.pushRoot(PixelColorRoot{ .edge = kEdge, .seed = 11 });
    list.draw(3);
    list.colorReadBarrier();
    list.setPipeline(reader);
    list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(output), .edge = kEdge });
    declareFragmentWrite(list, output, kOutputBytes);
    list.draw(3);
    list.endRenderPass();

    bufferToCopy(list, output, kOutputBytes);
    test::transition(list, target, Layout::AttachmentRead, Layout::ShaderRead);
    test::transition(list, sampledOut, Layout::Undefined, Layout::ColorAttachment);

    const std::array secondColors{ ColorAttachment{ .texture = sampledOut, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = false } };
    list.beginRenderPass(RenderPassDesc{ .colors = secondColors, .area = kArea, .label = "test.colorRead.sample" });
    setFullArea(list);
    list.setPipeline(samplerPipe);
    list.pushRoot(SampleRoot{ .view = static_cast<uint32_t>(view), .sampler = static_cast<uint32_t>(nearest), .edge = kEdge });
    const std::array sampleAccess{ ResourceAccess{ .texture = target, .stage = Stage::FragmentShader, .access = Access::ShaderRead } };
    list.declareAccess(sampleAccess);
    list.draw(3);
    list.endRenderPass();
    test::transition(list, sampledOut, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    const std::vector<Float4> expected = pixelGrid(11);
    checkFloat4Exact(readFloat4s(kit, output, kPixels), expected);
    checkRgba16FloatExact(kit.readTexture(sampledOut, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), expected);
}

TEST_CASE("each format a pass may read is read back with every present, linear sRGB and missing channel", "[conformance][colorread]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireColorAttachmentRead(kit.device);
    const ShaderLibrary library =
        test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("ColorReadOracle"), "ColorReadOracle"), "shader library");
    struct LibraryGuard
    {
        Device device;
        ShaderLibrary library;
        ~LibraryGuard()
        {
            device.destroy(library);
        }
    } libraryGuard{ kit.device, library };

    const std::vector<FormatSpec> formats = readableFormats();
    uint32_t formatsRead = 0;
    for (const FormatSpec& spec : formats)
    {
        CAPTURE(spec.name);
        if (!kit.device.formatCapabilities(spec.format).colorAttachment)
        {
            CHECK_FALSE(floorGuaranteesColor(spec.format));
            INFO(spec.name << " is not reported as a color attachment on this device");
            continue;
        }

        ColorReadObjects iteration{ kit.device };
        const std::array writeTargets{ ColorTarget{ .format = spec.format, .writeMask = ColorWriteMask::All } };
        const std::array readTargets{ ColorTarget{ .format = spec.format, .writeMask = ColorWriteMask::None } };
        const Pipeline writer = test::requireCreated(
            kit.device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { library, "fullscreenVertexMain" },
                                      .fragment = { library, "writeColorFragmentMain" },
                                      .colors = writeTargets,
                                      .label = "test.colorRead.formatWriter" }
            ),
            "format writer pipeline"
        );
        iteration.pipelines.push_back(writer);
        const Pipeline reader = test::requireCreated(
            kit.device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { library, "fullscreenVertexMain" },
                                      .fragment = { library, "readStoreFragmentMain" },
                                      .colors = readTargets,
                                      .label = "test.colorRead.formatReader" }
            ),
            "format reader pipeline"
        );
        iteration.pipelines.push_back(reader);
        const Texture target = iteration.texture(spec.format, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.formatTarget");
        const Buffer output = kit.buffer(kOutputBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelFloat4Bytes(kPixels));

        CommandList list = kit.list(QueueType::Graphics, "test.colorRead.format");
        test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
        // Non-zero, non-unit clear so missing channels returning 0 or 1 cannot pass by matching the clear.
        constexpr ClearColor kClear{ 0.25f, 0.75f, 0.5f, 0.25f };
        const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = StoreOp::Store, .clear = kClear, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "test.colorRead.format" });
        setFullArea(list);
        list.setPipeline(writer);
        list.pushRoot(ColorRoot{ .color = spec.written });
        list.draw(3);
        list.colorReadBarrier();
        list.setPipeline(reader);
        list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(output), .edge = kEdge });
        declareFragmentWrite(list, output, kOutputBytes);
        list.draw(3);
        list.endRenderPass();
        bufferToCopy(list, output, kOutputBytes);
        kit.run(std::array{ list });

        const std::vector<Float4> observed = readFloat4s(kit, output, kPixels);
        ++formatsRead;
        for (uint32_t channel = 0; channel < 4; ++channel)
        {
            CAPTURE(channel);
            const bool missing = channel >= spec.channels;
            const bool srgbColor = !missing && spec.srgb && channel < 3;
            float expected = spec.stored[channel];
            if (missing)
            {
                expected = channel == 3 ? 1.0f : 0.0f;
            }
            else if (srgbColor)
            {
                expected = spec.written[channel];
            }
            const uint32_t expectedBits = std::bit_cast<uint32_t>(expected);

            std::string diff;
            uint32_t found = 0;
            for (size_t i = 0; i < kPixels; ++i)
            {
                const float actual = observed[i][channel];
                bool matches = false;
                if (missing)
                {
                    matches = std::bit_cast<uint32_t>(actual) == expectedBits;
                }
                else if (srgbColor)
                {
                    const double linear = actual;
                    matches = linear >= 0.0 && linear <= 1.0 && std::fabs(encodeSrgb(linear) - spec.stored[channel]) <= 0.5 / 255.0;
                }
                else if (spec.maxCode[channel] == 0)
                {
                    matches = std::bit_cast<uint32_t>(actual) == expectedBits;
                }
                else if (spec.maxCode[channel] == 0xFFFF)
                {
                    const auto [lower, upper] = unorm16Codes(spec.stored[channel]);
                    const double code = static_cast<double>(actual) * 65535.0;
                    matches = code >= lower - 0.5 && code <= upper + 0.5;
                }
                else
                {
                    matches = std::fabs(static_cast<double>(actual) - static_cast<double>(spec.stored[channel])) <= 0.5 / spec.maxCode[channel];
                }
                if (!matches && ++found <= 8)
                {
                    diff += std::format("({}, {}): {}, expected {}\n", i % kEdge, i / kEdge, actual, expected);
                }
            }
            if (found > 0)
            {
                diff += std::format("{} pixels differ", found);
            }
            INFO(diff);
            CHECK(diff.empty());
        }
    }
    INFO(std::format("{} formats read", formatsRead));
    CHECK(formatsRead > 0);
}

TEST_CASE("reading and non-reading pipelines alternate in one pass and separate passes read their own targets", "[conformance][colorread]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireColorAttachmentRead(kit.device);
    ColorReadObjects objects{ kit.device };
    objects.loadOracle();

    const std::array writeAbTargets{
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
    };
    const std::array storeAbTargets{
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
    };
    const std::array helperAbTargets{
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All },
    };
    const std::array writeCTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All } };
    const std::array storeCTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None } };

    const Pipeline writerAb = objects.pipeline("writePixelColorFragmentMain", writeAbTargets, "test.colorRead.writerAb");
    const Pipeline readStoreAb = objects.pipeline("readStoreFragmentMain", storeAbTargets, "test.colorRead.storeAb");
    const Pipeline readHelperAb = objects.pipeline("readHelperFragmentMain", helperAbTargets, "test.colorRead.helperAb");
    const Pipeline writerC = objects.pipeline("writePixelColorFragmentMain", writeCTargets, "test.colorRead.writerC");
    const Pipeline readStoreC = objects.pipeline("readStoreFragmentMain", storeCTargets, "test.colorRead.storeC");

    const Texture targetA = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.targetA");
    const Texture targetB = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget, "test.colorRead.targetB");
    const Texture targetC = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.targetC");
    const Buffer buf1 = kit.buffer(kOutputBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelFloat4Bytes(kPixels));
    const Buffer buf2 = kit.buffer(kOutputBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelFloat4Bytes(kPixels));
    const Buffer buf3 = kit.buffer(kOutputBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelFloat4Bytes(kPixels));

    CommandList list = kit.list(QueueType::Graphics, "test.colorRead.alternate");
    test::transition(list, targetA, Layout::Undefined, Layout::AttachmentRead);
    test::transition(list, targetB, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, targetC, Layout::Undefined, Layout::AttachmentRead);

    const std::array pass1Colors{
        ColorAttachment{ .texture = targetA, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = true },
        ColorAttachment{ .texture = targetB, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = false },
    };
    list.beginRenderPass(RenderPassDesc{ .colors = pass1Colors, .area = kArea, .label = "test.colorRead.pass1" });
    setFullArea(list);
    list.setPipeline(writerAb);
    list.pushRoot(PixelColorRoot{ .edge = kEdge, .seed = 1 });
    list.draw(3);
    list.colorReadBarrier();
    list.setPipeline(readStoreAb);
    list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(buf1), .edge = kEdge });
    declareFragmentWrite(list, buf1, kOutputBytes);
    list.draw(3);
    list.colorReadBarrier();
    list.setPipeline(writerAb);
    list.pushRoot(PixelColorRoot{ .edge = kEdge, .seed = 23 });
    list.draw(3);
    list.colorReadBarrier();
    list.setPipeline(readHelperAb);
    list.draw(3);
    list.colorReadBarrier();
    list.setPipeline(writerAb);
    list.pushRoot(PixelColorRoot{ .edge = kEdge, .seed = 47 });
    list.draw(3);
    list.colorReadBarrier();
    list.setPipeline(readStoreAb);
    list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(buf2), .edge = kEdge });
    declareFragmentWrite(list, buf2, kOutputBytes);
    list.draw(3);
    list.endRenderPass();

    const std::array pass2Colors{ ColorAttachment{ .texture = targetC, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = true } };
    list.beginRenderPass(RenderPassDesc{ .colors = pass2Colors, .area = kArea, .label = "test.colorRead.pass2" });
    setFullArea(list);
    list.setPipeline(writerC);
    list.pushRoot(PixelColorRoot{ .edge = kEdge, .seed = 89 });
    list.draw(3);
    list.colorReadBarrier();
    list.setPipeline(readStoreC);
    list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(buf3), .edge = kEdge });
    declareFragmentWrite(list, buf3, kOutputBytes);
    list.draw(3);
    list.endRenderPass();

    bufferToCopy(list, buf1, kOutputBytes);
    bufferToCopy(list, buf2, kOutputBytes);
    bufferToCopy(list, buf3, kOutputBytes);
    test::transition(list, targetA, Layout::AttachmentRead, Layout::CopySrc);
    test::transition(list, targetB, Layout::ColorAttachment, Layout::CopySrc);
    test::transition(list, targetC, Layout::AttachmentRead, Layout::CopySrc);
    kit.run(std::array{ list });

    checkFloat4Exact(readFloat4s(kit, buf1, kPixels), pixelGrid(1));
    checkRgba16FloatExact(kit.readTexture(targetB, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), pixelGrid(23));
    checkFloat4Exact(readFloat4s(kit, buf2, kPixels), pixelGrid(47));
    checkRgba16FloatExact(kit.readTexture(targetA, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), pixelGrid(47));
    checkFloat4Exact(readFloat4s(kit, buf3, kPixels), pixelGrid(89));
    checkRgba16FloatExact(kit.readTexture(targetC, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), pixelGrid(89));
}

TEST_CASE("four color attachments support asymmetric reads of indices 1 and 3 and a read of index 2", "[conformance][colorread]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireColorAttachmentRead(kit.device);
    ColorReadObjects objects{ kit.device };
    objects.loadOracle();

    const std::array seedTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All } };
    const std::array readTargets{
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
    };
    const Pipeline writer = objects.pipeline("writePixelColorFragmentMain", seedTargets, "test.colorRead.fourWriter");
    const Pipeline readOneAndThree = objects.pipeline("readOneAndThreeStoreFragmentMain", readTargets, "test.colorRead.readOneAndThree");
    const Pipeline readTwo = objects.pipeline("readTwoStoreFragmentMain", readTargets, "test.colorRead.readTwo");

    constexpr std::array<uint32_t, 4> kSeeds{ 0u, 64u, 128u, 192u };
    const std::array targets{
        objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.four0"),
        objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.four1"),
        objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.four2"),
        objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.four3"),
    };
    const Buffer outputOneAndThree = kit.buffer(kOutputBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelFloat4Bytes(kPixels));
    const Buffer outputTwo = kit.buffer(kOutputBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelFloat4Bytes(kPixels));

    CommandList list = kit.list(QueueType::Graphics, "test.colorRead.four");
    // Seed each attachment in its own pass so all four hold distinct per-pixel values exact in RGBA16Float.
    for (size_t i = 0; i < targets.size(); ++i)
    {
        test::transition(list, targets[i], Layout::Undefined, Layout::ColorAttachment);
        const std::array seedColors{ ColorAttachment{ .texture = targets[i], .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = false } };
        list.beginRenderPass(RenderPassDesc{ .colors = seedColors, .area = kArea, .label = "test.colorRead.fourSeed" });
        setFullArea(list);
        list.setPipeline(writer);
        list.pushRoot(PixelColorRoot{ .edge = kEdge, .seed = kSeeds[i] });
        list.draw(3);
        list.endRenderPass();
        test::transition(list, targets[i], Layout::ColorAttachment, Layout::AttachmentRead);
    }

    const std::array colors{
        ColorAttachment{ .texture = targets[0], .load = LoadOp::Load, .store = StoreOp::Store, .readInPass = true },
        ColorAttachment{ .texture = targets[1], .load = LoadOp::Load, .store = StoreOp::Store, .readInPass = true },
        ColorAttachment{ .texture = targets[2], .load = LoadOp::Load, .store = StoreOp::Store, .readInPass = true },
        ColorAttachment{ .texture = targets[3], .load = LoadOp::Load, .store = StoreOp::Store, .readInPass = true },
    };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "test.colorRead.fourRead" });
    setFullArea(list);
    list.colorReadBarrier();
    list.setPipeline(readOneAndThree);
    list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(outputOneAndThree), .edge = kEdge });
    declareFragmentWrite(list, outputOneAndThree, kOutputBytes);
    list.draw(3);
    list.setPipeline(readTwo);
    list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(outputTwo), .edge = kEdge });
    declareFragmentWrite(list, outputTwo, kOutputBytes);
    list.draw(3);
    list.endRenderPass();

    bufferToCopy(list, outputOneAndThree, kOutputBytes);
    bufferToCopy(list, outputTwo, kOutputBytes);
    for (const Texture target : targets)
    {
        test::transition(list, target, Layout::AttachmentRead, Layout::CopySrc);
    }
    kit.run(std::array{ list });

    const std::vector<Float4> expected0 = pixelGrid(kSeeds[0]);
    const std::vector<Float4> expected1 = pixelGrid(kSeeds[1]);
    const std::vector<Float4> expected2 = pixelGrid(kSeeds[2]);
    const std::vector<Float4> expected3 = pixelGrid(kSeeds[3]);
    std::vector<Float4> expectedOneAndThree(kPixels);
    for (size_t i = 0; i < kPixels; ++i)
    {
        for (size_t c = 0; c < 4; ++c)
        {
            expectedOneAndThree[i][c] = expected1[i][c] + 2.0f * expected3[i][c];
        }
    }
    checkFloat4Exact(readFloat4s(kit, outputOneAndThree, kPixels), expectedOneAndThree);
    checkFloat4Exact(readFloat4s(kit, outputTwo, kPixels), expected2);
    checkRgba16FloatExact(kit.readTexture(targets[0], TextureRegion{ .extent = kExtent }, Format::RGBA16Float), expected0);
    checkRgba16FloatExact(kit.readTexture(targets[1], TextureRegion{ .extent = kExtent }, Format::RGBA16Float), expected1);
    checkRgba16FloatExact(kit.readTexture(targets[2], TextureRegion{ .extent = kExtent }, Format::RGBA16Float), expected2);
    checkRgba16FloatExact(kit.readTexture(targets[3], TextureRegion{ .extent = kExtent }, Format::RGBA16Float), expected3);
}

TEST_CASE("counted draws work before and after a color read barrier in a pass with a plain draw", "[conformance][colorread]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireColorAttachmentRead(kit.device);
    const ShaderLibrary drawOracle =
        test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "draw oracle library");
    struct LibraryGuard
    {
        Device device;
        ShaderLibrary library;
        ~LibraryGuard()
        {
            device.destroy(library);
        }
    } drawOracleGuard{ kit.device, drawOracle };
    ColorReadObjects objects{ kit.device };
    objects.loadOracle();

    constexpr uint32_t kOracleEdge = 256;
    constexpr Extent3D kOracleExtent{ kOracleEdge, kOracleEdge, 1 };
    constexpr Rect2D kOracleArea{ 0, 0, kOracleEdge, kOracleEdge };
    constexpr Viewport kOracleViewport{ .width = static_cast<float>(kOracleEdge), .height = static_cast<float>(kOracleEdge) };

    const auto makeTarget = [&](TextureUsage usage, std::string_view label) {
        const Texture created = test::requireCreated(
            kit.device.createTexture(TextureDesc{ .format = Format::RGBA16Float, .extent = kOracleExtent, .usage = usage, .label = label }), "texture"
        );
        objects.textures.push_back(created);
        return created;
    };
    const auto makePipeline =
        [&](ShaderLibrary vertexLibrary, std::string_view vertex, std::string_view fragment, std::span<const ColorTarget> targets, std::string_view label) {
            const Pipeline created = test::requireCreated(
                kit.device.createPipeline(
                    GraphicsPipelineDesc{ .vertex = { vertexLibrary, vertex }, .fragment = { objects.library, fragment }, .colors = targets, .label = label }
                ),
                "graphics pipeline"
            );
            objects.pipelines.push_back(created);
            return created;
        };
    const auto checkExact = [&](std::span<const std::byte> bytes, std::span<const Float4> expected) {
        REQUIRE(bytes.size() == expected.size() * sizeof(Half4));
        std::string diff;
        uint32_t found = 0;
        for (size_t i = 0; i < expected.size(); ++i)
        {
            Half4 actualHalf{};
            std::memcpy(actualHalf.data(), bytes.data() + i * sizeof(Half4), sizeof(Half4));
            const Half4 expectedHalf{ halfOf(expected[i][0]), halfOf(expected[i][1]), halfOf(expected[i][2]), halfOf(expected[i][3]) };
            if (std::memcmp(actualHalf.data(), expectedHalf.data(), sizeof(Half4)) == 0)
            {
                continue;
            }
            if (++found <= 8)
            {
                diff += std::format(
                    "({}, {}): {:04x} {:04x} {:04x} {:04x}, expected {:04x} {:04x} {:04x} {:04x}\n",
                    i % kOracleEdge,
                    i / kOracleEdge,
                    actualHalf[0],
                    actualHalf[1],
                    actualHalf[2],
                    actualHalf[3],
                    expectedHalf[0],
                    expectedHalf[1],
                    expectedHalf[2],
                    expectedHalf[3]
                );
            }
        }
        if (found > 0)
        {
            diff += std::format("{} pixels differ", found);
        }
        INFO(diff);
        CHECK(diff.empty());
    };
    const auto oracleGrid = [&](uint32_t seed) {
        std::vector<Float4> grid(size_t{ kOracleEdge } * kOracleEdge);
        for (uint32_t y = 0; y < kOracleEdge; ++y)
        {
            for (uint32_t x = 0; x < kOracleEdge; ++x)
            {
                grid[size_t{ y } * kOracleEdge + x] = pixelColor(x, y, kOracleEdge, seed);
            }
        }
        return grid;
    };

    const std::array write0Targets{
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
    };
    const std::array read0Write1Targets{
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None },
        ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All },
    };
    const uint32_t maxCount = test::withinIndirectLimit(kit.device, 16);
    const uint32_t count = std::min(7u, maxCount);
    const uint32_t drawn = kit.device.capabilities().indirectDrawCount ? count : maxCount;
    std::vector<DrawIndirectArgs> records;
    records.reserve(maxCount);
    for (uint32_t i = 0; i < maxCount; ++i)
    {
        records.push_back(
            DrawIndirectArgs{
                .drawId = static_cast<uint32_t>((uint64_t{ 7919 } * i + 13) % maxCount), .vertexCount = 3, .instanceCount = 1, .firstInstance = i }
        );
    }
    const Buffer args = kit.buffer(sizeof(DrawIndirectArgs) * maxCount, Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(records)));
    const Buffer countBuffer = kit.buffer(sizeof(uint32_t), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&count, 1)));
    const Addr countAddr = test::countWhereSupported(kit.device, kit.device.address(countBuffer));

    const Texture target0 = makeTarget(TextureUsage::RenderTarget | TextureUsage::AttachmentRead, "test.colorRead.counted0");
    const Texture target1 = makeTarget(TextureUsage::RenderTarget, "test.colorRead.counted1");
    const std::array colors{
        ColorAttachment{ .texture = target0, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = true },
        ColorAttachment{ .texture = target1, .load = LoadOp::Clear, .store = StoreOp::Store, .readInPass = false },
    };

    SECTION("plain write, color read barrier, then counted read into attachment 1")
    {
        const Pipeline writer =
            makePipeline(objects.library, "fullscreenVertexMain", "writePixelColorFragmentMain", write0Targets, "test.colorRead.plainWrite");
        const Pipeline countedReader = makePipeline(drawOracle, "oracleVertexMain", "readHelperFragmentMain", read0Write1Targets, "test.colorRead.countedRead");

        CommandList list = kit.list(QueueType::Graphics, "test.colorRead.countedAfterBarrier");
        test::transition(list, target0, Layout::Undefined, Layout::AttachmentRead);
        test::transition(list, target1, Layout::Undefined, Layout::ColorAttachment);
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kOracleArea, .label = "test.colorRead.countedAfterBarrier" });
        list.setViewport(kOracleViewport);
        list.setScissor(kOracleArea);
        list.setPipeline(writer);
        list.pushRoot(PixelColorRoot{ .edge = kOracleEdge, .seed = 3 });
        list.draw(3);
        list.colorReadBarrier();
        list.setPipeline(countedReader);
        list.drawIndirect(kit.device.address(args), maxCount, countAddr);
        list.endRenderPass();
        test::transition(list, target0, Layout::AttachmentRead, Layout::CopySrc);
        test::transition(list, target1, Layout::ColorAttachment, Layout::CopySrc);
        kit.run(std::array{ list });

        const std::vector<Float4> expected0 = oracleGrid(3);
        std::vector<Float4> expected1(size_t{ kOracleEdge } * kOracleEdge, Float4{ 0.0f, 0.0f, 0.0f, 0.0f });
        for (uint32_t i = 0; i < drawn; ++i)
        {
            expected1[records[i].drawId] = expected0[records[i].drawId];
        }
        checkExact(kit.readTexture(target0, TextureRegion{ .extent = kOracleExtent }, Format::RGBA16Float), expected0);
        checkExact(kit.readTexture(target1, TextureRegion{ .extent = kOracleExtent }, Format::RGBA16Float), expected1);
    }

    SECTION("plain write, counted write, color read barrier, then plain read into attachment 1")
    {
        const Pipeline plainWriter =
            makePipeline(objects.library, "fullscreenVertexMain", "writePixelColorFragmentMain", write0Targets, "test.colorRead.plainWrite");
        const Pipeline countedWriter =
            makePipeline(drawOracle, "oracleVertexMain", "writePixelColorFragmentMain", write0Targets, "test.colorRead.countedWrite");
        const Pipeline plainReader =
            makePipeline(objects.library, "fullscreenVertexMain", "readHelperFragmentMain", read0Write1Targets, "test.colorRead.plainRead");

        CommandList list = kit.list(QueueType::Graphics, "test.colorRead.countedBeforeBarrier");
        test::transition(list, target0, Layout::Undefined, Layout::AttachmentRead);
        test::transition(list, target1, Layout::Undefined, Layout::ColorAttachment);
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kOracleArea, .label = "test.colorRead.countedBeforeBarrier" });
        list.setViewport(kOracleViewport);
        list.setScissor(kOracleArea);
        list.setPipeline(plainWriter);
        list.pushRoot(PixelColorRoot{ .edge = kOracleEdge, .seed = 11 });
        list.draw(3);
        list.setPipeline(countedWriter);
        list.pushRoot(PixelColorRoot{ .edge = kOracleEdge, .seed = 97 });
        list.drawIndirect(kit.device.address(args), maxCount, countAddr);
        list.colorReadBarrier();
        list.setPipeline(plainReader);
        list.draw(3);
        list.endRenderPass();
        test::transition(list, target0, Layout::AttachmentRead, Layout::CopySrc);
        test::transition(list, target1, Layout::ColorAttachment, Layout::CopySrc);
        kit.run(std::array{ list });

        std::vector<Float4> expected = oracleGrid(11);
        const std::vector<Float4> countedColors = oracleGrid(97);
        for (uint32_t i = 0; i < drawn; ++i)
        {
            expected[records[i].drawId] = countedColors[records[i].drawId];
        }
        checkExact(kit.readTexture(target0, TextureRegion{ .extent = kOracleExtent }, Format::RGBA16Float), expected);
        checkExact(kit.readTexture(target1, TextureRegion{ .extent = kOracleExtent }, Format::RGBA16Float), expected);
    }
}
