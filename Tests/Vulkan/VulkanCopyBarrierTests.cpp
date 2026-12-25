//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanCopyBarrierTests.cpp
/// @brief GPU tests of Vulkan texture copy paths and image-barrier ordering.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "TestSeams.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kEdge = 256;
    constexpr uint32_t kRow = kEdge * 4;
    constexpr uint64_t kBytes = uint64_t{ kRow } * kEdge;
    constexpr uint32_t kTexels = kEdge * kEdge;
    constexpr std::byte kInitialByte{ 0x11 };
    constexpr std::byte kNewByte{ 0x5A };
    constexpr std::array<std::byte, 4> kNewTexel{ kNewByte, kNewByte, kNewByte, kNewByte };

    void runWriteThenRead()
    {
        test::GpuKit kit;
        const std::vector<std::byte> initial(kBytes, kInitialByte);
        const std::vector<std::byte> source(kBytes, kNewByte);
        const std::array<TextureData, 1> initialData{ TextureData{ initial, kRow, 0 } };
        const Result<Texture> created = kit.device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::Sampled, .label = "test.copyBarrier.texture" },
            initialData
        );
        REQUIRE(created.has_value());
        const Texture texture = *created;

        const Buffer upload = kit.buffer(kBytes, Memory::Upload, BufferUsage::None, source);
        const Buffer readback = kit.buffer(kBytes, Memory::Readback);
        const BufferTextureLayout layout{ .rowPitch = kRow };
        const TextureRegion whole{ .extent = { kEdge, kEdge, 1 } };

        CommandList list = kit.list(QueueType::Graphics, "test.copyBarrier.list");
        const TextureBarrier toCopyDst{ .texture = texture,
                                        .srcStage = Stage::None,
                                        .srcAccess = Access::None,
                                        .dstStage = Stage::Copy,
                                        .dstAccess = Access::CopyWrite,
                                        .oldLayout = Layout::ShaderRead,
                                        .newLayout = Layout::CopyDst };
        list.barrier({}, {}, std::array{ toCopyDst });
        list.copyBufferToTexture(upload, layout, texture, whole);

        const TextureBarrier writtenToRead{ .texture = texture,
                                            .srcStage = Stage::Copy,
                                            .srcAccess = Access::CopyWrite,
                                            .dstStage = Stage::Copy,
                                            .dstAccess = Access::CopyRead,
                                            .oldLayout = Layout::CopyDst,
                                            .newLayout = Layout::CopySrc };
        list.barrier({}, {}, std::array{ writtenToRead });
        list.copyTextureToBuffer(texture, whole, readback, layout);
        kit.run(std::array{ list });

        const std::vector<std::byte> actual = kit.read(readback);
        REQUIRE(actual.size() == kBytes);
        uint32_t matched = 0;
        for (uint32_t texel = 0; texel < kTexels; ++texel)
        {
            if (std::memcmp(actual.data() + uint64_t{ texel } * 4, kNewTexel.data(), 4) == 0)
            {
                ++matched;
            }
        }
        INFO(matched << " of " << kTexels << " texels hold the new bytes");
        REQUIRE(matched == kTexels);
    }

    void runReadThenWrite()
    {
        test::GpuKit kit;
        const std::vector<std::byte> initial(kBytes, kInitialByte);
        const std::vector<std::byte> source(kBytes, kNewByte);
        const std::array<TextureData, 1> initialData{ TextureData{ initial, kRow, 0 } };
        const Result<Texture> created = kit.device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::Sampled, .label = "test.copyBarrier.texture" },
            initialData
        );
        REQUIRE(created.has_value());
        const Texture texture = *created;

        const Buffer upload = kit.buffer(kBytes, Memory::Upload, BufferUsage::None, source);
        const Buffer readback = kit.buffer(kBytes, Memory::Readback);
        const BufferTextureLayout layout{ .rowPitch = kRow };
        const TextureRegion whole{ .extent = { kEdge, kEdge, 1 } };

        CommandList list = kit.list(QueueType::Graphics, "test.copyBarrier.list");
        const TextureBarrier toCopySrc{ .texture = texture,
                                        .srcStage = Stage::None,
                                        .srcAccess = Access::None,
                                        .dstStage = Stage::Copy,
                                        .dstAccess = Access::CopyRead,
                                        .oldLayout = Layout::ShaderRead,
                                        .newLayout = Layout::CopySrc };
        list.barrier({}, {}, std::array{ toCopySrc });
        list.copyTextureToBuffer(texture, whole, readback, layout);

        const TextureBarrier readToWrite{ .texture = texture,
                                          .srcStage = Stage::Copy,
                                          .srcAccess = Access::CopyRead,
                                          .dstStage = Stage::Copy,
                                          .dstAccess = Access::CopyWrite,
                                          .oldLayout = Layout::CopySrc,
                                          .newLayout = Layout::CopyDst };
        list.barrier({}, {}, std::array{ readToWrite });
        list.copyBufferToTexture(upload, layout, texture, whole);
        kit.run(std::array{ list });

        const Buffer newReadback = kit.buffer(kBytes, Memory::Readback);
        CommandList verify = kit.list(QueueType::Graphics, "test.copyBarrier.verify");
        const TextureBarrier writtenToRead{ .texture = texture,
                                            .srcStage = Stage::Copy,
                                            .srcAccess = Access::CopyWrite,
                                            .dstStage = Stage::Copy,
                                            .dstAccess = Access::CopyRead,
                                            .oldLayout = Layout::CopyDst,
                                            .newLayout = Layout::CopySrc };
        verify.barrier({}, {}, std::array{ writtenToRead });
        verify.copyTextureToBuffer(texture, whole, newReadback, layout);
        kit.run(std::array{ verify });

        CHECK(kit.read(readback) == initial);
        CHECK(kit.read(newReadback) == source);
    }

    void runBufferUpload(test::GpuKit& kit, Format format, uint32_t rowBytes, uint32_t rows)
    {
        constexpr uint32_t edge = 64;
        constexpr uint32_t rowPitch = 256;
        const uint64_t bytes = uint64_t{ rowPitch } * rows;
        const std::vector<std::byte> initial(uint64_t{ rowBytes } * rows, kInitialByte);
        const std::vector<std::byte> source(bytes, kNewByte);
        const std::array<TextureData, 1> initialData{ TextureData{ initial, rowBytes, 0 } };
        const Result<Texture> created = kit.device.createTexture(
            TextureDesc{ .format = format, .extent = { edge, edge, 1 }, .usage = TextureUsage::Sampled, .label = "test.bufferUpload.texture" }, initialData
        );
        REQUIRE(created.has_value());
        const Texture texture = *created;

        const Buffer upload = kit.buffer(bytes, Memory::Upload, BufferUsage::None, source);
        const Buffer readback = kit.buffer(bytes, Memory::Readback);
        const BufferTextureLayout layout{ .rowPitch = rowPitch };
        const TextureRegion whole{ .extent = { edge, edge, 1 } };

        CommandList write = kit.list(QueueType::Graphics, "test.bufferUpload.write");
        const TextureBarrier toCopyDst{ .texture = texture,
                                        .srcStage = Stage::None,
                                        .srcAccess = Access::None,
                                        .dstStage = Stage::Copy,
                                        .dstAccess = Access::CopyWrite,
                                        .oldLayout = Layout::ShaderRead,
                                        .newLayout = Layout::CopyDst };
        write.barrier({}, {}, std::array{ toCopyDst });
        write.copyBufferToTexture(upload, layout, texture, whole);
        kit.run(std::array{ write });

        CommandList read = kit.list(QueueType::Graphics, "test.bufferUpload.read");
        const TextureBarrier toCopySrc{ .texture = texture,
                                        .srcStage = Stage::Copy,
                                        .srcAccess = Access::CopyWrite,
                                        .dstStage = Stage::Copy,
                                        .dstAccess = Access::CopyRead,
                                        .oldLayout = Layout::CopyDst,
                                        .newLayout = Layout::CopySrc };
        read.barrier({}, {}, std::array{ toCopySrc });
        read.copyTextureToBuffer(texture, whole, readback, layout);
        kit.run(std::array{ read });

        const std::vector<std::byte> actual = kit.read(readback);
        // BC1 copies write 128 bytes in each 256-byte row.
        for (uint32_t row = 0; row < rows; ++row)
        {
            CAPTURE(row);
            const uint64_t offset = uint64_t{ row } * rowPitch;
            CHECK(std::memcmp(actual.data() + offset, source.data() + offset, rowBytes) == 0);
        }
    }
} // namespace

