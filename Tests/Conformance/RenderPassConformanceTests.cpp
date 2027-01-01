//----------------------------------------------------------------------------------------------------------------------
/// @file RenderPassConformanceTests.cpp
/// @brief Observes render passes on a GPU: the load and store operations, the subresources an attachment names, resolves and depth.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

using namespace rojoRHI;

namespace {
    Extent3D mipExtent(const TextureDesc& desc, uint32_t mip)
    {
        return Extent3D{ std::max(desc.extent.width >> mip, 1u), std::max(desc.extent.height >> mip, 1u), 1 };
    }

    // Adds `Sampled`, which initial data needs (VU-rojo-texture-0020). Returns each subresource's bytes in `TextureData`
    // order, by layer then by mip; the texture starts in `ShaderRead`.
    std::vector<std::vector<std::byte>> fillTexture(
        Device device, TextureDesc desc, uint32_t texelBytes, uint32_t seed, Texture& texture, Placement placement = {}
    )
    {
        desc.usage = desc.usage | TextureUsage::Sampled;
        std::vector<std::vector<std::byte>> bytes;
        std::vector<TextureData> data;
        const uint32_t subresources = desc.mips * desc.layers;
        bytes.reserve(subresources);
        for (uint32_t index = 0; index < subresources; ++index)
        {
            const Extent3D extent = mipExtent(desc, index % desc.mips);
            const uint64_t row = uint64_t{ extent.width } * texelBytes;
            bytes.push_back(test::pattern(row * extent.height, seed + index));
            data.push_back(TextureData{ bytes.back(), row, 0 });
        }
        texture = test::requireCreated(device.createTexture(desc, data, placement), "texture");
        return bytes;
    }

    std::vector<std::byte> readSubresource(test::GpuKit& kit, Texture texture, const TextureDesc& desc, uint32_t mip, uint32_t layer)
    {
        return kit.readTexture(texture, TextureRegion{ .mip = mip, .layer = layer, .layers = 1, .extent = mipExtent(desc, mip) }, desc.format);
    }

    std::vector<std::byte> repeated(std::span<const std::byte> texel, uint64_t count)
    {
        std::vector<std::byte> bytes;
        bytes.reserve(texel.size() * count);
        for (uint64_t i = 0; i < count; ++i)
        {
            bytes.insert(bytes.end(), texel.begin(), texel.end());
        }
        return bytes;
    }

    template<typename T, size_t N> std::vector<std::byte> bytesOf(const std::array<T, N>& values)
    {
        std::vector<std::byte> bytes(sizeof(values));
        std::memcpy(bytes.data(), values.data(), sizeof(values));
        return bytes;
    }

    RenderPassDesc passOf(std::span<const ColorAttachment> colors, Extent3D extent, const DepthAttachment& depth = {})
    {
        return RenderPassDesc{ .colors = colors, .depth = depth, .area = { 0, 0, extent.width, extent.height }, .label = "test.pass" };
    }

    SubresourceRange only(uint32_t mip, uint32_t layer)
    {
        return SubresourceRange{ .baseMip = mip, .mipCount = 1, .baseLayer = layer, .layerCount = 1 };
    }

    // Every 8-bit normalized format holds this exactly: 0.2 and 0.6 are 51 and 153 out of 255.
    constexpr ClearColor kUnormColor{ 1.0f, 0.0f, 0.2f, 0.6f };

    constexpr std::array<uint8_t, 4> kUnormTexel{ 255, 0, 51, 153 };

    // Every float format holds this exactly.
    constexpr ClearColor kFloatColor{ 1.0f, 0.0f, 0.25f, -2.0f };

    struct ClearCase
    {
        Format format;
        uint32_t texelBytes;
        ClearColor clear;
        std::vector<std::byte> texel;
    };

    // A row of four texels: a pass clears it to kUnormColor and a draw colors the texels from kRowFirst on, kRowCount of them.
    constexpr uint32_t kRowWidth = 4;
    constexpr uint32_t kRowFirst = 1;
    constexpr uint32_t kRowCount = 2;
    constexpr std::array<uint8_t, 4> kRowTexel{ 0, 255, 255, 255 };

