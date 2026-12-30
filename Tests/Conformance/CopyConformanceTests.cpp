//----------------------------------------------------------------------------------------------------------------------
/// @file CopyConformanceTests.cpp
/// @brief Observes the copies of chapter 07 on a GPU: the bytes each one moves and the neighbours it leaves alone.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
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
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    void move(CommandList list, Texture texture, Layout from, Layout to)
    {
        const auto use = [](Layout layout) -> std::pair<Stage, Access> {
            switch (layout)
            {
            case Layout::ShaderRead: return { Stage::FragmentShader | Stage::ComputeShader, Access::ShaderRead };
            case Layout::CopySrc: return { Stage::Copy, Access::CopyRead };
            case Layout::CopyDst: return { Stage::Copy, Access::CopyWrite };
            default: return { Stage::None, Access::None };
            }
        };
        const auto [srcStage, srcAccess] = use(from);
        const auto [dstStage, dstAccess] = use(to);
        const std::array<TextureBarrier, 1> barriers{ TextureBarrier{ .texture = texture,
                                                                      .srcStage = srcStage,
                                                                      .srcAccess = srcAccess,
                                                                      .dstStage = dstStage,
                                                                      .dstAccess = dstAccess,
                                                                      .oldLayout = from,
                                                                      .newLayout = to } };
        list.barrier({}, {}, barriers);
    }

    void blit(
        std::vector<std::byte>& target,
        uint64_t targetOffset,
        uint64_t targetPitch,
        std::span<const std::byte> source,
        uint64_t sourceOffset,
        uint64_t sourcePitch,
        uint64_t rowBytes,
        uint64_t rows
    )
    {
        for (uint64_t row = 0; row < rows; ++row)
        {
            std::memcpy(target.data() + targetOffset + row * targetPitch, source.data() + sourceOffset + row * sourcePitch, rowBytes);
        }
    }

    // Every subresource holds distinct tight rows of texels (or of blocks of `blockEdge` texels), returned in `TextureData`
    // order.
    std::vector<std::vector<std::byte>> fillTexture(
        Device device, const TextureDesc& desc, uint32_t texelBytes, uint32_t seed, Texture& texture, uint32_t blockEdge = 1
    )
    {
        std::vector<std::vector<std::byte>> bytes;
        std::vector<TextureData> data;
        const uint32_t subresources = desc.mips * desc.layers;
        bytes.reserve(subresources);
        for (uint32_t index = 0; index < subresources; ++index)
        {
            const uint32_t mip = index % desc.mips;
            const uint32_t width = std::max(desc.extent.width >> mip, 1u);
            const uint32_t height = std::max(desc.extent.height >> mip, 1u);
            const uint32_t depth = desc.type == TextureType::Tex3D ? std::max(desc.extent.depth >> mip, 1u) : 1u;
            const uint64_t row = uint64_t{ (width + blockEdge - 1) / blockEdge } * texelBytes;
            const uint64_t rows = (height + blockEdge - 1) / blockEdge;
            bytes.push_back(test::pattern(row * rows * depth, seed + index));
            data.push_back(TextureData{ bytes.back(), row, desc.type == TextureType::Tex3D ? row * rows : 0 });
        }
        texture = test::requireCreated(device.createTexture(desc, data), "texture");
        return bytes;
    }

    TextureRegion wholeMip(uint32_t mip, uint32_t layers, uint32_t width, uint32_t height, uint32_t depth = 1)
    {
        return TextureRegion{
            .mip = mip, .layer = 0, .layers = layers, .extent = { std::max(width >> mip, 1u), std::max(height >> mip, 1u), std::max(depth >> mip, 1u) }
        };
    }

    std::vector<std::byte> layersOf(const std::vector<std::vector<std::byte>>& bytes, uint32_t mip, uint32_t mips, uint32_t layers)
    {
        std::vector<std::byte> joined;
        for (uint32_t layer = 0; layer < layers; ++layer)
        {
            const std::vector<std::byte>& part = bytes[layer * mips + mip];
            joined.insert(joined.end(), part.begin(), part.end());
        }
        return joined;
    }
} // namespace

