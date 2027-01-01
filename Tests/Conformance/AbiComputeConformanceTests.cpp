//----------------------------------------------------------------------------------------------------------------------
/// @file AbiComputeConformanceTests.cpp
/// @brief Runs the compute conformance shaders of the shader ABI on a GPU and checks what they store.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "AbiExamples.h"
#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <bit>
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

    // The value of `ROJORHI_SHADER_ABI_VERSION`.
    constexpr uint32_t kAbiVersion = 4;

    struct FetchRoot
    {
        uint32_t view;
        uint32_t sampler;
        uint32_t comparison;
        uint32_t pad;
        Addr output;
    };

    constexpr uint32_t kEdge = 4;

    ShaderLibrary loadLibrary(Device device, std::string_view name)
    {
        const std::vector<std::byte> blob = test::shaderLibraryFile(name);
        return test::requireCreated(device.loadShaderLibrary(blob, name), "shader library");
    }

    Pipeline computeOf(Device device, ShaderLibrary library, std::string_view entry)
    {
        return test::requireCreated(device.createPipeline(ComputePipelineDesc{ .compute = { library, entry }, .label = "test.compute" }), "pipeline");
    }

    template<class T> std::vector<std::byte> bytesOf(std::span<const T> values)
    {
        std::vector<std::byte> bytes(values.size_bytes());
        std::memcpy(bytes.data(), values.data(), bytes.size());
        return bytes;
    }

    // Distinct for every texel and exact in half precision.
    Float4 texelValue(uint32_t layer, uint32_t x, uint32_t y, uint32_t z)
    {
        return Float4{ static_cast<float>(layer * 100 + z * 16 + y * 4 + x + 1), 0.5f, 0.25f, 8.0f };
    }

    // A linear sample at the centre returns the equal-weight mean of texels 1 and 2 along each axis the texture has
    // (`rows` adds y, `planes` adds z).
    Float4 centerValue(uint32_t layer, bool rows, bool planes)
    {
        Float4 sum{};
        uint32_t count = 0;
        for (uint32_t z = planes ? 1 : 0; z <= (planes ? 2u : 0u); ++z)
        {
            for (uint32_t y = rows ? 1 : 0; y <= (rows ? 2u : 0u); ++y)
            {
                for (uint32_t x = 1; x <= 2; ++x)
                {
                    const Float4 value = texelValue(layer, x, y, z);
                    for (size_t channel = 0; channel < 4; ++channel)
                    {
                        sum[channel] += value[channel];
                    }
                    ++count;
                }
            }
        }
        for (float& channel : sum)
        {
            channel /= static_cast<float>(count);
        }
        return sum;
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

    Texture patternTexture(Device device, TextureType type, uint32_t layers, TextureUsage usage)
    {
        const bool oneDimensional = type == TextureType::Tex1D || type == TextureType::Tex1DArray;
        const Extent3D extent{ kEdge, oneDimensional ? 1u : kEdge, type == TextureType::Tex3D ? kEdge : 1u };
        const uint32_t texels = extent.width * extent.height * extent.depth;
        std::vector<std::vector<std::byte>> bytes;
        std::vector<TextureData> data;
        for (uint32_t layer = 0; layer < layers; ++layer)
        {
            std::vector<uint16_t> layerTexels;
            for (uint32_t texel = 0; texel < texels; ++texel)
            {
                const Float4 value = texelValue(layer, texel % extent.width, texel / extent.width % extent.height, texel / (extent.width * extent.height));
                for (const float channel : value)
                {
                    layerTexels.push_back(halfOf(channel));
                }
            }
            bytes.push_back(bytesOf<uint16_t>(layerTexels));
            constexpr uint64_t kTexelBytes = 4 * sizeof(uint16_t);
            data.push_back(
                TextureData{ bytes.back(),
                             uint64_t{ extent.width } * kTexelBytes,
                             type == TextureType::Tex3D ? uint64_t{ extent.width } * extent.height * kTexelBytes : 0 }
            );
        }
        return test::requireCreated(
            device.createTexture(
                TextureDesc{ .type = type,
                             .format = Format::RGBA16Float,
                             .extent = extent,
                             .layers = layers,
                             .usage = TextureUsage::Sampled | usage,
                             .label = "test.pattern" },
                data
            ),
            "texture"
        );
    }

    std::vector<std::byte> mipPattern(uint32_t mip)
    {
        const uint32_t edge = (2 * kEdge) >> mip;
        std::vector<uint16_t> texels;
        for (uint32_t y = 0; y < edge; ++y)
        {
            for (uint32_t x = 0; x < edge; ++x)
            {
                for (const float channel : texelValue(mip, x, y, 0))
                {
                    texels.push_back(halfOf(channel));
                }
            }
        }
        return bytesOf<uint16_t>(texels);
    }

    Texture mipPatternTexture(Device device, TextureUsage usage)
    {
        constexpr uint64_t kTexelBytes = 4 * sizeof(uint16_t);
        const std::vector<std::byte> base = mipPattern(0);
        const std::vector<std::byte> second = mipPattern(1);
        const std::array data{ TextureData{ base, 2 * kEdge * kTexelBytes, 0 }, TextureData{ second, kEdge * kTexelBytes, 0 } };
        return test::requireCreated(
            device.createTexture(
                TextureDesc{ .type = TextureType::Tex2D,
                             .format = Format::RGBA16Float,
                             .extent = { 2 * kEdge, 2 * kEdge, 1 },
                             .mips = 2,
                             .usage = TextureUsage::Sampled | usage,
                             .label = "test.mips" },
                data
            ),
            "texture"
        );
    }

    Float4 fetch(test::GpuKit& kit, std::string_view entry, FetchRoot root)
    {
        const ShaderLibrary library = loadLibrary(kit.device, "AbiTextures");
        const Pipeline pipeline = computeOf(kit.device, library, entry);
        const std::array<uint32_t, 4> untouched{ 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu };
        const Buffer output = kit.buffer(sizeof(untouched), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<uint32_t>(untouched));
        root.output = kit.device.address(output);
        CommandList list = kit.list(QueueType::Graphics, "test.fetch");
        list.setPipeline(pipeline);
        list.pushRoot(root);
        list.dispatch(1, 1, 1);
        kit.run(std::array{ list });
        const std::vector<std::byte> bytes = kit.readBuffer(output);
        Float4 value{};
        std::memcpy(value.data(), bytes.data(), sizeof(value));
        return value;
    }

    // Every layer changes layout together, so no view spans mixed layouts.
    void clearMultisample(test::GpuKit& kit, Texture texture, uint32_t layer)
    {
        CommandList list = kit.list(QueueType::Graphics, "test.clearMultisample");
        test::transition(list, texture, Layout::Undefined, Layout::ColorAttachment);
        const std::array colors{ ColorAttachment{
            .texture = texture, .layer = layer, .load = LoadOp::Clear, .store = StoreOp::Store, .clear = ClearColor{ 1.0f, 0.0f, 1.0f, 1.0f } } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = "test.clearMultisample.pass" });
        list.endRenderPass();
        test::transition(list, texture, Layout::ColorAttachment, Layout::ShaderRead);
        kit.run(std::array{ list });
    }

    uint32_t linearClamp(Device device)
    {
        const SamplerIndex index = test::requireCreated(
            device.createSampler(
                SamplerDesc{
                    .filter = SamplerFilter::Linear, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge, .label = "test.linear" }
            ),
            "sampler"
        );
        return static_cast<uint32_t>(index);
    }

    // IEC 61966-2-1.
    double decodeSrgb(double encoded)
    {
        return encoded <= 0.04045 ? encoded / 12.92 : std::pow((encoded + 0.055) / 1.055, 2.4);
    }

    // Half an 8-bit step rejects a mean one code off on linear UNORM and alpha channels (a one-code error in a single
    // endpoint shifts the mean by half a step and is not reliably caught); decoded sRGB color keeps one 8-bit step for
    // limited filtering-unit decode precision.
    constexpr double kHalfCode = 0.5 / 255.0;
    constexpr double kSrgbMeanBound = 1.0 / 255.0;

    void checkCompressedViews(
        test::GpuKit& kit,
        Format linearFormat,
        Format srgbFormat,
        std::span<const uint8_t> block,
        const Float4& left,
        const Float4& right,
        uint32_t blockEdge = kEdge
    )
    {
        for (const Format format : { linearFormat, srgbFormat })
        {
            if (!kit.device.formatCapabilities(format).sampled)
            {
                const std::string_view pending = test::formatPending(format);
                const std::string_view reason = pending.empty() ? "the device does not sample the format" : pending;
                SKIP(reason);
            }
        }
        const auto sampledAs = [&](Format format, Format viewFormat) {
            const Texture texture = test::requireCreated(
                kit.device.createTexture(
                    TextureDesc{ .format = format, .extent = { blockEdge, blockEdge, 1 }, .usage = TextureUsage::Sampled, .label = "test.compressedFamily" },
                    std::array{ TextureData{ std::as_bytes(block), block.size(), 0 } }
                ),
                "texture"
            );
            const ViewIndex view = test::requireCreated(kit.device.createView(texture, TextureViewDesc{ .format = viewFormat }), "view");
            return fetch(kit, "texture2DMain", FetchRoot{ .view = static_cast<uint32_t>(view), .sampler = linearClamp(kit.device) });
        };
        const Float4 toLinear = sampledAs(srgbFormat, linearFormat);
        const Float4 toSrgb = sampledAs(linearFormat, srgbFormat);
        for (size_t channel = 0; channel < 3; ++channel)
        {
            CAPTURE(channel);
            const double linearMean = (static_cast<double>(left[channel]) + right[channel]) / 2.0;
            const double srgbMean = (decodeSrgb(left[channel]) + decodeSrgb(right[channel])) / 2.0;
            CHECK(std::abs(toLinear[channel] - linearMean) <= kHalfCode);
            CHECK(std::abs(toSrgb[channel] - srgbMean) <= kSrgbMeanBound);
        }
        const double alphaMean = (static_cast<double>(left[3]) + right[3]) / 2.0;
        CHECK(std::abs(toLinear[3] - alphaMean) <= kHalfCode);
        CHECK(std::abs(toSrgb[3] - alphaMean) <= kHalfCode);
    }

    Float4 sampledFetch(test::GpuKit& kit, std::string_view entry, TextureType type, uint32_t layers, TextureType viewType, uint32_t viewLayers)
    {
        const Texture texture = patternTexture(kit.device, type, layers, TextureUsage::None);
        const ViewIndex view = test::requireCreated(
            kit.device.createView(
                texture,
                TextureViewDesc{
                    .type = viewType, .range = { .baseMip = 0, .mipCount = 1, .baseLayer = 0, .layerCount = viewLayers }, .usage = TextureUsage::Sampled }
            ),
            "view"
        );
        return fetch(kit, entry, FetchRoot{ .view = static_cast<uint32_t>(view), .sampler = linearClamp(kit.device) });
    }

    Float4 storageFetch(
        test::GpuKit& kit, std::string_view entry, TextureType type, uint32_t layers, TextureType viewType, uint32_t viewLayers, Texture* created = nullptr
    )
    {
        const Texture texture = patternTexture(kit.device, type, layers, TextureUsage::Storage);
        if (created != nullptr)
        {
            *created = texture;
        }
        // Initial data leaves the texture in ShaderRead, which permits no Storage view access (chapter 09).
        CommandList move = kit.list(QueueType::Graphics, "test.storage");
        test::transition(move, texture, Layout::ShaderRead, Layout::ShaderWrite);
        kit.run(std::array{ move });
        const ViewIndex view = test::requireCreated(
            kit.device.createView(
                texture,
                TextureViewDesc{
                    .type = viewType, .range = { .baseMip = 0, .mipCount = 1, .baseLayer = 0, .layerCount = viewLayers }, .usage = TextureUsage::Storage }
            ),
            "view"
        );
        return fetch(kit, entry, FetchRoot{ .view = static_cast<uint32_t>(view) });
    }

    // Each thread takes the even or the odd member of each pair by the parity of its index.
    struct NonUniformRoot
    {
        Addr evenBase;
        Addr oddBase;
        Addr output;
        uint32_t evenView;
        uint32_t oddView;
        uint32_t evenSampler;
        uint32_t oddSampler;
        uint32_t pad0 = 0;
        uint32_t pad1 = 0;
    };

    // Two waves of 32 or one of 64, each holding even and odd threads, so the threads of every wave index different
    // descriptors.
    constexpr uint32_t kThreads = 64;

    using Uint4 = std::array<uint32_t, 4>;

    void runNonUniform(test::GpuKit& kit, std::string_view entry, const NonUniformRoot& root)
    {
        const ShaderLibrary library = loadLibrary(kit.device, "AbiNonUniform");
        const Pipeline pipeline = computeOf(kit.device, library, entry);
        CommandList list = kit.list(QueueType::Graphics, "test.nonUniform");
        list.setPipeline(pipeline);
        list.pushRoot(root);
        list.dispatch(1, 1, 1);
        kit.run(std::array{ list });
    }

    // Distinct between cells and between seeds.
    std::vector<Uint4> cellsOf(uint32_t count, uint32_t seed)
    {
        std::vector<Uint4> cells(count);
        for (uint32_t i = 0; i < count; ++i)
        {
            cells[i] = Uint4{ seed * 1000 + i, seed * 1000 + i + 100, seed, i };
        }
        return cells;
    }

    // `texels` fills (0, 0), (1, 0), (0, 1) and (1, 1), each in every channel.
    Texture quadTexture(Device device, const std::array<float, 4>& texels)
    {
        std::vector<uint16_t> halves;
        for (const float value : texels)
        {
            for (size_t channel = 0; channel < 4; ++channel)
            {
                halves.push_back(halfOf(value));
            }
        }
        const std::vector<std::byte> bytes = bytesOf<uint16_t>(halves);
        return test::requireCreated(
            device.createTexture(
                TextureDesc{ .format = Format::RGBA16Float, .extent = { 2, 2, 1 }, .usage = TextureUsage::Sampled, .label = "test.quad" },
                std::array{ TextureData{ bytes, 2 * 4 * sizeof(uint16_t), 0 } }
            ),
            "texture"
        );
    }

    std::vector<Float4> float4sOf(std::span<const std::byte> bytes)
    {
        std::vector<Float4> values(bytes.size() / sizeof(Float4));
        std::memcpy(values.data(), bytes.data(), values.size() * sizeof(Float4));
        return values;
    }
} // namespace