    // As `ColorRoot` of FormatOracle.slang declares it.
    struct RowRoot
    {
        std::array<float, 4> color;
    };
    static_assert(sizeof(RowRoot) == 16);
    static_assert(std::is_trivially_copyable_v<RowRoot>);

    Pipeline rowPipeline(Device device)
    {
        const ShaderLibrary drawLibrary =
            test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "draw shader library");
        const ShaderLibrary formatLibrary =
            test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("FormatOracle"), "FormatOracle"), "format shader library");
        const std::array targets{ ColorTarget{ .format = Format::RGBA8Unorm } };
        return test::requireCreated(
            device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { drawLibrary, "fullscreenVertexMain" },
                                      .fragment = { formatLibrary, "colorFragmentMain" },
                                      .colors = targets,
                                      .label = "test.rowPipeline" }
            ),
            "row pipeline"
        );
    }

    // Clears `layer` of the target to kUnormColor, then draws kRowTexel over the texels kRowFirst to kRowFirst + kRowCount - 1.
    void recordRowPass(CommandList list, Pipeline pipeline, Texture texture, uint32_t layer)
    {
        const std::array colors{ ColorAttachment{ .texture = texture, .layer = layer, .load = LoadOp::Clear, .clear = kUnormColor } };
        list.beginRenderPass(passOf(colors, Extent3D{ kRowWidth, 1, 1 }));
        list.setViewport(Viewport{ .width = static_cast<float>(kRowWidth), .height = 1.0f });
        list.setPipeline(pipeline);
        list.setScissor(Rect2D{ kRowFirst, 0, kRowCount, 1 });
        list.pushRoot(RowRoot{ { 0.0f, 1.0f, 1.0f, 1.0f } });
        list.draw(3);
        list.endRenderPass();
    }

    std::vector<std::byte> expectedRow()
    {
        std::vector<std::byte> row;
        for (uint32_t texel = 0; texel < kRowWidth; ++texel)
        {
            const bool drawn = texel >= kRowFirst && texel < kRowFirst + kRowCount;
            const std::vector<std::byte> bytes = drawn ? bytesOf(kRowTexel) : bytesOf(kUnormTexel);
            row.insert(row.end(), bytes.begin(), bytes.end());
        }
        return row;
    }
} // namespace