TEST_CASE("copyBuffer moves bytes between buffers on the Graphics, Compute and Copy queues", "[conformance]")
{
    test::requireGpu();
    const QueueType type = GENERATE(QueueType::Graphics, QueueType::Compute, QueueType::Copy);
    CAPTURE(static_cast<int>(type));
    test::GpuKit kit;
    const std::vector<std::byte> source = test::pattern(256, 1);
    const std::vector<std::byte> background = test::pattern(512, 2);
    const Buffer upload = kit.buffer(256, Memory::Upload, BufferUsage::None, source);
    const Buffer gpu = kit.buffer(512, Memory::Gpu, BufferUsage::None, background);
    const Buffer readback = kit.buffer(256, Memory::Readback);
    CommandList list = kit.list(type, "test.copy");
    // From an Upload buffer into a Gpu one, and straight into a Readback one.
    list.copyBuffer(upload, 64, gpu, 128, 128);
    list.copyBuffer(upload, 0, readback, 0, 256);
    kit.run(std::array{ list });
    std::vector<std::byte> expected = background;
    std::memcpy(expected.data() + 128, source.data() + 64, 128);
    const std::vector<std::byte> gpuBytes = kit.readBuffer(gpu, type);
    CHECK(gpuBytes == expected);
    const std::vector<std::byte> readbackBytes = kit.read(readback);
    CHECK(readbackBytes == source);
}

TEST_CASE("copyBuffer within one buffer copies between disjoint ranges", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const std::vector<std::byte> initial = test::pattern(1024, 3);
    const Buffer buffer = kit.buffer(1024, Memory::Gpu, BufferUsage::None, initial);
    CommandList list = kit.list(QueueType::Graphics, "test.copy");
    list.copyBuffer(buffer, 4, buffer, 512, 100);
    kit.run(std::array{ list });
    std::vector<std::byte> expected = initial;
    std::memcpy(expected.data() + 512, initial.data() + 4, 100);
    const std::vector<std::byte> bufferBytes = kit.readBuffer(buffer);
    CHECK(bufferBytes == expected);
}

TEST_CASE("copyBufferToTexture writes a region of one mip with rows rowPitch apart from a 512-byte offset", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const TextureDesc desc{ .format = Format::RGBA8Unorm, .extent = { 16, 16, 1 }, .mips = 3, .usage = TextureUsage::Sampled, .label = "test.texture" };
    Texture texture;
    const std::vector<std::vector<std::byte>> initial = fillTexture(kit.device, desc, 4, 10, texture);
    const std::vector<std::byte> source = test::pattern(512 + 3 * 256, 5);
    const Buffer upload = kit.buffer(source.size(), Memory::Upload, BufferUsage::None, source);
    CommandList list = kit.list(QueueType::Graphics, "test.copy");
    const TextureRegion region{ .mip = 1, .offset = { 2, 1, 0 }, .extent = { 4, 3, 1 } };
    move(list, texture, Layout::ShaderRead, Layout::CopyDst);
    list.copyBufferToTexture(upload, BufferTextureLayout{ .offset = 512, .rowPitch = 256 }, texture, region);
    move(list, texture, Layout::CopyDst, Layout::CopySrc);
    kit.run(std::array{ list });
    // Mip 1 is 8 texels wide: 32 bytes a row.
    std::vector<std::byte> expected = initial[1];
    blit(expected, 1 * 32 + 2 * 4, 32, source, 512, 256, 4 * 4, 3);
    const std::vector<std::byte> textureBytes = kit.readTexture(texture, wholeMip(1, 1, 16, 16), Format::RGBA8Unorm);
    CHECK(textureBytes == expected);
    const std::vector<std::byte> textureBytes2 = kit.readTexture(texture, wholeMip(0, 1, 16, 16), Format::RGBA8Unorm);
    CHECK(textureBytes2 == initial[0]);
    const std::vector<std::byte> textureBytes3 = kit.readTexture(texture, wholeMip(2, 1, 16, 16), Format::RGBA8Unorm);
    CHECK(textureBytes3 == initial[2]);
}