TEST_CASE("AbiCompute loads, stores and reads the ABI version through the root", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const ShaderLibrary library = loadLibrary(kit.device, "AbiCompute");
    const Pipeline pipeline = computeOf(kit.device, library, "computeMain");
    const std::array<Float4, 3> vertices{ Float4{ 1, 2, 3, 4 }, Float4{ 5, 6, 7, 8 }, Float4{ 9, 10, 11, 12 } };
    const std::array<Float4, 3> instances{ Float4{ 20, 21, 22, 23 }, Float4{ 30, 31, 32, 33 }, Float4{ 40, 41, 42, 43 } };
    const Buffer vertexBuffer = kit.buffer(sizeof(vertices), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<Float4>(vertices));
    const Buffer instanceBuffer = kit.buffer(sizeof(instances), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<Float4>(instances));
    constexpr uint32_t kAlbedo = 6;
    constexpr uint32_t kDrawId = 2;
    CommandList list = kit.list(QueueType::Graphics, "test.abiCompute");
    list.setPipeline(pipeline);
    list.pushRoot(
        test::DrawRoot{ .vertices = kit.device.address(vertexBuffer),
                        .instances = kit.device.address(instanceBuffer),
                        .albedo = kAlbedo,
                        .linearClamp = 0,
                        .drawId = kDrawId,
                        .pad = 0 }
    );
    list.dispatch(1, 1, 1);
    kit.run(std::array{ list });
    // The kernel's three stores, applied in program order on the host with thread 0: the sum into instances[0], the loaded
    // instance into vertices[0], then the `uint` that overwrites instances[0].y.
    std::array<Float4, 3> expectedVertices = vertices;
    std::array<Float4, 3> expectedInstances = instances;
    const Float4 v = vertices[0];
    const Float4 w = instances[kDrawId];
    for (size_t i = 0; i < 4; ++i)
    {
        expectedInstances[0][i] = v[i] + w[i];
    }
    expectedVertices[0] = w;
    const uint32_t version = kAbiVersion + kAlbedo;
    std::memcpy(&expectedInstances[0][1], &version, sizeof(version));
    const std::vector<std::byte> vertexBufferBytes = kit.readBuffer(vertexBuffer);
    CHECK(vertexBufferBytes == bytesOf<Float4>(expectedVertices));
    const std::vector<std::byte> instanceBufferBytes = kit.readBuffer(instanceBuffer);
    CHECK(instanceBufferBytes == bytesOf<Float4>(expectedInstances));
}