TEST_CASE("a pass with Clear and Store writes the clear color to each color format", "[conformance]")
{
    test::requireGpu();
    // Every texel is exact: the unorm channels are multiples of 1/255 (1/3 of 1023 for RGB10A2), the float ones powers of two.
    const ClearCase format = GENERATE(
        ClearCase{ Format::RGBA8Unorm, 4, kUnormColor, bytesOf(kUnormTexel) },
        ClearCase{ Format::BGRA8Unorm, 4, kUnormColor, bytesOf(std::array<uint8_t, 4>{ 51, 0, 255, 153 }) },
        ClearCase{ Format::R8Unorm, 1, kUnormColor, bytesOf(std::array<uint8_t, 1>{ 255 }) },
        ClearCase{ Format::RGBA16Float, 8, kFloatColor, bytesOf(std::array<uint16_t, 4>{ 0x3C00, 0x0000, 0x3400, 0xC000 }) },
        ClearCase{ Format::RG16Float, 4, ClearColor{ 0.25f, -2.0f, 0.0f, 0.0f }, bytesOf(std::array<uint16_t, 2>{ 0x3400, 0xC000 }) },
        ClearCase{ Format::R16Float, 2, ClearColor{ -2.0f, 0.0f, 0.0f, 0.0f }, bytesOf(std::array<uint16_t, 1>{ 0xC000 }) },
        ClearCase{ Format::R32Float, 4, ClearColor{ 0.25f, 0.0f, 0.0f, 0.0f }, bytesOf(std::array<float, 1>{ 0.25f }) },
        ClearCase{ Format::RGB10A2Unorm, 4, ClearColor{ 1.0f, 1.0f / 3.0f, 0.0f, 1.0f }, bytesOf(std::array<uint32_t, 1>{ 0xC00557FFu }) }
    );
    CAPTURE(static_cast<uint32_t>(format.format));
    test::GpuKit kit;
    const TextureDesc desc{
        .type = TextureType::Tex2D, .format = format.format, .extent = { 16, 8, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target"
    };
    Texture texture;
    fillTexture(kit.device, desc, format.texelBytes, 3, texture);
    CommandList list = kit.list(QueueType::Graphics, "test.pass");
    test::transition(list, texture, Layout::ShaderRead, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .clear = format.clear } };
    list.beginRenderPass(passOf(colors, desc.extent));
    list.endRenderPass();
    test::transition(list, texture, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::vector<std::byte> textureBytes = readSubresource(kit, texture, desc, 0, 0);
    CHECK(textureBytes == repeated(format.texel, 16 * 8));
}

TEST_CASE("two passes on one unsigned-integer target that differ only in clearUint each write their own clear", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const TextureDesc desc{ .format = Format::R32Uint, .extent = { 16, 8, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" };
    const Texture texture = test::requireCreated(kit.device.createTexture(desc), "texture");
    constexpr uint32_t kPitch = 256;
    const Buffer first = kit.buffer(uint64_t{ kPitch } * desc.extent.height, Memory::Readback);
    // The float clears are equal, so only the member an unsigned format takes tells the passes apart.
    constexpr ClearColor kSame{ 1.0f, 1.0f, 1.0f, 1.0f };
    CommandList list = kit.list(QueueType::Graphics, "test.pass");
    test::transition(list, texture, Layout::Undefined, Layout::ColorAttachment);
    const std::array colorsA{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .clear = kSame, .clearUint = { 7, 0, 0, 0 } } };
    list.beginRenderPass(passOf(colorsA, desc.extent));
    list.endRenderPass();
    test::transition(list, texture, Layout::ColorAttachment, Layout::CopySrc);
    list.copyTextureToBuffer(texture, TextureRegion{ .extent = desc.extent }, first, BufferTextureLayout{ .rowPitch = kPitch });
    test::transition(list, texture, Layout::CopySrc, Layout::ColorAttachment);
    const std::array colorsB{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .clear = kSame, .clearUint = { 16'777'216, 0, 0, 0 } } };
    list.beginRenderPass(passOf(colorsB, desc.extent));
    list.endRenderPass();
    test::transition(list, texture, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::vector<std::byte> padded = kit.read(first);
    std::vector<std::byte> firstRows;
    for (uint32_t row = 0; row < desc.extent.height; ++row)
    {
        firstRows.insert(firstRows.end(), padded.begin() + row * kPitch, padded.begin() + row * kPitch + desc.extent.width * 4);
    }
    CHECK(firstRows == repeated(bytesOf(std::array<uint32_t, 1>{ 7 }), 16 * 8));
    const std::vector<std::byte> textureBytes = readSubresource(kit, texture, desc, 0, 0);
    CHECK(textureBytes == repeated(bytesOf(std::array<uint32_t, 1>{ 16'777'216 }), 16 * 8));
}

TEST_CASE("a pass with Load and Store keeps the attachment's contents", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const TextureDesc desc{
        .type = TextureType::Tex2D, .format = Format::RGBA16Float, .extent = { 16, 16, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target"
    };
    Texture texture;
    const std::vector<std::vector<std::byte>> initial = fillTexture(kit.device, desc, 8, 20, texture);
    CommandList list = kit.list(QueueType::Graphics, "test.pass");
    test::transition(list, texture, Layout::ShaderRead, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Load, .store = StoreOp::Store, .clear = kFloatColor } };
    list.beginRenderPass(passOf(colors, desc.extent));
    list.endRenderPass();
    test::transition(list, texture, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::vector<std::byte> textureBytes = readSubresource(kit, texture, desc, 0, 0);
    CHECK(textureBytes == initial[0]);
}

TEST_CASE("a pass clears only the mip and layer it names, and a cube face as a layer", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const std::vector<std::byte> texel = bytesOf(kUnormTexel);
    SECTION("a mip and a layer of an array texture, dedicated or placed")
    {
        const bool placed = GENERATE(false, true);
        CAPTURE(placed);
        const TextureDesc desc{ .type = TextureType::Tex2DArray,
                                .format = Format::RGBA8Unorm,
                                .extent = { 16, 16, 1 },
                                .mips = 3,
                                .layers = 3,
                                .usage = TextureUsage::RenderTarget | TextureUsage::Sampled,
                                .label = "test.array" };
        Placement placement;
        if (placed)
        {
            // One alignment into its heap, so the texture does not start at the heap's start.
            const PlacementRequirements requirements = kit.device.placementRequirements(desc);
            placement = Placement{
                test::requireCreated(kit.device.createHeap(HeapDesc{ .size = requirements.alignment + requirements.size, .label = "test.heap" }), "heap"),
                requirements.alignment
            };
        }
        Texture texture;
        const std::vector<std::vector<std::byte>> initial = fillTexture(kit.device, desc, 4, 30, texture, placement);
        CommandList list = kit.list(QueueType::Graphics, "test.pass");
        test::transition(list, texture, Layout::ShaderRead, Layout::ColorAttachment, only(1, 2));
        const std::array colors{ ColorAttachment{ .texture = texture, .mip = 1, .layer = 2, .load = LoadOp::Clear, .clear = kUnormColor } };
        list.beginRenderPass(passOf(colors, mipExtent(desc, 1)));
        list.endRenderPass();
        test::transition(list, texture, Layout::ColorAttachment, Layout::CopySrc, only(1, 2));
        // Every other subresource stays in ShaderRead from its initial data, and the copies that read it back need CopySrc.
        for (uint32_t layer = 0; layer < desc.layers; ++layer)
        {
            for (uint32_t mip = 0; mip < desc.mips; ++mip)
            {
                if (mip != 1 || layer != 2)
                {
                    test::transition(list, texture, Layout::ShaderRead, Layout::CopySrc, only(mip, layer));
                }
            }
        }
        kit.run(std::array{ list });
        for (uint32_t layer = 0; layer < desc.layers; ++layer)
        {
            for (uint32_t mip = 0; mip < desc.mips; ++mip)
            {
                CAPTURE(layer, mip);
                const Extent3D extent = mipExtent(desc, mip);
                const std::vector<std::byte> expected =
                    mip == 1 && layer == 2 ? repeated(texel, uint64_t{ extent.width } * extent.height) : initial[layer * desc.mips + mip];
                const std::vector<std::byte> textureBytes = readSubresource(kit, texture, desc, mip, layer);
                CHECK(textureBytes == expected);
            }
        }
    }
    SECTION("a face of a cube")
    {
        const TextureDesc desc{ .type = TextureType::Cube,
                                .format = Format::RGBA8Unorm,
                                .extent = { 8, 8, 1 },
                                .layers = 6,
                                .usage = TextureUsage::RenderTarget,
                                .label = "test.cube" };
        Texture texture;
        const std::vector<std::vector<std::byte>> initial = fillTexture(kit.device, desc, 4, 40, texture);
        CommandList list = kit.list(QueueType::Graphics, "test.pass");
        test::transition(list, texture, Layout::ShaderRead, Layout::ColorAttachment, only(0, 4));
        const std::array colors{ ColorAttachment{ .texture = texture, .layer = 4, .load = LoadOp::Clear, .clear = kUnormColor } };
        list.beginRenderPass(passOf(colors, desc.extent));
        list.endRenderPass();
        test::transition(list, texture, Layout::ColorAttachment, Layout::CopySrc, only(0, 4));
        // Every other face stays in ShaderRead from its initial data, and the copies that read it back need CopySrc.
        for (uint32_t face = 0; face < desc.layers; ++face)
        {
            if (face != 4)
            {
                test::transition(list, texture, Layout::ShaderRead, Layout::CopySrc, only(0, face));
            }
        }
        kit.run(std::array{ list });
        for (uint32_t face = 0; face < 6; ++face)
        {
            CAPTURE(face);
            const std::vector<std::byte> textureBytes = readSubresource(kit, texture, desc, 0, face);
            CHECK(textureBytes == (face == 4 ? repeated(texel, 8 * 8) : initial[face]));
        }
    }
}

TEST_CASE("a pass clears every color attachment it names, with its own clear color", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const TextureDesc desc{
        .type = TextureType::Tex2D, .format = Format::RGBA8Unorm, .extent = { 8, 8, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target"
    };
    std::array<Texture, 8> textures{};
    std::array<ColorAttachment, 8> colors{};
    std::array<std::array<uint8_t, 4>, 8> texels{};
    CommandList list = kit.list(QueueType::Graphics, "test.pass");
    const uint32_t count = std::min<uint32_t>(8, kit.device.capabilities().limits.maxColorAttachments);
    for (uint32_t i = 0; i < count; ++i)
    {
        fillTexture(kit.device, desc, 4, 50 + i, textures[i]);
        test::transition(list, textures[i], Layout::ShaderRead, Layout::ColorAttachment);
        // Each channel a multiple of 1/255, distinct per attachment.
        texels[i] = { static_cast<uint8_t>(20 + 25 * i), static_cast<uint8_t>(230 - 25 * i), static_cast<uint8_t>(3 * i + 1), 255 };
        const ClearColor clear{ texels[i][0] / 255.0f, texels[i][1] / 255.0f, texels[i][2] / 255.0f, 1.0f };
        colors[i] = ColorAttachment{ .texture = textures[i], .load = LoadOp::Clear, .clear = clear };
    }
    list.beginRenderPass(passOf(std::span(colors).first(count), desc.extent));
    list.endRenderPass();
    for (const Texture texture : std::span(textures).first(count))
    {
        test::transition(list, texture, Layout::ColorAttachment, Layout::CopySrc);
    }
    kit.run(std::array{ list });
    for (uint32_t i = 0; i < count; ++i)
    {
        CAPTURE(i);
        const std::vector<std::byte> texturesBytes = readSubresource(kit, textures[i], desc, 0, 0);
        CHECK(texturesBytes == repeated(bytesOf(texels[i]), 8 * 8));
    }
}

TEST_CASE("a pass with Clear and a resolve target writes the clear color to the resolve target", "[conformance]")
{
    test::requireGpu();
    const StoreOp store = GENERATE(StoreOp::DontCare, StoreOp::Store);
    CAPTURE(static_cast<uint32_t>(store));
    test::GpuKit kit;
    const TextureDesc desc{
        .type = TextureType::Tex2D, .format = Format::RGBA8Unorm, .extent = { 16, 16, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.resolve"
    };
    Texture resolve;
    fillTexture(kit.device, desc, 4, 60, resolve);
    TextureDesc multisampleDesc = desc;
    multisampleDesc.samples = 4;
    multisampleDesc.label = "test.multisample";
    const Texture multisample = test::requireCreated(kit.device.createTexture(multisampleDesc), "multisample texture");
    CommandList list = kit.list(QueueType::Graphics, "test.pass");
    test::transition(list, multisample, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, resolve, Layout::ShaderRead, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = multisample, .load = LoadOp::Clear, .store = store, .clear = kUnormColor, .resolve = resolve } };
    list.beginRenderPass(passOf(colors, desc.extent));
    list.endRenderPass();
    test::transition(list, resolve, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::vector<std::byte> resolveBytes = readSubresource(kit, resolve, desc, 0, 0);
    CHECK(resolveBytes == repeated(bytesOf(kUnormTexel), 16 * 16));
}

TEST_CASE("a pass clears a D32Float depth attachment to its clear depth", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const TextureDesc desc{
        .type = TextureType::Tex2D, .format = Format::D32Float, .extent = { 16, 8, 1 }, .usage = TextureUsage::DepthStencil, .label = "test.depth"
    };
    Texture texture;
    fillTexture(kit.device, desc, 4, 70, texture);
    CommandList list = kit.list(QueueType::Graphics, "test.pass");
    test::transition(list, texture, Layout::ShaderRead, Layout::DepthStencilWrite);
    list.beginRenderPass(passOf({}, desc.extent, DepthAttachment{ .texture = texture, .load = LoadOp::Clear, .clearDepth = 0.375f }));
    list.endRenderPass();
    test::transition(list, texture, Layout::DepthStencilWrite, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::vector<std::byte> textureBytes = readSubresource(kit, texture, desc, 0, 0);
    CHECK(textureBytes == repeated(bytesOf(std::array<float, 1>{ 0.375f }), 16 * 8));
}

TEST_CASE("a D32FloatS8 attachment keeps cleared stencil across a depth clear, and draws observe both", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    constexpr uint32_t kEdge = 16;
    constexpr uint32_t kHalf = kEdge / 2;
    const TextureDesc desc{ .format = Format::D32FloatS8, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::DepthStencil, .label = "test.depth" };
    const TextureDesc colorDesc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.color" };
    const Texture texture = test::requireCreated(kit.device.createTexture(desc), "depth texture");
    const Texture color = test::requireCreated(kit.device.createTexture(colorDesc), "color texture");
    const ShaderLibrary drawLibrary =
        test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "draw shader library");
    const ShaderLibrary formatLibrary =
        test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("FormatOracle"), "FormatOracle"), "format shader library");

    struct ColorRoot
    {
        std::array<float, 4> color;
    };
    static_assert(sizeof(ColorRoot) == 16);
    static_assert(std::is_trivially_copyable_v<ColorRoot>);
    static_assert(std::is_standard_layout_v<ColorRoot>);

    constexpr ClearColor kClear{ 0.0f, 0.0f, 0.0f, 1.0f };
    constexpr std::array<uint8_t, 4> kClearTexel{ 0, 0, 0, 255 };
    constexpr ColorRoot kStencilPassColor{ { 0.0f, 1.0f, 0.0f, 1.0f } };
    constexpr std::array<uint8_t, 4> kStencilPassTexel{ 0, 255, 0, 255 };
    constexpr ColorRoot kStencilFailColor{ { 1.0f, 0.0f, 0.0f, 1.0f } };
    constexpr ColorRoot kDepthFrontColor{ { 0.0f, 0.0f, 1.0f, 1.0f } };
    constexpr std::array<uint8_t, 4> kDepthFrontTexel{ 0, 0, 255, 255 };
    constexpr ColorRoot kDepthBackColor{ { 1.0f, 1.0f, 0.0f, 1.0f } };

    const std::array colorFormatTargets{ ColorTarget{ .format = Format::RGBA8Unorm } };
    constexpr StencilFaceState kStencilEqual{ .compare = CompareOp::Equal };
    const Pipeline stencilPipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { drawLibrary, "fullscreenVertexMain" },
                                  .fragment = { formatLibrary, "colorFragmentMain" },
                                  .depthStencil = { .stencilTest = true, .stencilWriteMask = 0, .front = kStencilEqual, .back = kStencilEqual },
                                  .colors = colorFormatTargets,
                                  .depthFormat = Format::D32FloatS8,
                                  .label = "test.stencilEqual" }
        ),
        "stencil pipeline"
    );
    const Pipeline depthPipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { drawLibrary, "fullscreenVertexMain" },
                                  .fragment = { formatLibrary, "colorFragmentMain" },
                                  .depthStencil = { .depthTest = true, .depthCompare = CompareOp::Greater },
                                  .colors = colorFormatTargets,
                                  .depthFormat = Format::D32FloatS8,
                                  .label = "test.depthGreater" }
        ),
        "depth pipeline"
    );

    const std::array firstColorTargets{ ColorAttachment{ .texture = color, .load = LoadOp::Clear } };
    const std::array observeColorTargets{ ColorAttachment{ .texture = color, .load = LoadOp::Clear, .clear = kClear } };
    CommandList list = kit.list(QueueType::Graphics, "test.pass");
    test::transition(list, texture, Layout::Undefined, Layout::DepthStencilWrite);
    test::transition(list, color, Layout::Undefined, Layout::ColorAttachment);
    // Pass 1 discards depth and stores stencil 7. Pass 2 clears depth to 0.25 while loading
    // stencil, so its default clearStencil (0) must be ignored, and stores both planes.
    list.beginRenderPass(passOf(
        firstColorTargets,
        desc.extent,
        DepthAttachment{ .texture = texture,
                         .load = LoadOp::Clear,
                         .store = StoreOp::DontCare,
                         .clearDepth = 1.0f,
                         .stencilLoad = LoadOp::Clear,
                         .stencilStore = StoreOp::Store,
                         .clearStencil = 7 }
    ));
    list.endRenderPass();
    test::transition(list, texture, Layout::DepthStencilWrite, Layout::DepthStencilWrite);
    list.beginRenderPass(passOf(
        {},
        desc.extent,
        DepthAttachment{ .texture = texture, .load = LoadOp::Clear, .clearDepth = 0.25f, .stencilLoad = LoadOp::Load, .stencilStore = StoreOp::Store }
    ));
    list.endRenderPass();
    test::transition(list, texture, Layout::DepthStencilWrite, Layout::DepthStencilWrite);
    test::transition(list, color, Layout::ColorAttachment, Layout::ColorAttachment);
    // Pass 3 loads both planes without writing them; a stencil format is never copied
    // (VU-rojo-cmd-0041), so draws observe the loaded values through the color target.
    list.beginRenderPass(
        passOf(observeColorTargets, desc.extent, DepthAttachment{ .texture = texture, .store = StoreOp::DontCare, .stencilLoad = LoadOp::Load })
    );
    // Top half tests stencil == ref: left (ref 7) draws green, right (ref 0) stays clear
    // instead of red. A wrong clear, lost load or always-passing stencil test fails.
    list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
    list.setPipeline(stencilPipeline);
    list.setStencilReference(7);
    list.setScissor(Rect2D{ 0, 0, kHalf, kHalf });
    list.pushRoot(kStencilPassColor);
    list.draw(3);
    list.setStencilReference(0);
    list.setScissor(Rect2D{ kHalf, 0, kHalf, kHalf });
    list.pushRoot(kStencilFailColor);
    list.draw(3);
    // Bottom half tests reverse-Z Greater against 0.25 using clip z = 0.5 mapped to
    // (minDepth + maxDepth) / 2: left (0.375) draws blue, right (0.125) stays clear instead
    // of yellow. A mirrored (0.75), squared (0.0625), zero or pass 1's 1.0 clear fails.
    list.setPipeline(depthPipeline);
    list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge), .minDepth = 0.25f, .maxDepth = 0.5f });
    list.setScissor(Rect2D{ 0, kHalf, kHalf, kHalf });
    list.pushRoot(kDepthFrontColor);
    list.draw(3);
    list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge), .maxDepth = 0.25f });
    list.setScissor(Rect2D{ kHalf, kHalf, kHalf, kHalf });
    list.pushRoot(kDepthBackColor);
    list.draw(3);
    list.endRenderPass();
    test::transition(list, color, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    const std::vector<std::byte> clearHalf = repeated(bytesOf(kClearTexel), kHalf);
    auto rowOf = [&](const std::array<uint8_t, 4>& left) {
        std::vector<std::byte> row = repeated(bytesOf(left), kHalf);
        row.insert(row.end(), clearHalf.begin(), clearHalf.end());
        return row;
    };
    std::vector<std::byte> expected = repeated(rowOf(kStencilPassTexel), kHalf);
    const std::vector<std::byte> depthHalf = repeated(rowOf(kDepthFrontTexel), kHalf);
    expected.insert(expected.end(), depthHalf.begin(), depthHalf.end());
    const std::vector<std::byte> textureBytes = readSubresource(kit, color, colorDesc, 0, 0);
    CHECK(textureBytes == expected);
}