TEST_CASE("copyBufferToTexture writes array layers, cube faces and 3D slices with rowsPerImage padding", "[conformance]")
{
    test::requireGpu();
    const TextureType type = GENERATE(TextureType::Tex2DArray, TextureType::Cube, TextureType::Tex3D);
    CAPTURE(static_cast<int>(type));
    test::GpuKit kit;
    const bool volume = type == TextureType::Tex3D;
    const uint32_t layers = type == TextureType::Tex2DArray ? 4 : (type == TextureType::Cube ? 6 : 1);
    const TextureDesc desc{ .type = type,
                            .format = Format::RGBA8Unorm,
                            .extent = { 8, 8, volume ? 4u : 1u },
                            .layers = layers,
                            .usage = TextureUsage::Sampled,
                            .label = "test.texture" };
    Texture texture;
    const std::vector<std::vector<std::byte>> initial = fillTexture(kit.device, desc, 4, 20, texture);
    // Five texels by four rows of each image, from layer 1 (face 2) or slice 1, three images; images six rows apart.
    TextureRegion region{ .offset = { 1, 2, 0 }, .extent = { 5, 4, 1 } };
    if (volume)
    {
        region.offset.z = 1;
        region.extent.depth = 3;
    }
    else
    {
        region.layer = type == TextureType::Cube ? 2 : 1;
        region.layers = 3;
    }
    const BufferTextureLayout layout{ .offset = 512, .rowPitch = 256, .rowsPerImage = 6 };
    const uint64_t imageBytes = 256 * 6;
    const std::vector<std::byte> source = test::pattern(512 + 3 * imageBytes, 7);
    const Buffer upload = kit.buffer(source.size(), Memory::Upload, BufferUsage::None, source);
    CommandList list = kit.list(QueueType::Graphics, "test.copy");
    move(list, texture, Layout::ShaderRead, Layout::CopyDst);
    list.copyBufferToTexture(upload, layout, texture, region);
    move(list, texture, Layout::CopyDst, Layout::CopySrc);
    kit.run(std::array{ list });
    // Each image of the texture is 8 rows of 32 bytes; the region's images are consecutive layers or slices.
    std::vector<std::byte> expected = volume ? initial[0] : layersOf(initial, 0, 1, layers);
    const uint64_t firstImage = volume ? region.offset.z : region.layer;
    for (uint64_t image = 0; image < 3; ++image)
    {
        blit(expected, (firstImage + image) * 256 + 2 * 32 + 1 * 4, 32, source, 512 + image * imageBytes, 256, 5 * 4, 4);
    }
    const std::vector<std::byte> textureBytes = kit.readTexture(texture, wholeMip(0, layers, 8, 8, volume ? 4 : 1), Format::RGBA8Unorm);
    CHECK(textureBytes == expected);
}

TEST_CASE("copyBufferToTexture writes BC1 blocks", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    if (!kit.device.formatCapabilities(Format::BC1Unorm).sampled)
    {
        SKIP("the device does not sample BC1Unorm");
    }
    // 12 by 12 texels: 3 by 3 blocks at mip 0, and 6 by 6 texels (2 by 2 blocks, the last ones partly outside) at mip 1.
    const TextureDesc desc{ .format = Format::BC1Unorm, .extent = { 12, 12, 1 }, .mips = 2, .usage = TextureUsage::Sampled, .label = "test.bc1" };
    Texture texture;
    const std::vector<std::vector<std::byte>> initial = fillTexture(kit.device, desc, 8, 30, texture, 4);
    const std::vector<std::byte> source = test::pattern(1024, 9);
    const Buffer upload = kit.buffer(source.size(), Memory::Upload, BufferUsage::None, source);
    CommandList list = kit.list(QueueType::Graphics, "test.copy");
    // Two by two blocks of mip 0 from block (1, 1), and the last block of mip 1, a region reaching the mip's 6-texel edge.
    move(list, texture, Layout::ShaderRead, Layout::CopyDst);
    list.copyBufferToTexture(
        upload, BufferTextureLayout{ .offset = 0, .rowPitch = 256 }, texture, TextureRegion{ .offset = { 4, 4, 0 }, .extent = { 8, 8, 1 } }
    );
    list.copyBufferToTexture(
        upload, BufferTextureLayout{ .offset = 512, .rowPitch = 256 }, texture, TextureRegion{ .mip = 1, .offset = { 4, 4, 0 }, .extent = { 2, 2, 1 } }
    );
    move(list, texture, Layout::CopyDst, Layout::CopySrc);
    kit.run(std::array{ list });
    std::vector<std::byte> mip0 = initial[0];
    blit(mip0, 1 * 24 + 1 * 8, 24, source, 0, 256, 2 * 8, 2);
    std::vector<std::byte> mip1 = initial[1];
    blit(mip1, 1 * 16 + 1 * 8, 16, source, 512, 256, 8, 1);
    const std::vector<std::byte> textureBytes = kit.readTexture(texture, wholeMip(0, 1, 12, 12), Format::BC1Unorm);
    CHECK(textureBytes == mip0);
    const std::vector<std::byte> textureBytes2 = kit.readTexture(texture, wholeMip(1, 1, 12, 12), Format::BC1Unorm);
    CHECK(textureBytes2 == mip1);
}