TEST_CASE("AbiTextures texture1DMain samples a 1D texture", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Float4 fetched = sampledFetch(kit, "texture1DMain", TextureType::Tex1D, 1, TextureType::Tex1D, 1);
    CHECK(fetched == centerValue(0, false, false));
}

TEST_CASE("AbiTextures texture1DArrayMain samples layer 1 of a 1D array", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Float4 fetched = sampledFetch(kit, "texture1DArrayMain", TextureType::Tex1DArray, 3, TextureType::Tex1DArray, 3);
    CHECK(fetched == centerValue(1, false, false));
}

TEST_CASE("AbiTextures texture2DMain samples a 2D texture", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Float4 fetched = sampledFetch(kit, "texture2DMain", TextureType::Tex2D, 1, TextureType::Tex2D, 1);
    CHECK(fetched == centerValue(0, true, false));
}

TEST_CASE("AbiTextures texture2DMain samples a linear texture through its sRGB view and the reverse", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    // Every texel holds the code 128 in its color channels: 128/255 read as linear, and its sRGB decode (IEC 61966-2-1)
    // read through the partner view.
    const std::vector<std::byte> texels(kEdge * kEdge * 4, std::byte{ 128 });
    const float linear = 128.0f / 255.0f;
    const float decoded = std::pow((linear + 0.055f) / 1.055f, 2.4f);
    const auto sampledAs = [&](Format format, Format viewFormat) {
        const Texture texture = test::requireCreated(
            kit.device.createTexture(
                TextureDesc{ .format = format, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::Sampled, .label = "test.family" },
                std::array{ TextureData{ texels, kEdge * 4, 0 } }
            ),
            "texture"
        );
        const ViewIndex view = test::requireCreated(kit.device.createView(texture, TextureViewDesc{ .format = viewFormat }), "view");
        return fetch(kit, "texture2DMain", FetchRoot{ .view = static_cast<uint32_t>(view), .sampler = linearClamp(kit.device) });
    };
    const Float4 toLinear = sampledAs(Format::RGBA8Unorm_sRGB, Format::RGBA8Unorm);
    const Float4 toSrgb = sampledAs(Format::RGBA8Unorm, Format::RGBA8Unorm_sRGB);
    for (size_t channel = 0; channel < 3; ++channel)
    {
        CHECK(std::abs(toLinear[channel] - linear) < 1e-6f);
        CHECK(std::abs(toSrgb[channel] - decoded) < 1e-4f);
    }
}