TEST_CASE("back-to-back passes on one target with a barrier between them keep the second's clear", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const TextureDesc desc{
        .type = TextureType::Tex2D, .format = Format::RGBA8Unorm, .extent = { 16, 16, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target"
    };
    Texture texture;
    fillTexture(kit.device, desc, 4, 80, texture);
    CommandList list = kit.list(QueueType::Graphics, "test.pass");
    test::transition(list, texture, Layout::ShaderRead, Layout::ColorAttachment);
    const std::array first{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .clear = ClearColor{ 0.0f, 1.0f, 0.0f, 1.0f } } };
    list.beginRenderPass(passOf(first, desc.extent));
    list.endRenderPass();
    test::transition(list, texture, Layout::ColorAttachment, Layout::ColorAttachment);
    const std::array second{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .clear = kUnormColor } };
    list.beginRenderPass(passOf(second, desc.extent));
    list.endRenderPass();
    test::transition(list, texture, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::vector<std::byte> textureBytes = readSubresource(kit, texture, desc, 0, 0);
    CHECK(textureBytes == repeated(bytesOf(kUnormTexel), 16 * 16));
}

TEST_CASE("Tex1D with RenderTarget usage is refused on Metal 4 and rendered into on D3D12 and Vulkan", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const TextureDesc desc{
        .type = TextureType::Tex1D, .format = Format::RGBA8Unorm, .extent = { kRowWidth, 1, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.row"
    };
    const Result<Texture> created = kit.device.createTexture(desc);
    if (test::refusesOneDimensionalRenderTargets())
    {
        // Metal's validation layer ends the process at the first pass that attaches a 1D texture, so nothing is recorded here:
        // a texture that exists on this backend stops the case before any GPU work.
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().category == ErrorCategory::Unsupported);
        return;
    }
    const Texture texture = test::requireCreated(created, "row texture");
    const Pipeline pipeline = rowPipeline(kit.device);
    CommandList list = kit.list(QueueType::Graphics, "test.pass");
    test::transition(list, texture, Layout::Undefined, Layout::ColorAttachment);
    recordRowPass(list, pipeline, texture, 0);
    test::transition(list, texture, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::vector<std::byte> textureBytes = readSubresource(kit, texture, desc, 0, 0);
    CHECK(textureBytes == expectedRow());
}

TEST_CASE("Tex1DArray with RenderTarget usage is refused on Metal 4 and one layer is rendered into on D3D12 and Vulkan", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    constexpr uint32_t kLayers = 3;
    constexpr uint32_t kTargetLayer = 1;
    const TextureDesc desc{ .type = TextureType::Tex1DArray,
                            .format = Format::RGBA8Unorm,
                            .extent = { kRowWidth, 1, 1 },
                            .layers = kLayers,
                            .usage = TextureUsage::RenderTarget,
                            .label = "test.rows" };
    if (test::refusesOneDimensionalRenderTargets())
    {
        // See the Tex1D case: no pass, clear or draw is recorded where creation is refused, and a texture that exists stops the case.
        const Result<Texture> created = kit.device.createTexture(desc);
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().category == ErrorCategory::Unsupported);
        return;
    }
    // Initial data makes the other layers hold texels the pass must leave alone, and adds Sampled.
    Texture texture;
    const std::vector<std::vector<std::byte>> initial = fillTexture(kit.device, desc, 4, 90, texture);
    REQUIRE(initial.size() == kLayers);
    const Pipeline pipeline = rowPipeline(kit.device);
    CommandList list = kit.list(QueueType::Graphics, "test.pass");
    test::transition(list, texture, Layout::ShaderRead, Layout::ColorAttachment, only(0, kTargetLayer));
    recordRowPass(list, pipeline, texture, kTargetLayer);
    for (uint32_t layer = 0; layer < kLayers; ++layer)
    {
        test::transition(list, texture, layer == kTargetLayer ? Layout::ColorAttachment : Layout::ShaderRead, Layout::CopySrc, only(0, layer));
    }
    kit.run(std::array{ list });
    for (uint32_t layer = 0; layer < kLayers; ++layer)
    {
        CAPTURE(layer);
        const std::vector<std::byte> layerBytes = readSubresource(kit, texture, desc, 0, layer);
        CHECK(layerBytes == (layer == kTargetLayer ? expectedRow() : initial[layer]));
    }
}
