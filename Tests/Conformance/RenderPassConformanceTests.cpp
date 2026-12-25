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

TEST_CASE("a pass with a D32FloatS8 attachment clears depth and stencil under the validation layer", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const TextureDesc desc{
        .type = TextureType::Tex2D, .format = Format::D32FloatS8, .extent = { 16, 16, 1 }, .usage = TextureUsage::DepthStencil, .label = "test.depth"
    };
    const Texture texture = test::requireCreated(kit.device.createTexture(desc), "depth texture");
    const std::array colorTargets{ ColorAttachment{ .texture = test::requireCreated(
                                                        kit.device.createTexture(
                                                            TextureDesc{ .type = TextureType::Tex2D,
                                                                         .format = Format::RGBA8Unorm,
                                                                         .extent = { 16, 16, 1 },
                                                                         .usage = TextureUsage::RenderTarget,
                                                                         .label = "test.color" }
                                                        ),
                                                        "color texture"
                                                    ),
                                                    .load = LoadOp::Clear } };
    CommandList list = kit.list(QueueType::Graphics, "test.pass");
    test::transition(list, texture, Layout::Undefined, Layout::DepthStencilWrite);
    test::transition(list, colorTargets[0].texture, Layout::Undefined, Layout::ColorAttachment);
    // Depth discarded and stencil stored, then both stored; a stencil format is never copied (VU-rojo-cmd-0041), so the
    // validation layer is the observer.
    list.beginRenderPass(passOf(
        colorTargets,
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
        DepthAttachment{
            .texture = texture, .load = LoadOp::Clear, .clearDepth = 0.5f, .stencilLoad = LoadOp::Load, .stencilStore = StoreOp::Store, .clearStencil = 0 }
    ));
    list.endRenderPass();
    kit.run(std::array{ list });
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