TEST_CASE("AbiTextures texture2DMain samples a BC1 texture through its sRGB view and the reverse", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireSampled(kit.device, Format::BC1Unorm);
    test::requireSampled(kit.device, Format::BC1Unorm_sRGB);
    // One block whose four-color palette index is 0 everywhere: every texel is color0 = RGB565 (r 18, g 42, b 9) = 0x9549.
    // c/31 and c/63 agree with the bit-replicated 8-bit codes (148, 170, 74) within 0.07 code (green 42 is exact).
    const std::vector<std::byte> block{ std::byte{ 0x49 }, std::byte{ 0x95 }, std::byte{ 0 }, std::byte{ 0 },
                                        std::byte{ 0 },    std::byte{ 0 },    std::byte{ 0 }, std::byte{ 0 } };
    const std::array<float, 3> linear{ static_cast<float>((18 << 3) | (18 >> 2)) / 255.0f,
                                       static_cast<float>((42 << 2) | (42 >> 4)) / 255.0f,
                                       static_cast<float>((9 << 3) | (9 >> 2)) / 255.0f };
    const auto sampledAs = [&](Format format, Format viewFormat) {
        const Texture texture = test::requireCreated(
            kit.device.createTexture(
                TextureDesc{ .format = format, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::Sampled, .label = "test.bc1" },
                std::array{ TextureData{ block, 8, 0 } }
            ),
            "texture"
        );
        const ViewIndex view = test::requireCreated(kit.device.createView(texture, TextureViewDesc{ .format = viewFormat }), "view");
        return fetch(kit, "texture2DMain", FetchRoot{ .view = static_cast<uint32_t>(view), .sampler = linearClamp(kit.device) });
    };
    // The same bits through each view: the sRGB texture read as linear returns the code, the linear texture read as sRGB
    // returns its decode (IEC 61966-2-1). Color0 > color1 selects the opaque 4-color mode, so alpha is 1.
    const Float4 toLinear = sampledAs(Format::BC1Unorm_sRGB, Format::BC1Unorm);
    const Float4 toSrgb = sampledAs(Format::BC1Unorm, Format::BC1Unorm_sRGB);
    for (size_t channel = 0; channel < 3; ++channel)
    {
        CAPTURE(channel);
        CHECK(std::abs(toLinear[channel] - linear[channel]) <= kHalfCode);
        CHECK(std::abs(toSrgb[channel] - decodeSrgb(linear[channel])) <= kSrgbMeanBound);
    }
    CHECK(std::abs(toLinear[3] - 1.0) <= kHalfCode);
    CHECK(std::abs(toSrgb[3] - 1.0) <= kHalfCode);
}

TEST_CASE("AbiTextures texture2DMain samples a BC3 texture through its sRGB view and the reverse", "[conformance]")
{
    test::requireGpu();
    // Alpha: 8-value mode (180 > 84), row-major 3-bit indices 0, 0, 1, 1 per row (0x240240 twice).
    // Color: 4-color mode (0xF81B > 0x2D80), RGB565 (31, 0, 27) and (5, 44, 0), 2-bit indices 0, 0, 1, 1 (0x50) per row.
    // Filtering after decode exceeds filtering before decode by 0.123-0.215 across RGB at (0.5, 0.5).
    constexpr std::array<uint8_t, 16> block{ 0xB4, 0x54, 0x40, 0x02, 0x24, 0x40, 0x02, 0x24, 0x1B, 0xF8, 0x80, 0x2D, 0x50, 0x50, 0x50, 0x50 };
    constexpr Float4 left{ 255.0f / 255.0f, 0.0f, 222.0f / 255.0f, 180.0f / 255.0f };
    constexpr Float4 right{ 41.0f / 255.0f, 178.0f / 255.0f, 0.0f, 84.0f / 255.0f };
    test::GpuKit kit;
    checkCompressedViews(kit, Format::BC3Unorm, Format::BC3Unorm_sRGB, block, left, right);
}

TEST_CASE("AbiTextures texture2DMain samples a BC7 texture through its sRGB view and the reverse", "[conformance]")
{
    test::requireGpu();
    // Mode 6, zero p-bits: 7-bit endpoints R=(120, 4), G=(2, 100), B=(108, 8), A=(42, 96).
    // Row-major 4-bit indices (3-bit anchor at texel 0): 0, 0, 15, 15 per row (0x00, 0xFF repeated).
    // Filtering after decode exceeds filtering before decode by 0.157-0.235 across RGB at (0.5, 0.5).
    constexpr std::array<uint8_t, 16> block{ 0x40, 0x3C, 0x41, 0x40, 0x66, 0x23, 0x54, 0x60, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF };
    constexpr Float4 left{ 240.0f / 255.0f, 4.0f / 255.0f, 216.0f / 255.0f, 84.0f / 255.0f };
    constexpr Float4 right{ 8.0f / 255.0f, 200.0f / 255.0f, 16.0f / 255.0f, 192.0f / 255.0f };
    test::GpuKit kit;
    checkCompressedViews(kit, Format::BC7Unorm, Format::BC7Unorm_sRGB, block, left, right);
}

TEST_CASE("AbiTextures texture2DMain samples an ASTC or ETC2 texture through its sRGB view and the reverse", "[conformance]")
{
    test::requireGpu();
    // ASTC 2D LDR void-extent block: (85, 170, 51, 204) replicated to 16 bits gives exact c / 255 in UNORM and sRGB.
    static constexpr std::array<uint8_t, 16> kAstc{ 0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 85, 85, 170, 170, 51, 51, 204, 204 };
    // ETC2 RGB8 individual mode (diff = 0, flip = 0): base (85, 170, 51), codeword 0, index 0 (+2) -> (87, 172, 53) / 255.
    static constexpr std::array<uint8_t, 8> kEtc2Rgb{ 0x55, 0xAA, 0x33, 0x00, 0x00, 0x00, 0x00, 0x00 };
    // Same ETC2 RGB8 block preceded by EAC alpha: base 84, multiplier 1, table 13, all indices 4 (mod 0) -> alpha 84 / 255.
    static constexpr std::array<uint8_t, 16> kEtc2Rgba{ 84, 0x1D, 0x92, 0x49, 0x24, 0x92, 0x49, 0x24, 0x55, 0xAA, 0x33, 0x00, 0x00, 0x00, 0x00, 0x00 };
    static constexpr Float4 kAstcColor{ 85.0f / 255.0f, 170.0f / 255.0f, 51.0f / 255.0f, 204.0f / 255.0f };
    static constexpr Float4 kEtc2RgbColor{ 87.0f / 255.0f, 172.0f / 255.0f, 53.0f / 255.0f, 1.0f };
    static constexpr Float4 kEtc2RgbaColor{ 87.0f / 255.0f, 172.0f / 255.0f, 53.0f / 255.0f, 84.0f / 255.0f };
    struct Pair
    {
        Format linear;
        Format srgb;
        std::span<const uint8_t> block;
        Float4 color;
        uint32_t edge;
    };
    const Pair pair = GENERATE(
        Pair{ Format::ASTC4x4Unorm, Format::ASTC4x4Unorm_sRGB, kAstc, kAstcColor, 4 },
        Pair{ Format::ASTC5x5Unorm, Format::ASTC5x5Unorm_sRGB, kAstc, kAstcColor, 5 },
        Pair{ Format::ASTC6x6Unorm, Format::ASTC6x6Unorm_sRGB, kAstc, kAstcColor, 6 },
        Pair{ Format::ASTC8x8Unorm, Format::ASTC8x8Unorm_sRGB, kAstc, kAstcColor, 8 },
        Pair{ Format::ETC2RGB8Unorm, Format::ETC2RGB8Unorm_sRGB, kEtc2Rgb, kEtc2RgbColor, 4 },
        Pair{ Format::ETC2RGBA8Unorm, Format::ETC2RGBA8Unorm_sRGB, kEtc2Rgba, kEtc2RgbaColor, 4 }
    );
    CAPTURE(static_cast<uint32_t>(pair.linear), static_cast<uint32_t>(pair.srgb));
    test::GpuKit kit;
    checkCompressedViews(kit, pair.linear, pair.srgb, pair.block, pair.color, pair.color, pair.edge);
}