TEST_CASE("copyTextureToBuffer leaves the padding between rows and images untouched", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const TextureDesc desc{ .type = TextureType::Tex2DArray,
                            .format = Format::RGBA8Unorm,
                            .extent = { 4, 4, 1 },
                            .layers = 2,
                            .usage = TextureUsage::Sampled,
                            .label = "test.texture" };
    Texture texture;
    const std::vector<std::vector<std::byte>> initial = fillTexture(kit.device, desc, 4, 40, texture);
    const uint64_t imageBytes = 256 * 6;
    const uint64_t size = 512 + 2 * imageBytes;
    const Buffer readback = kit.buffer(size, Memory::Readback);
    std::memset(kit.device.cpuPointer(readback), 0xCD, size);
    CommandList list = kit.list(QueueType::Graphics, "test.copy");
    move(list, texture, Layout::ShaderRead, Layout::CopySrc);
    list.copyTextureToBuffer(
        texture, TextureRegion{ .layers = 2, .extent = { 4, 4, 1 } }, readback, BufferTextureLayout{ .offset = 512, .rowPitch = 256, .rowsPerImage = 6 }
    );
    kit.run(std::array{ list });
    std::vector<std::byte> expected(size, std::byte{ 0xCD });
    for (uint64_t layer = 0; layer < 2; ++layer)
    {
        blit(expected, 512 + layer * imageBytes, 256, initial[layer], 0, 16, 16, 4);
    }
    const std::vector<std::byte> readbackBytes = kit.read(readback);
    CHECK(readbackBytes == expected);
}

TEST_CASE("copyTexture copies regions between mips and layers of two textures", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const TextureDesc sourceDesc{ .type = TextureType::Tex2DArray,
                                  .format = Format::RGBA8Unorm,
                                  .extent = { 16, 16, 1 },
                                  .mips = 2,
                                  .layers = 2,
                                  .usage = TextureUsage::Sampled,
                                  .label = "test.source" };
    TextureDesc targetDesc = sourceDesc;
    targetDesc.layers = 3;
    targetDesc.label = "test.target";
    Texture source;
    Texture target;
    const std::vector<std::vector<std::byte>> sourceBytes = fillTexture(kit.device, sourceDesc, 4, 50, source);
    const std::vector<std::vector<std::byte>> targetBytes = fillTexture(kit.device, targetDesc, 4, 60, target);
    CommandList list = kit.list(QueueType::Graphics, "test.copy");
    // Mip 1 of both source layers (8 texels wide) into mip 0 of target layers 1 and 2 (16 texels wide).
    move(list, source, Layout::ShaderRead, Layout::CopySrc);
    move(list, target, Layout::ShaderRead, Layout::CopyDst);
    list.copyTexture(
        source,
        TextureRegion{ .mip = 1, .layer = 0, .layers = 2, .offset = { 1, 1, 0 }, .extent = { 4, 3, 1 } },
        target,
        TextureRegion{ .mip = 0, .layer = 1, .layers = 2, .offset = { 5, 6, 0 }, .extent = { 4, 3, 1 } }
    );
    move(list, target, Layout::CopyDst, Layout::CopySrc);
    kit.run(std::array{ list });
    std::vector<std::byte> mip0 = layersOf(targetBytes, 0, 2, 3);
    for (uint64_t layer = 0; layer < 2; ++layer)
    {
        blit(mip0, (layer + 1) * 1024 + 6 * 64 + 5 * 4, 64, sourceBytes[layer * 2 + 1], 1 * 32 + 1 * 4, 32, 4 * 4, 3);
    }
    const std::vector<std::byte> targetBytes2 = kit.readTexture(target, wholeMip(0, 3, 16, 16), Format::RGBA8Unorm);
    CHECK(targetBytes2 == mip0);
    const std::vector<std::byte> targetBytes3 = kit.readTexture(target, wholeMip(1, 3, 16, 16), Format::RGBA8Unorm);
    CHECK(targetBytes3 == layersOf(targetBytes, 1, 2, 3));
    const std::vector<std::byte> sourceBytes2 = kit.readTexture(source, wholeMip(1, 2, 16, 16), Format::RGBA8Unorm);
    CHECK(sourceBytes2 == layersOf(sourceBytes, 1, 2, 2));
}

