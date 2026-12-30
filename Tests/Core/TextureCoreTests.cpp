//----------------------------------------------------------------------------------------------------------------------
/// @file TextureCoreTests.cpp
/// @brief Tests the record the core keeps for a texture, its view count, the view heap and the format layouts.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>

using namespace rojoRHI;

namespace {
    const core::TextureRecord& recordOf(Device device, Texture texture)
    {
        return *core::coreOf(device).pool<Texture>().lookup(texture).record;
    }
} // namespace

TEST_CASE("a texture's record keeps its description, label and initial byte count", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const std::array<std::byte, 64> bytes = {};
    const TextureData data{ bytes, 16, 0 };
    const Texture texture = test::requireCreated(
        device.createTexture(
            { .type = TextureType::Tex2DArray,
              .format = Format::RGBA8Unorm,
              .extent = { 4, 4, 1 },
              .layers = 1,
              .usage = TextureUsage::Sampled,
              .label = "test.texture" },
            std::span(&data, 1)
        ),
        "texture"
    );
    const core::TextureRecord& record = recordOf(device, texture);
    CHECK(record.label == "test.texture");
    CHECK(record.type == TextureType::Tex2DArray);
    CHECK(record.format == Format::RGBA8Unorm);
    CHECK(record.extent.width == 4);
    CHECK(record.usage == TextureUsage::Sampled);
    CHECK(record.initialBytes == 64);
    destroyDevice(device);
}

TEST_CASE("a texture without a label is recorded as rojorhi.texture.unnamed, and a placed one as placed", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const TextureDesc desc{ .format = Format::R8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Sampled };
    const Texture unplaced = test::requireCreated(device.createTexture(desc), "unplaced texture");
    CHECK(recordOf(device, unplaced).label == "rojorhi.texture.unnamed");
    const Heap heap = test::requireCreated(device.createHeap({ .size = 1 << 20 }), "heap");
    const Texture placed = test::requireCreated(device.createTexture(desc, {}, { heap, 0 }), "placed texture");
    CHECK(recordOf(device, placed).label == "rojorhi.texture.placed.unnamed");
    destroyDevice(device);
}

TEST_CASE("a placed texture counts against its heap until it is destroyed", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Heap heap = test::requireCreated(device.createHeap({ .size = 1 << 20 }), "heap");
    const Texture texture = test::requireCreated(
        device.createTexture({ .format = Format::R8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Sampled }, {}, { heap, 0 }), "texture"
    );
    CHECK(core::coreOf(device).pool<Heap>().lookup(heap).record->placedResources == 1);
    device.destroy(texture);
    CHECK(core::coreOf(device).pool<Heap>().lookup(heap).record->placedResources == 0);
    destroyDevice(device);
}

TEST_CASE("a texture counts its live views and stops counting a destroyed one at once", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Texture texture =
        test::requireCreated(device.createTexture({ .format = Format::R8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Sampled }), "texture");
    const ViewIndex first = test::requireCreated(device.createView(texture, {}), "first view");
    const ViewIndex second = test::requireCreated(device.createView(texture, {}), "second view");
    CHECK(recordOf(device, texture).views == 2);
    device.destroy(first);
    CHECK(recordOf(device, texture).views == 1);
    device.destroy(second);
    CHECK(recordOf(device, texture).views == 0);
    destroyDevice(device);
}

TEST_CASE("a format with storage writes alone takes Storage usage and a Storage view", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    // RG16Float on the Metal 4 floor: written through the write-only accessors, never read through a Storage view.
    core::coreOf(device).setFormatCapabilities(
        Format::RG16Float, FormatCapabilities{ .sampled = true, .filterLinear = true, .storageWrite = true, .colorAttachment = true }
    );
    const Texture texture =
        test::requireCreated(device.createTexture({ .format = Format::RG16Float, .extent = { 4, 4, 1 }, .usage = TextureUsage::Storage }), "texture");
    CHECK(device.createView(texture, TextureViewDesc{ .usage = TextureUsage::Storage }).has_value());
    destroyDevice(device);
}