TEST_CASE("AbiTextures texture2DArrayMain samples layer 1 of a 2D array", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Float4 fetched = sampledFetch(kit, "texture2DArrayMain", TextureType::Tex2DArray, 3, TextureType::Tex2DArray, 3);
    CHECK(fetched == centerValue(1, true, false));
}

TEST_CASE("AbiTextures texture3DMain samples a 3D texture", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Float4 fetched = sampledFetch(kit, "texture3DMain", TextureType::Tex3D, 1, TextureType::Tex3D, 1);
    CHECK(fetched == centerValue(0, true, true));
}

TEST_CASE("AbiTextures textureCubeMain samples the +Z face of a cube", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    // The faces are +X, -X, +Y, -Y, +Z, -Z, so direction (0, 0, 1) lies in layer 4.
    const Float4 fetched = sampledFetch(kit, "textureCubeMain", TextureType::Cube, 6, TextureType::Cube, 6);
    CHECK(fetched == centerValue(4, true, false));
}

TEST_CASE("AbiTextures textureCubeArrayMain samples the +Z face of cube 1 of a cube array", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Float4 fetched = sampledFetch(kit, "textureCubeArrayMain", TextureType::CubeArray, 12, TextureType::CubeArray, 12);
    CHECK(fetched == centerValue(6 + 4, true, false));
}

TEST_CASE("AbiTextures compareMain returns the comparison of a depth texture against 0.5", "[conformance]")
{
    test::requireGpu();
    // The comparison is `LessOrEqual` on the reference: 0.5 passes against a stored 0.75 and fails against 0.25.
    const float depth = GENERATE(0.25f, 0.75f);
    CAPTURE(depth);
    test::GpuKit kit;
    const Texture texture = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .type = TextureType::Tex2D,
                         .format = Format::D32Float,
                         .extent = { kEdge, kEdge, 1 },
                         .usage = TextureUsage::Sampled | TextureUsage::DepthStencil,
                         .label = "test.depth" }
        ),
        "texture"
    );
    CommandList clear = kit.list(QueueType::Graphics, "test.clearDepth");
    test::transition(clear, texture, Layout::Undefined, Layout::CopyDst);
    clear.clearTexture(texture, {}, ClearValue{ .depth = depth });
    test::transition(clear, texture, Layout::CopyDst, Layout::DepthStencilRead);
    kit.run(std::array{ clear });
    const ViewIndex view = test::requireCreated(kit.device.createView(texture, TextureViewDesc{ .aspect = TextureAspect::Depth }), "view");
    const SamplerIndex comparison = test::requireCreated(
        kit.device.createSampler(
            SamplerDesc{ .filter = SamplerFilter::Nearest,
                         .mipFilter = SamplerFilter::Nearest,
                         .address = SamplerAddress::ClampToEdge,
                         .compareEnable = true,
                         .compare = CompareOp::LessOrEqual,
                         .label = "test.comparison" }
        ),
        "comparison sampler"
    );
    const Float4 value = fetch(kit, "compareMain", FetchRoot{ .view = static_cast<uint32_t>(view), .comparison = static_cast<uint32_t>(comparison) });
    CHECK(value == Float4{ depth > 0.5f ? 1.0f : 0.0f, 0, 0, 0 });
}

TEST_CASE("AbiTextures texture2DMSMain reads a cleared multisample texture", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Texture texture = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .type = TextureType::Tex2D,
                         .format = Format::RGBA8Unorm,
                         .extent = { kEdge, kEdge, 1 },
                         .samples = 4,
                         .usage = TextureUsage::Sampled | TextureUsage::RenderTarget,
                         .label = "test.ms" }
        ),
        "texture"
    );
    clearMultisample(kit, texture, 0);
    const ViewIndex view = test::requireCreated(kit.device.createView(texture, TextureViewDesc{}), "view");
    // Sample 0 of texel (1, 1), read through `rojoRHI::readSample`, holds the cleared color.
    const Float4 fetched = fetch(kit, "texture2DMSMain", FetchRoot{ .view = static_cast<uint32_t>(view) });
    CHECK(fetched == Float4{ 1, 0, 1, 1 });
}

TEST_CASE("AbiTextures texture2DMSArrayMain reads a cleared multisample array", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Texture texture = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .type = TextureType::Tex2DArray,
                         .format = Format::RGBA8Unorm,
                         .extent = { kEdge, kEdge, 1 },
                         .layers = 3,
                         .samples = 4,
                         .usage = TextureUsage::Sampled | TextureUsage::RenderTarget,
                         .label = "test.msArray" }
        ),
        "texture"
    );
    clearMultisample(kit, texture, 1);
    const ViewIndex view = test::requireCreated(kit.device.createView(texture, TextureViewDesc{ .type = TextureType::Tex2DArray }), "view");
    // Sample 0 of texel (1, 1) of layer 1, read through `rojoRHI::readSample`, holds the cleared color.
    const Float4 fetched = fetch(kit, "texture2DMSArrayMain", FetchRoot{ .view = static_cast<uint32_t>(view) });
    CHECK(fetched == Float4{ 1, 0, 1, 1 });
}

TEST_CASE("AbiTextures texture2DMSSizeMain and texture2DMSArraySizeMain read a multisample view's size", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    // Two counts, so a size query that returns a constant count fails one of them.
    const uint32_t samples = GENERATE(2u, 4u);
    CAPTURE(samples);
    if ((kit.device.formatCapabilities(Format::RGBA8Unorm).sampleCounts & samples) == 0)
    {
        SKIP("the device does not report this sample count for RGBA8Unorm");
    }
    const auto create = [&](TextureType type, uint32_t width, uint32_t height, uint32_t layers) {
        return test::requireCreated(
            kit.device.createTexture(
                TextureDesc{ .type = type,
                             .format = Format::RGBA8Unorm,
                             .extent = { width, height, 1 },
                             .layers = layers,
                             .samples = samples,
                             .usage = TextureUsage::Sampled | TextureUsage::RenderTarget,
                             .label = "test.msSize" }
            ),
            "texture"
        );
    };
    // Sides unequal to each other and to every count, so a swapped width, height or count fails whichever counts run.
    // The clear moves every layer to ShaderRead, where the view is read.
    const Texture single = create(TextureType::Tex2D, 8, 5, 1);
    clearMultisample(kit, single, 0);
    const ViewIndex singleView = test::requireCreated(kit.device.createView(single, TextureViewDesc{}), "single view");
    const Float4 fetched = fetch(kit, "texture2DMSSizeMain", FetchRoot{ .view = static_cast<uint32_t>(singleView) });
    CHECK(fetched == Float4{ 8, 5, static_cast<float>(samples), 0 });

    const Texture array = create(TextureType::Tex2DArray, 8, 5, 3);
    clearMultisample(kit, array, 0);
    const ViewIndex arrayView = test::requireCreated(kit.device.createView(array, TextureViewDesc{ .type = TextureType::Tex2DArray }), "array view");
    const Float4 fetched2 = fetch(kit, "texture2DMSArraySizeMain", FetchRoot{ .view = static_cast<uint32_t>(arrayView) });
    CHECK(fetched2 == Float4{ 8, 5, 3, static_cast<float>(samples) });
}