namespace {
    void checkPartnerCopies(test::GpuKit& kit, Format linearFormat, Format srgbFormat, uint32_t blockBytes, uint32_t blockEdge)
    {
        const uint32_t extent = 2 * blockEdge;
        const auto desc = [extent](Format format) {
            return TextureDesc{ .format = format, .extent = { extent, extent, 1 }, .usage = TextureUsage::Sampled, .label = "test.texture" };
        };
        Texture srgb;
        Texture linear;
        Texture srgbTarget;
        Texture linearTarget;
        const std::vector<std::vector<std::byte>> srgbBytes = fillTexture(kit.device, desc(srgbFormat), blockBytes, 70, srgb, blockEdge);
        const std::vector<std::vector<std::byte>> linearBytes = fillTexture(kit.device, desc(linearFormat), blockBytes, 80, linear, blockEdge);
        fillTexture(kit.device, desc(linearFormat), blockBytes, 90, linearTarget, blockEdge);
        fillTexture(kit.device, desc(srgbFormat), blockBytes, 100, srgbTarget, blockEdge);
        CommandList list = kit.list(QueueType::Graphics, "test.copy");
        const TextureRegion whole{ .extent = { extent, extent, 1 } };
        move(list, srgb, Layout::ShaderRead, Layout::CopySrc);
        move(list, linear, Layout::ShaderRead, Layout::CopySrc);
        move(list, linearTarget, Layout::ShaderRead, Layout::CopyDst);
        move(list, srgbTarget, Layout::ShaderRead, Layout::CopyDst);
        list.copyTexture(srgb, whole, linearTarget, whole);
        list.copyTexture(linear, whole, srgbTarget, whole);
        move(list, linearTarget, Layout::CopyDst, Layout::CopySrc);
        move(list, srgbTarget, Layout::CopyDst, Layout::CopySrc);
        kit.run(std::array{ list });
        const std::vector<std::byte> linearTargetBytes = kit.readTexture(linearTarget, whole, linearFormat);
        CHECK(linearTargetBytes == srgbBytes[0]);
        const std::vector<std::byte> srgbTargetBytes = kit.readTexture(srgbTarget, whole, srgbFormat);
        CHECK(srgbTargetBytes == linearBytes[0]);
    }
} // namespace

TEST_CASE("copyTexture copies between an sRGB format and its linear partner bit for bit", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    checkPartnerCopies(kit, Format::RGBA8Unorm, Format::RGBA8Unorm_sRGB, 4, 1);
}

TEST_CASE("a block-compressed sRGB format and its linear partner copy bit for bit in both directions", "[conformance]")
{
    test::requireGpu();
    struct Partner
    {
        Format linear;
        Format srgb;
        uint32_t bytes;
        uint32_t edge;
    };
    const Partner partner = GENERATE(
        Partner{ Format::BC3Unorm, Format::BC3Unorm_sRGB, 16, 4 },
        Partner{ Format::BC7Unorm, Format::BC7Unorm_sRGB, 16, 4 },
        Partner{ Format::ASTC4x4Unorm, Format::ASTC4x4Unorm_sRGB, 16, 4 },
        Partner{ Format::ASTC5x5Unorm, Format::ASTC5x5Unorm_sRGB, 16, 5 },
        Partner{ Format::ASTC6x6Unorm, Format::ASTC6x6Unorm_sRGB, 16, 6 },
        Partner{ Format::ASTC8x8Unorm, Format::ASTC8x8Unorm_sRGB, 16, 8 },
        Partner{ Format::ETC2RGB8Unorm, Format::ETC2RGB8Unorm_sRGB, 8, 4 },
        Partner{ Format::ETC2RGBA8Unorm, Format::ETC2RGBA8Unorm_sRGB, 16, 4 }
    );
    CAPTURE(partner.linear, partner.srgb);
    for (const Format format : { partner.linear, partner.srgb })
    {
        if (const std::string_view pending = test::formatPending(format); !pending.empty())
        {
            SKIP(pending);
        }
    }
    test::GpuKit kit;
    if (!kit.device.formatCapabilities(partner.linear).sampled || !kit.device.formatCapabilities(partner.srgb).sampled)
    {
        SKIP("the device does not sample both block-compressed partner formats");
    }
    checkPartnerCopies(kit, partner.linear, partner.srgb, partner.bytes, partner.edge);
}