TEST_CASE("a full view heap is an out-of-memory error result and a retired slot frees room", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    core::coreOf(device).capabilities().maxViews = 2;
    const Texture texture =
        test::requireCreated(device.createTexture({ .format = Format::R8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Sampled }), "texture");
    const ViewIndex first = test::requireCreated(device.createView(texture, {}), "first view");
    REQUIRE(device.createView(texture, {}).has_value());
    const Result<ViewIndex> full = device.createView(texture, {});
    REQUIRE_FALSE(full.has_value());
    CHECK(full.error().category == ErrorCategory::OutOfMemory);
    device.beginFrame();
    device.destroy(first);
    device.endFrame();
    CHECK_FALSE(device.createView(texture, {}).has_value());
    device.beginFrame();
    device.endFrame();
    device.beginFrame();
    device.endFrame();
    device.beginFrame();
    CHECK(device.createView(texture, {}).has_value());
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a retired view slot is reused", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Texture texture =
        test::requireCreated(device.createTexture({ .format = Format::R8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Sampled }), "texture");
    device.beginFrame();
    const ViewIndex first = test::requireCreated(device.createView(texture, {}), "first view");
    device.destroy(first);
    device.endFrame();
    for (uint32_t frame = 0; frame < core::coreOf(device).framesInFlight(); ++frame)
    {
        device.beginFrame();
        device.endFrame();
    }
    device.beginFrame();
    const ViewIndex reused = test::requireCreated(device.createView(texture, {}), "reused view");
    CHECK(reused == first);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("every format has a layout whose block bytes are non-zero except Undefined and D32FloatS8", "[core]")
{
    CHECK(core::formatLayout(Format::Undefined).blockBytes == 0);
    CHECK(core::formatLayout(Format::D32FloatS8).blockBytes == 0);
    for (uint32_t value = 1; value < core::kFormatCount; ++value)
    {
        const core::FormatLayout layout = core::formatLayout(static_cast<Format>(value));
        CHECK((layout.blockBytes != 0) == (static_cast<Format>(value) != Format::D32FloatS8));
        CHECK(layout.blockWidth == layout.blockHeight);
    }
    CHECK(core::formatLayout(Format::BC1Unorm).blockWidth == 4);
    CHECK(core::formatLayout(Format::BC1Unorm).blockBytes == 8);
    CHECK(core::formatLayout(Format::RGBA16Float).blockBytes == 8);
}

TEST_CASE("sRGB counterparts pair up and other formats have none", "[core]")
{
    CHECK(core::srgbCounterpart(Format::RGBA8Unorm) == Format::RGBA8Unorm_sRGB);
    CHECK(core::srgbCounterpart(Format::RGBA8Unorm_sRGB) == Format::RGBA8Unorm);
    CHECK(core::srgbCounterpart(Format::BC1Unorm_sRGB) == Format::BC1Unorm);
    CHECK(core::srgbCounterpart(Format::BGRA8Unorm) == Format::Undefined);
    CHECK(core::isDepthFormat(Format::D32FloatS8));
    CHECK(core::isDepthFormat(Format::D16Unorm));
    CHECK_FALSE(core::hasStencilPlane(Format::D16Unorm));
    CHECK_FALSE(core::isDepthFormat(Format::R32Float));
    CHECK(core::isBlockCompressed(Format::BC1Unorm_sRGB));
}

TEST_CASE("each unsigned-integer format names its channels and their largest value, and no other format has any", "[core]")
{
    struct Row
    {
        Format format;
        uint32_t count;
        uint32_t max;
        uint32_t bytes;
    };
    const std::array<Row, 8> rows{ {
        { Format::R8Uint, 1, 0xFFu, 1 },
        { Format::R16Uint, 1, 0xFFFFu, 2 },
        { Format::R32Uint, 1, 0xFFFF'FFFFu, 4 },
        { Format::RG16Uint, 2, 0xFFFFu, 4 },
        { Format::RG32Uint, 2, 0xFFFF'FFFFu, 8 },
        { Format::RGBA8Uint, 4, 0xFFu, 4 },
        { Format::RGBA16Uint, 4, 0xFFFFu, 8 },
        { Format::RGBA32Uint, 4, 0xFFFF'FFFFu, 16 },
    } };
    for (const Row& row : rows)
    {
        CAPTURE(static_cast<uint32_t>(row.format));
        CHECK(core::isUnsignedInteger(row.format));
        CHECK(core::uintChannels(row.format).count == row.count);
        CHECK(core::uintChannels(row.format).max == row.max);
        CHECK(core::formatLayout(row.format).blockBytes == row.bytes);
    }
    for (uint32_t value = 0; value < core::kFormatCount; ++value)
    {
        const auto format = static_cast<Format>(value);
        if (value >= static_cast<uint32_t>(Format::R8Uint) && value <= static_cast<uint32_t>(Format::RGBA32Uint))
        {
            continue;
        }
        CAPTURE(value);
        CHECK_FALSE(core::isUnsignedInteger(format));
        CHECK(core::uintChannels(format).count == 0);
    }
}

TEST_CASE("each 1.2 normalized, float and depth format has its class, ceiling and layout", "[core]")
{
    struct Row
    {
        Format format;
        uint32_t bytes;
        bool storageRead;
        bool storageWrite;
        bool color;
        bool depth;
    };
    constexpr std::array<Row, 9> rows{ {
        { Format::RG8Unorm, 2, true, true, true, false },
        { Format::R16Unorm, 2, true, true, true, false },
        { Format::RG16Unorm, 4, true, true, true, false },
        { Format::RGBA16Unorm, 8, true, true, true, false },
        { Format::RG32Float, 8, true, true, true, false },
        { Format::RGBA32Float, 16, true, true, true, false },
        { Format::RG11B10Float, 4, true, true, true, false },
        { Format::RGB9E5Float, 4, false, true, true, false },
        { Format::D16Unorm, 2, false, false, false, true },
    } };
    for (const Row& row : rows)
    {
        CAPTURE(static_cast<uint32_t>(row.format));
        const core::FormatLayout layout = core::formatLayout(row.format);
        CHECK(layout.blockWidth == 1);
        CHECK(layout.blockHeight == 1);
        CHECK(layout.blockBytes == row.bytes);
        CHECK(core::isDepthFormat(row.format) == row.depth);
        CHECK_FALSE(core::hasStencilPlane(row.format));
        CHECK_FALSE(core::isBlockCompressed(row.format));
        CHECK_FALSE(core::isUnsignedInteger(row.format));
        CHECK(core::srgbCounterpart(row.format) == Format::Undefined);

        const FormatCapabilities ceiling = core::formatCeiling(row.format);
        CHECK(ceiling.sampled);
        CHECK(ceiling.filterLinear);
        CHECK(ceiling.storageRead == row.storageRead);
        CHECK(ceiling.storageWrite == row.storageWrite);
        CHECK(ceiling.colorAttachment == row.color);
        CHECK(ceiling.blend == row.color);
        CHECK(ceiling.resolve == row.color);
        CHECK(ceiling.depthAttachment == row.depth);
        CHECK(ceiling.sparse);
        CHECK(ceiling.sampleCounts == 0b1111);
    }
}

TEST_CASE("each 1.2 block-compressed format has its class, ceiling, layout and sRGB counterpart", "[core]")
{
    struct Row
    {
        Format format;
        uint32_t bytes;
        Format counterpart;
    };
    constexpr std::array<Row, 8> rows{ {
        { Format::BC3Unorm, 16, Format::BC3Unorm_sRGB },
        { Format::BC3Unorm_sRGB, 16, Format::BC3Unorm },
        { Format::BC4Unorm, 8, Format::Undefined },
        { Format::BC5Unorm, 16, Format::Undefined },
        { Format::BC6HUfloat, 16, Format::Undefined },
        { Format::BC6HFloat, 16, Format::Undefined },
        { Format::BC7Unorm, 16, Format::BC7Unorm_sRGB },
        { Format::BC7Unorm_sRGB, 16, Format::BC7Unorm },
    } };
    for (const Row& row : rows)
    {
        CAPTURE(static_cast<uint32_t>(row.format));
        const core::FormatLayout layout = core::formatLayout(row.format);
        CHECK(layout.blockWidth == 4);
        CHECK(layout.blockHeight == 4);
        CHECK(layout.blockBytes == row.bytes);
        CHECK(core::isBlockCompressed(row.format));
        CHECK(core::isBcFormat(row.format));
        CHECK_FALSE(core::isDepthFormat(row.format));
        CHECK_FALSE(core::hasStencilPlane(row.format));
        CHECK_FALSE(core::isUnsignedInteger(row.format));
        CHECK(core::srgbCounterpart(row.format) == row.counterpart);

        const FormatCapabilities ceiling = core::formatCeiling(row.format);
        CHECK(ceiling.sampled);
        CHECK(ceiling.filterLinear);
        CHECK_FALSE(ceiling.storageRead);
        CHECK_FALSE(ceiling.storageWrite);
        CHECK_FALSE(ceiling.colorAttachment);
        CHECK_FALSE(ceiling.blend);
        CHECK_FALSE(ceiling.resolve);
        CHECK_FALSE(ceiling.depthAttachment);
        CHECK(ceiling.sparse);
        CHECK(ceiling.sampleCounts == 1);
    }
}

TEST_CASE("each 1.5.1 block format has its class, ceiling, layout and sRGB counterpart", "[core]")
{
    struct Row
    {
        Format format;
        uint32_t edge;
        uint32_t bytes;
        Format counterpart;
    };
    constexpr std::array<Row, 14> rows{ {
        { Format::ASTC4x4Unorm, 4, 16, Format::ASTC4x4Unorm_sRGB },
        { Format::ASTC4x4Unorm_sRGB, 4, 16, Format::ASTC4x4Unorm },
        { Format::ASTC5x5Unorm, 5, 16, Format::ASTC5x5Unorm_sRGB },
        { Format::ASTC5x5Unorm_sRGB, 5, 16, Format::ASTC5x5Unorm },
        { Format::ASTC6x6Unorm, 6, 16, Format::ASTC6x6Unorm_sRGB },
        { Format::ASTC6x6Unorm_sRGB, 6, 16, Format::ASTC6x6Unorm },
        { Format::ASTC8x8Unorm, 8, 16, Format::ASTC8x8Unorm_sRGB },
        { Format::ASTC8x8Unorm_sRGB, 8, 16, Format::ASTC8x8Unorm },
        { Format::ETC2RGB8Unorm, 4, 8, Format::ETC2RGB8Unorm_sRGB },
        { Format::ETC2RGB8Unorm_sRGB, 4, 8, Format::ETC2RGB8Unorm },
        { Format::ETC2RGBA8Unorm, 4, 16, Format::ETC2RGBA8Unorm_sRGB },
        { Format::ETC2RGBA8Unorm_sRGB, 4, 16, Format::ETC2RGBA8Unorm },
        { Format::EACR11Unorm, 4, 8, Format::Undefined },
        { Format::EACRG11Unorm, 4, 16, Format::Undefined },
    } };
    for (const Row& row : rows)
    {
        CAPTURE(static_cast<uint32_t>(row.format));
        const core::FormatLayout layout = core::formatLayout(row.format);
        CHECK(layout.blockWidth == row.edge);
        CHECK(layout.blockHeight == row.edge);
        CHECK(layout.blockBytes == row.bytes);
        CHECK(core::isBlockCompressed(row.format));
        CHECK_FALSE(core::isBcFormat(row.format));
        CHECK_FALSE(core::isDepthFormat(row.format));
        CHECK_FALSE(core::hasStencilPlane(row.format));
        CHECK_FALSE(core::isUnsignedInteger(row.format));
        CHECK(core::srgbCounterpart(row.format) == row.counterpart);

        const FormatCapabilities ceiling = core::formatCeiling(row.format);
        CHECK(ceiling.sampled);
        CHECK(ceiling.filterLinear);
        CHECK_FALSE(ceiling.storageRead);
        CHECK_FALSE(ceiling.storageWrite);
        CHECK_FALSE(ceiling.colorAttachment);
        CHECK_FALSE(ceiling.blend);
        CHECK_FALSE(ceiling.resolve);
        CHECK_FALSE(ceiling.depthAttachment);
        CHECK_FALSE(ceiling.sparse);
        CHECK(ceiling.sampleCounts == 1);
    }
    CHECK(core::isBcFormat(Format::BC1Unorm));
    CHECK(core::isBcFormat(Format::BC1Unorm_sRGB));
    CHECK_FALSE(core::isBcFormat(Format::RGBA8Unorm));
}

TEST_CASE("ASTC 5x5 and 6x6 textures accept non-multiple-of-4 extents and copy with their own block sizes", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    // 1024x1024 is not a multiple of 6, and 13x11 is not a multiple of 5 or 6.
    CHECK(device.createTexture({ .format = Format::ASTC6x6Unorm, .extent = { 1024, 1024, 1 }, .usage = TextureUsage::Sampled }).has_value());
    // 13x11 in 5x5 blocks: mip 0 is 3x3 blocks (48 B tight row, 144 B); mip 1 (6x5) is 2x1 blocks (32 B).
    const std::array<std::byte, 144> fiveMip0Bytes{};
    const std::array<std::byte, 32> fiveMip1Bytes{};
    const std::array<TextureData, 2> fiveInitial{ { { fiveMip0Bytes, 48, 0 }, { fiveMip1Bytes, 32, 0 } } };
    const Texture astc5 = test::requireCreated(
        device.createTexture({ .format = Format::ASTC5x5Unorm, .extent = { 13, 11, 1 }, .mips = 2, .usage = TextureUsage::Sampled }, fiveInitial), "astc5"
    );
    const Texture astc6 = test::requireCreated(
        device.createTexture({ .format = Format::ASTC6x6Unorm, .extent = { 13, 11, 1 }, .mips = 2, .usage = TextureUsage::Sampled }), "astc6"
    );
    const Texture astc6Aligned = test::requireCreated(
        device.createTexture({ .format = Format::ASTC6x6Unorm, .extent = { 18, 12, 1 }, .usage = TextureUsage::Sampled }), "astc6 aligned"
    );
    const Buffer upload = test::requireCreated(device.createBuffer({ .size = 4096, .memory = Memory::Upload }), "upload");
    const Buffer readback = test::requireCreated(device.createBuffer({ .size = 4096, .memory = Memory::Readback }), "readback");
    // Exact buffer end for 5x5 (13x11 -> 3 block rows, last row has 3 * 16 = 48 bytes at pitch 256 from offset 512).
    const Buffer exact = test::requireCreated(device.createBuffer({ .size = 512 + 2 * 256 + 48, .memory = Memory::Upload }), "exact buffer");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const std::array<TextureBarrier, 4> toCopy{ {
        { .texture = astc5,
          .range = { .baseMip = 0, .mipCount = 1 },
          .srcStage = Stage::None,
          .srcAccess = Access::None,
          .dstStage = Stage::Copy,
          .dstAccess = Access::CopyWrite,
          .oldLayout = Layout::ShaderRead,
          .newLayout = Layout::CopyDst },
        { .texture = astc5,
          .range = { .baseMip = 1, .mipCount = 1 },
          .srcStage = Stage::None,
          .srcAccess = Access::None,
          .dstStage = Stage::Copy,
          .dstAccess = Access::CopyRead,
          .oldLayout = Layout::ShaderRead,
          .newLayout = Layout::CopySrc },
        { .texture = astc6,
          .range = { .baseMip = 0, .mipCount = 1 },
          .srcStage = Stage::None,
          .srcAccess = Access::None,
          .dstStage = Stage::Copy,
          .dstAccess = Access::CopyRead,
          .oldLayout = Layout::Undefined,
          .newLayout = Layout::CopySrc },
        { .texture = astc6Aligned,
          .srcStage = Stage::None,
          .srcAccess = Access::None,
          .dstStage = Stage::Copy,
          .dstAccess = Access::CopyWrite,
          .oldLayout = Layout::Undefined,
          .newLayout = Layout::CopyDst },
    } };
    list.barrier({}, {}, toCopy);
    // 5x5 mip 0 (13x11): offset (5, 5), extent (8, 6) reaches mip edge (partial block); mip 1 is 6x5 (2x1 blocks).
    list.copyBufferToTexture(upload, { .rowPitch = 256 }, astc5, TextureRegion{ .offset = { 5, 5, 0 }, .extent = { 8, 6, 1 } });
    list.copyTextureToBuffer(astc5, TextureRegion{ .mip = 1, .extent = { 6, 5, 1 } }, readback, { .rowPitch = 256 });
    // 6x6 mip 0 (13x11 = 3x2 blocks) copied to aligned (18x12 = 3x2 blocks), then an aligned offset block copy.
    list.copyTexture(astc6, TextureRegion{ .extent = { 13, 11, 1 } }, astc6Aligned, TextureRegion{ .extent = { 18, 12, 1 } });
    const std::array<TextureBarrier, 2> middle{ {
        { .texture = astc5,
          .range = { .baseMip = 0, .mipCount = 1 },
          .srcStage = Stage::Copy,
          .srcAccess = Access::CopyWrite,
          .dstStage = Stage::Copy,
          .dstAccess = Access::CopyWrite,
          .oldLayout = Layout::CopyDst,
          .newLayout = Layout::CopyDst },
        { .texture = astc6Aligned,
          .srcStage = Stage::Copy,
          .srcAccess = Access::CopyWrite,
          .dstStage = Stage::Copy,
          .dstAccess = Access::CopyRead,
          .oldLayout = Layout::CopyDst,
          .newLayout = Layout::CopySrc },
    } };
    list.barrier({}, {}, middle);
    list.copyTextureToBuffer(astc6Aligned, TextureRegion{ .offset = { 6, 6, 0 }, .extent = { 12, 6, 1 } }, readback, { .offset = 512, .rowPitch = 256 });
    list.copyBufferToTexture(exact, { .offset = 512, .rowPitch = 256 }, astc5, TextureRegion{ .extent = { 13, 11, 1 } });
    list.end();
    device.queue(QueueType::Graphics).submit(std::array{ list });
    device.endFrame();
    destroyDevice(device);
}