TEST_CASE("AbiTextures rwTexture1DMain reads texel 1 of a 1D storage texture", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Float4 fetched = storageFetch(kit, "rwTexture1DMain", TextureType::Tex1D, 1, TextureType::Tex1D, 1);
    CHECK(fetched == texelValue(0, 1, 0, 0));
}

TEST_CASE("AbiTextures rwTexture1DArrayMain reads texel 1 of layer 1 of a 1D array", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Float4 fetched = storageFetch(kit, "rwTexture1DArrayMain", TextureType::Tex1DArray, 3, TextureType::Tex1DArray, 3);
    CHECK(fetched == texelValue(1, 1, 0, 0));
}

TEST_CASE("AbiTextures rwTexture2DMain reads texel (1, 1) of a 2D storage texture and writes it to (0, 0)", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    Texture texture;
    const Float4 value = storageFetch(kit, "rwTexture2DMain", TextureType::Tex2D, 1, TextureType::Tex2D, 1, &texture);
    CHECK(value == texelValue(0, 1, 1, 0));
    CommandList move = kit.list(QueueType::Graphics, "test.toCopy");
    test::transition(move, texture, Layout::ShaderWrite, Layout::CopySrc);
    kit.run(std::array{ move });
    // The kernel also wrote that value to texel (0, 0).
    const std::vector<std::byte> texels = kit.readTexture(texture, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, Format::RGBA16Float);
    std::array<uint16_t, 4> first{};
    std::memcpy(first.data(), texels.data(), sizeof(first));
    const Float4 expected = texelValue(0, 1, 1, 0);
    CHECK(first == std::array<uint16_t, 4>{ halfOf(expected[0]), halfOf(expected[1]), halfOf(expected[2]), halfOf(expected[3]) });
}

TEST_CASE("AbiTextures rwTexture2DArrayMain reads texel (1, 1) of layer 1 of a 2D array", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Float4 fetched = storageFetch(kit, "rwTexture2DArrayMain", TextureType::Tex2DArray, 3, TextureType::Tex2DArray, 3);
    CHECK(fetched == texelValue(1, 1, 1, 0));
}

TEST_CASE("AbiTextures reads a Storage-only texture under declared-access validation", "[conformance]")
{
    test::requireGpu();
#ifndef NDEBUG
    constexpr bool kValidation = true;
#else
    constexpr bool kValidation = false;
#endif
    test::GpuKit kit(2, false, kValidation);
    constexpr SubresourceRange kRange{ .baseMip = 0, .mipCount = 1, .baseLayer = 0, .layerCount = 2 };
    const Texture texture = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .type = TextureType::Tex2DArray,
                         .format = Format::RGBA16Float,
                         .extent = { 2, 2, 1 },
                         .layers = 2,
                         .usage = TextureUsage::Storage,
                         .label = "test.storageRead" }
        ),
        "texture"
    );
    const ViewIndex view = test::requireCreated(
        kit.device.createView(texture, TextureViewDesc{ .type = TextureType::Tex2DArray, .range = kRange, .usage = TextureUsage::Storage }), "view"
    );
    const ShaderLibrary library = loadLibrary(kit.device, "AbiTextures");
    const Pipeline pipeline = computeOf(kit.device, library, "rwTexture2DArrayMain");
    const std::array<uint32_t, 4> untouched{ 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu };
    const Buffer output = kit.buffer(sizeof(untouched), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<uint32_t>(untouched));
    CommandList list = kit.list(QueueType::Graphics, "test.declaredStorageRead");
    test::transition(list, texture, Layout::Undefined, Layout::CopyDst, kRange);
    list.clearTexture(texture, kRange, ClearValue{ .color = { 7, 3, 1, 1 } });
    const std::array textureBarriers{ TextureBarrier{ .texture = texture,
                                                      .range = kRange,
                                                      .srcStage = Stage::Copy,
                                                      .srcAccess = Access::CopyWrite,
                                                      .dstStage = Stage::ComputeShader,
                                                      .dstAccess = Access::ShaderRead,
                                                      .oldLayout = Layout::CopyDst,
                                                      .newLayout = Layout::ShaderWrite } };
    list.barrier({}, {}, textureBarriers);
    list.setPipeline(pipeline);
    list.pushRoot(FetchRoot{ .view = static_cast<uint32_t>(view), .output = kit.device.address(output) });
    const std::array accesses{ ResourceAccess{ .texture = texture, .range = kRange, .stage = Stage::ComputeShader, .access = Access::ShaderRead },
                               ResourceAccess{
                                   .buffer = output, .offset = 0, .size = sizeof(untouched), .stage = Stage::ComputeShader, .access = Access::ShaderWrite } };
    list.declareAccess(accesses);
    list.dispatch(1, 1, 1);
    const std::array bufferBarriers{ BufferBarrier{ .buffer = output,
                                                    .size = sizeof(untouched),
                                                    .srcStage = Stage::ComputeShader,
                                                    .srcAccess = Access::ShaderWrite,
                                                    .dstStage = Stage::Copy,
                                                    .dstAccess = Access::CopyRead } };
    list.barrier({}, bufferBarriers, {});
    kit.run(std::array{ list });
    const std::vector<std::byte> outputBytes = kit.readBuffer(output);
    CHECK(outputBytes == bytesOf<float>(Float4{ 7, 3, 1, 1 }));
}

TEST_CASE("AbiTextures rwTexture3DMain reads texel (1, 1, 1) of a 3D storage texture", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Float4 fetched = storageFetch(kit, "rwTexture3DMain", TextureType::Tex3D, 1, TextureType::Tex3D, 1);
    CHECK(fetched == texelValue(0, 1, 1, 1));
}

TEST_CASE("AbiTextures texture2DMain samples a view of mip 1 alone", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Texture texture = mipPatternTexture(kit.device, TextureUsage::None);
    const ViewIndex view = test::requireCreated(
        kit.device.createView(
            texture,
            TextureViewDesc{
                .type = TextureType::Tex2D, .range = { .baseMip = 1, .mipCount = 1, .baseLayer = 0, .layerCount = 1 }, .usage = TextureUsage::Sampled }
        ),
        "view"
    );
    const Float4 fetched = fetch(kit, "texture2DMain", FetchRoot{ .view = static_cast<uint32_t>(view), .sampler = linearClamp(kit.device) });
    CHECK(fetched == centerValue(1, true, false));
}