TEST_CASE("a texture written through the buffer form of copyBufferToTexture reads back its bytes", "[vulkan]")
{
    test::requireGpu();
    const vulkan::ForceBufferUpload bufferUpload;
    test::GpuKit kit;
    SECTION("RGBA8Unorm")
    {
        runBufferUpload(kit, Format::RGBA8Unorm, 64 * 4, 64);
    }
    SECTION("BC1Unorm")
    {
        if (!kit.device.formatCapabilities(Format::BC1Unorm).sampled)
        {
            SKIP("the device reports no BC1Unorm sampling");
        }
        runBufferUpload(kit, Format::BC1Unorm, 16 * 8, 16);
    }
}

TEST_CASE("an address read after an image barrier sees an address write within one list", "[.][address-read]")
{
    test::requireGpu();
    const vulkan::ForceAddressRead addressRead;
    test::GpuKit kit;
    constexpr uint32_t edge = 2048;
    constexpr uint32_t row = edge * 4;
    constexpr uint32_t readbackRows = 4;
    constexpr uint32_t texels = edge * readbackRows;
    constexpr uint64_t bytes = uint64_t{ row } * edge;
    constexpr uint64_t readbackBytes = uint64_t{ row } * readbackRows;
    const std::vector<std::byte> initial(bytes, kInitialByte);
    const std::vector<std::byte> source(bytes, kNewByte);
    const std::array<TextureData, 1> initialData{ TextureData{ initial, row, 0 } };
    const Result<Texture> created = kit.device.createTexture(
        TextureDesc{ .format = Format::RGBA8Unorm, .extent = { edge, edge, 1 }, .usage = TextureUsage::Sampled, .label = "test.texture" }, initialData
    );
    REQUIRE(created.has_value());
    const Texture texture = *created;

    const Buffer upload = kit.buffer(bytes, Memory::Upload, BufferUsage::None, source);
    const Buffer staging = kit.buffer(bytes, Memory::Gpu);
    const Buffer readback = kit.buffer(readbackBytes, Memory::Readback);
    const BufferTextureLayout layout{ .rowPitch = row };

    CommandList list = kit.list(QueueType::Graphics, "test.list");
    const TextureBarrier toCopyDst{ .texture = texture,
                                    .srcStage = Stage::None,
                                    .srcAccess = Access::None,
                                    .dstStage = Stage::Copy,
                                    .dstAccess = Access::CopyWrite,
                                    .oldLayout = Layout::ShaderRead,
                                    .newLayout = Layout::CopyDst };
    list.copyBuffer(upload, 0, staging, 0, bytes);
    list.barrier(
        {},
        std::array{ BufferBarrier{
            .buffer = staging, .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyRead } },
        std::array{ toCopyDst }
    );
    list.copyBufferToTexture(staging, layout, texture, TextureRegion{ .extent = { edge, edge, 1 } });

    const TextureBarrier writtenToRead{ .texture = texture,
                                        .srcStage = Stage::Copy,
                                        .srcAccess = Access::CopyWrite,
                                        .dstStage = Stage::Copy,
                                        .dstAccess = Access::CopyRead,
                                        .oldLayout = Layout::CopyDst,
                                        .newLayout = Layout::CopySrc };
    list.barrier({}, {}, std::array{ writtenToRead });
    const TextureRegion lastRows{ .offset = { 0, edge - readbackRows, 0 }, .extent = { edge, readbackRows, 1 } };
    list.copyTextureToBuffer(texture, lastRows, readback, layout);
    kit.run(std::array{ list });

    const std::vector<std::byte> actual = kit.read(readback);
    REQUIRE(actual.size() == readbackBytes);
    uint32_t matched = 0;
    for (uint32_t texel = 0; texel < texels; ++texel)
    {
        if (std::memcmp(actual.data() + uint64_t{ texel } * 4, kNewTexel.data(), 4) == 0)
        {
            ++matched;
        }
    }
    INFO(matched << " of " << texels << " texels hold the new bytes");
    REQUIRE(matched == texels);
}

TEST_CASE("a texture read after an image barrier sees a write within one list", "[vulkan]")
{
    test::requireGpu();
    runWriteThenRead();
}

TEST_CASE("a texture read before an image barrier does not see a later write within one list", "[vulkan]")
{
    test::requireGpu();
    runReadThenWrite();
}