namespace {
    // `interior` is 16 by 16 texels (4 by 4 blocks, 32 bytes a row); `edged` is 12 by 12 with a 6 by 6 second mip (2 by 2
    // blocks, 16 bytes a row, the last ones partly outside). False when the device does not sample BC1Unorm.
    bool bc1Pair(
        test::GpuKit& kit,
        Texture& interior,
        Texture& edged,
        std::vector<std::vector<std::byte>>& interiorBytes,
        std::vector<std::vector<std::byte>>& edgedBytes
    )
    {
        if (!kit.device.formatCapabilities(Format::BC1Unorm).sampled)
        {
            return false;
        }
        interiorBytes = fillTexture(
            kit.device,
            TextureDesc{ .format = Format::BC1Unorm, .extent = { 16, 16, 1 }, .usage = TextureUsage::Sampled, .label = "test.interior" },
            8,
            110,
            interior,
            4
        );
        edgedBytes = fillTexture(
            kit.device,
            TextureDesc{ .format = Format::BC1Unorm, .extent = { 12, 12, 1 }, .mips = 2, .usage = TextureUsage::Sampled, .label = "test.edged" },
            8,
            120,
            edged,
            4
        );
        return true;
    }
} // namespace

TEST_CASE("copyTexture copies BC1 blocks from an interior region to a region reaching a mip's edge", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    Texture interior;
    Texture edged;
    std::vector<std::vector<std::byte>> interiorBytes;
    std::vector<std::vector<std::byte>> edgedBytes;
    if (!bc1Pair(kit, interior, edged, interiorBytes, edgedBytes))
    {
        SKIP("the device does not sample BC1Unorm");
    }
    // Two by two blocks from block (1, 1) of the interior texture into the whole 6-texel mip 1: 8 by 8 texels against 6 by 6,
    // equal in blocks.
    CommandList list = kit.list(QueueType::Graphics, "test.copy");
    move(list, interior, Layout::ShaderRead, Layout::CopySrc);
    move(list, edged, Layout::ShaderRead, Layout::CopyDst);
    list.copyTexture(interior, TextureRegion{ .offset = { 4, 4, 0 }, .extent = { 8, 8, 1 } }, edged, TextureRegion{ .mip = 1, .extent = { 6, 6, 1 } });
    move(list, edged, Layout::CopyDst, Layout::CopySrc);
    kit.run(std::array{ list });
    std::vector<std::byte> mip1(edgedBytes[1].size());
    blit(mip1, 0, 16, interiorBytes[0], 1 * 32 + 1 * 8, 32, 2 * 8, 2);
    const std::vector<std::byte> edgedBytes2 = kit.readTexture(edged, wholeMip(1, 1, 12, 12), Format::BC1Unorm);
    CHECK(edgedBytes2 == mip1);
    const std::vector<std::byte> edgedBytes3 = kit.readTexture(edged, wholeMip(0, 1, 12, 12), Format::BC1Unorm);
    CHECK(edgedBytes3 == edgedBytes[0]);
}

TEST_CASE("copyTexture copies BC1 blocks from a region reaching a mip's edge to an interior region", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    Texture interior;
    Texture edged;
    std::vector<std::vector<std::byte>> interiorBytes;
    std::vector<std::vector<std::byte>> edgedBytes;
    if (!bc1Pair(kit, interior, edged, interiorBytes, edgedBytes))
    {
        SKIP("the device does not sample BC1Unorm");
    }
    CommandList list = kit.list(QueueType::Graphics, "test.copy");
    move(list, edged, Layout::ShaderRead, Layout::CopySrc);
    move(list, interior, Layout::ShaderRead, Layout::CopyDst);
    list.copyTexture(edged, TextureRegion{ .mip = 1, .extent = { 6, 6, 1 } }, interior, TextureRegion{ .offset = { 4, 4, 0 }, .extent = { 8, 8, 1 } });
    move(list, interior, Layout::CopyDst, Layout::CopySrc);
    kit.run(std::array{ list });
    std::vector<std::byte> mip0 = interiorBytes[0];
    blit(mip0, 1 * 32 + 1 * 8, 32, edgedBytes[1], 0, 16, 2 * 8, 2);
    const std::vector<std::byte> interiorBytes2 = kit.readTexture(interior, wholeMip(0, 1, 16, 16), Format::BC1Unorm);
    CHECK(interiorBytes2 == mip0);
}