TEST_CASE("AbiTextures rwTexture2DMain reads and writes mip 1 through a storage view of that mip alone", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Texture texture = mipPatternTexture(kit.device, TextureUsage::Storage);
    constexpr SubresourceRange kMip1{ .baseMip = 1, .mipCount = 1 };
    constexpr SubresourceRange kMip0{ .baseMip = 0, .mipCount = 1 };
    // Mip 0 stays in ShaderRead; only mip 1 moves.
    CommandList toWrite = kit.list(QueueType::Graphics, "test.mip1.toWrite");
    test::transition(toWrite, texture, Layout::ShaderRead, Layout::ShaderWrite, kMip1);
    kit.run(std::array{ toWrite });
    const ViewIndex view = test::requireCreated(
        kit.device.createView(
            texture,
            TextureViewDesc{
                .type = TextureType::Tex2D, .range = { .baseMip = 1, .mipCount = 1, .baseLayer = 0, .layerCount = 1 }, .usage = TextureUsage::Storage }
        ),
        "view"
    );
    const Float4 fetched = fetch(kit, "rwTexture2DMain", FetchRoot{ .view = static_cast<uint32_t>(view) });
    CHECK(fetched == texelValue(1, 1, 1, 0));
    CommandList toCopy = kit.list(QueueType::Graphics, "test.mip1.toCopy");
    test::transition(toCopy, texture, Layout::ShaderWrite, Layout::CopySrc, kMip1);
    test::transition(toCopy, texture, Layout::ShaderRead, Layout::CopySrc, kMip0);
    kit.run(std::array{ toCopy });
    // The kernel wrote the value of texel (1, 1) of mip 1 to its texel (0, 0).
    std::vector<std::byte> expectedMip1 = mipPattern(1);
    const Float4 written = texelValue(1, 1, 1, 0);
    const std::array<uint16_t, 4> writtenBits{ halfOf(written[0]), halfOf(written[1]), halfOf(written[2]), halfOf(written[3]) };
    std::memcpy(expectedMip1.data(), writtenBits.data(), sizeof(writtenBits));
    const std::vector<std::byte> textureBytes = kit.readTexture(texture, TextureRegion{ .mip = 1, .extent = { kEdge, kEdge, 1 } }, Format::RGBA16Float);
    CHECK(textureBytes == expectedMip1);
    const std::vector<std::byte> textureBytes2 =
        kit.readTexture(texture, TextureRegion{ .mip = 0, .extent = { 2 * kEdge, 2 * kEdge, 1 } }, Format::RGBA16Float);
    CHECK(textureBytes2 == mipPattern(0));
}

TEST_CASE("AbiNonUniform loadMain loads through a buffer that differs between the threads of a wave", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const std::vector<Uint4> even = cellsOf(kThreads, 1);
    const std::vector<Uint4> odd = cellsOf(kThreads, 2);
    const std::vector<Uint4> untouched(kThreads, Uint4{ 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu });
    const Buffer evenBuffer = kit.buffer(kThreads * sizeof(Uint4), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<Uint4>(even));
    const Buffer oddBuffer = kit.buffer(kThreads * sizeof(Uint4), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<Uint4>(odd));
    const Buffer output = kit.buffer(kThreads * sizeof(Uint4), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<Uint4>(untouched));
    runNonUniform(
        kit,
        "loadMain",
        NonUniformRoot{ .evenBase = kit.device.address(evenBuffer), .oddBase = kit.device.address(oddBuffer), .output = kit.device.address(output) }
    );
    // Each thread loads its own cell of the buffer its parity names.
    std::vector<Uint4> expected(kThreads);
    for (uint32_t thread = 0; thread < kThreads; ++thread)
    {
        expected[thread] = (thread & 1) != 0 ? odd[thread] : even[thread];
    }
    const std::vector<std::byte> outputBytes = kit.readBuffer(output);
    CHECK(outputBytes == bytesOf<Uint4>(expected));
}

TEST_CASE("AbiNonUniform storeMain stores through a buffer that differs between the threads of a wave", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Uint4 kUntouched{ 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu };
    const std::vector<Uint4> untouched(kThreads, kUntouched);
    const Buffer evenBuffer = kit.buffer(kThreads * sizeof(Uint4), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<Uint4>(untouched));
    const Buffer oddBuffer = kit.buffer(kThreads * sizeof(Uint4), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<Uint4>(untouched));
    runNonUniform(
        kit,
        "storeMain",
        NonUniformRoot{ .evenBase = kit.device.address(evenBuffer), .oddBase = kit.device.address(oddBuffer), .output = kit.device.address(evenBuffer) }
    );
    // Each thread stores (index, 0, 0, 1) into its own cell of the buffer its parity names, and only there.
    std::vector<Uint4> expectedEven(kThreads, kUntouched);
    std::vector<Uint4> expectedOdd(kThreads, kUntouched);
    for (uint32_t thread = 0; thread < kThreads; ++thread)
    {
        ((thread & 1) != 0 ? expectedOdd : expectedEven)[thread] = Uint4{ thread, 0, 0, 1 };
    }
    const std::vector<std::byte> evenBufferBytes = kit.readBuffer(evenBuffer);
    CHECK(evenBufferBytes == bytesOf<Uint4>(expectedEven));
    const std::vector<std::byte> oddBufferBytes = kit.readBuffer(oddBuffer);
    CHECK(oddBufferBytes == bytesOf<Uint4>(expectedOdd));
}

TEST_CASE("AbiNonUniform atomicMain adds to a buffer that differs between the threads of a wave", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const std::vector<uint32_t> zeros(16, 0);
    const Buffer evenBuffer = kit.buffer(zeros.size() * sizeof(uint32_t), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<uint32_t>(zeros));
    const Buffer oddBuffer = kit.buffer(zeros.size() * sizeof(uint32_t), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<uint32_t>(zeros));
    const std::vector<uint32_t> untouched(kThreads, 0xDEADBEEFu);
    const Buffer output = kit.buffer(kThreads * sizeof(uint32_t), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<uint32_t>(untouched));
    runNonUniform(
        kit,
        "atomicMain",
        NonUniformRoot{ .evenBase = kit.device.address(evenBuffer), .oddBase = kit.device.address(oddBuffer), .output = kit.device.address(output) }
    );
    // Each thread adds 1 to word 3 of the buffer its parity names, so each buffer's word ends at the count of its threads,
    // and the old words its threads saw are 0 to that count less one, in some order.
    std::vector<uint32_t> expectedWords(zeros.size(), 0);
    expectedWords[3] = kThreads / 2;
    const std::vector<std::byte> evenBufferBytes = kit.readBuffer(evenBuffer);
    CHECK(evenBufferBytes == bytesOf<uint32_t>(expectedWords));
    const std::vector<std::byte> oddBufferBytes = kit.readBuffer(oddBuffer);
    CHECK(oddBufferBytes == bytesOf<uint32_t>(expectedWords));
    const std::vector<std::byte> bytes = kit.readBuffer(output);
    std::vector<uint32_t> olds(kThreads);
    std::memcpy(olds.data(), bytes.data(), olds.size() * sizeof(uint32_t));
    std::vector<bool> evenSeen(kThreads / 2, false);
    std::vector<bool> oddSeen(kThreads / 2, false);
    uint32_t wrong = 0;
    for (uint32_t thread = 0; thread < kThreads; ++thread)
    {
        std::vector<bool>& seen = (thread & 1) != 0 ? oddSeen : evenSeen;
        if (olds[thread] >= seen.size() || seen[olds[thread]])
        {
            UNSCOPED_INFO("thread " << thread << " saw the old word " << olds[thread]);
            ++wrong;
            continue;
        }
        seen[olds[thread]] = true;
    }
    CHECK(wrong == 0u);
}

TEST_CASE("AbiNonUniform textureMain loads through a view that differs between the threads of a wave", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const ViewIndex evenView = test::requireCreated(kit.device.createView(quadTexture(kit.device, { 0.0f, 0.0f, 0.0f, 4.0f }), TextureViewDesc{}), "even view");
    const ViewIndex oddView = test::requireCreated(kit.device.createView(quadTexture(kit.device, { 7.0f, 7.0f, 7.0f, 7.0f }), TextureViewDesc{}), "odd view");
    const std::vector<Float4> untouched(kThreads, Float4{ -1.0f, -1.0f, -1.0f, -1.0f });
    const Buffer output = kit.buffer(kThreads * sizeof(Float4), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<Float4>(untouched));
    runNonUniform(
        kit,
        "textureMain",
        NonUniformRoot{ .output = kit.device.address(output), .evenView = static_cast<uint32_t>(evenView), .oddView = static_cast<uint32_t>(oddView) }
    );
    // Each thread loads texel (0, 0) of the view its parity names: 0 from the even texture, 7 from the odd one.
    std::vector<Float4> expected(kThreads);
    for (uint32_t thread = 0; thread < kThreads; ++thread)
    {
        expected[thread] = (thread & 1) != 0 ? Float4{ 7, 7, 7, 7 } : Float4{ 0, 0, 0, 0 };
    }
    const std::vector<std::byte> outputBytes = kit.readBuffer(output);
    CHECK(float4sOf(outputBytes) == expected);
}

TEST_CASE("AbiNonUniform wTextureMain stores through a view that differs between the threads of a wave", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const auto storage = [&] {
        return test::requireCreated(
            kit.device.createTexture(
                TextureDesc{ .format = Format::RGBA16Float, .extent = { kThreads, 1, 1 }, .usage = TextureUsage::Storage, .label = "test.nonUniformStorage" }
            ),
            "texture"
        );
    };
    const std::array<Texture, 2> textures{ storage(), storage() };
    CommandList clear = kit.list(QueueType::Graphics, "test.clearStorage");
    for (const Texture texture : textures)
    {
        test::transition(clear, texture, Layout::Undefined, Layout::CopyDst);
        clear.clearTexture(texture, {}, ClearValue{ .color = { 0.0f, 0.0f, 0.0f, 0.0f } });
        test::transition(clear, texture, Layout::CopyDst, Layout::ShaderWrite);
    }
    kit.run(std::array{ clear });
    const ViewIndex evenView = test::requireCreated(kit.device.createView(textures[0], TextureViewDesc{ .usage = TextureUsage::Storage }), "even view");
    const ViewIndex oddView = test::requireCreated(kit.device.createView(textures[1], TextureViewDesc{ .usage = TextureUsage::Storage }), "odd view");
    runNonUniform(kit, "wTextureMain", NonUniformRoot{ .evenView = static_cast<uint32_t>(evenView), .oddView = static_cast<uint32_t>(oddView) });
    CommandList toCopy = kit.list(QueueType::Graphics, "test.toCopy");
    for (const Texture texture : textures)
    {
        test::transition(toCopy, texture, Layout::ShaderWrite, Layout::CopySrc);
    }
    kit.run(std::array{ toCopy });
    // Each thread stores (1, 0, 0, 1) at its own texel of the view its parity names, and only there.
    const std::array<uint16_t, 4> written{ halfOf(1.0f), 0, 0, halfOf(1.0f) };
    for (uint32_t parity = 0; parity < 2; ++parity)
    {
        CAPTURE(parity);
        std::vector<uint16_t> expected(size_t{ kThreads } * 4, 0);
        for (uint32_t x = parity; x < kThreads; x += 2)
        {
            std::memcpy(&expected[size_t{ x } * 4], written.data(), sizeof(written));
        }
        const std::vector<std::byte> texturesBytes = kit.readTexture(textures[parity], TextureRegion{ .extent = { kThreads, 1, 1 } }, Format::RGBA16Float);
        CHECK(texturesBytes == bytesOf<uint16_t>(expected));
    }
}

TEST_CASE("AbiNonUniform samplerMain samples through a sampler that differs between the threads of a wave", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    // At the centre of a 2x2 texture whose texels hold 0, 0, 0 and 4, the linear sampler returns their mean, 1, and the
    // nearest sampler one of the texels, never 1.
    const ViewIndex view = test::requireCreated(kit.device.createView(quadTexture(kit.device, { 0.0f, 0.0f, 0.0f, 4.0f }), TextureViewDesc{}), "view");
    const SamplerIndex linear = test::requireCreated(
        kit.device.createSampler(
            SamplerDesc{ .filter = SamplerFilter::Linear, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge, .label = "test.linear" }
        ),
        "linear sampler"
    );
    const SamplerIndex nearest = test::requireCreated(
        kit.device.createSampler(
            SamplerDesc{
                .filter = SamplerFilter::Nearest, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge, .label = "test.nearest" }
        ),
        "nearest sampler"
    );
    const std::vector<Float4> untouched(kThreads, Float4{ -1.0f, -1.0f, -1.0f, -1.0f });
    const Buffer output = kit.buffer(kThreads * sizeof(Float4), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<Float4>(untouched));
    runNonUniform(
        kit,
        "samplerMain",
        NonUniformRoot{ .output = kit.device.address(output),
                        .evenView = static_cast<uint32_t>(view),
                        .evenSampler = static_cast<uint32_t>(linear),
                        .oddSampler = static_cast<uint32_t>(nearest) }
    );
    const std::vector<Float4> values = float4sOf(kit.readBuffer(output));
    REQUIRE(values.size() == kThreads);
    const Float4 nearestValue = values[1];
    CHECK((nearestValue == Float4{ 0, 0, 0, 0 } || nearestValue == Float4{ 4, 4, 4, 4 }));
    for (uint32_t thread = 0; thread < kThreads; ++thread)
    {
        CAPTURE(thread);
        CHECK(values[thread] == ((thread & 1) != 0 ? nearestValue : Float4{ 1, 1, 1, 1 }));
    }
}
