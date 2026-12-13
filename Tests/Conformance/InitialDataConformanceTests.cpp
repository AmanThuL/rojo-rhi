//----------------------------------------------------------------------------------------------------------------------
/// @file InitialDataConformanceTests.cpp
/// @brief Observes on a GPU that the initial data of chapters 03 and 04 lands in Gpu buffers and in every subresource of a texture.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    // `padded` is what `TextureData::bytes` views; `tight` holds the same texels in tight rows, slice after slice, as a
    // readback returns them. `bytesPerImage` is nonzero for Tex3D only.
    struct Subresource
    {
        std::vector<std::byte> padded;
        std::vector<std::byte> tight;
        uint64_t bytesPerRow = 0;
        uint64_t bytesPerImage = 0;
    };

    // Rows are padded 16 bytes beyond their texels and Tex3D slices 64 bytes beyond their rows, so the upload honours both
    // strides rather than tight packing.
    std::vector<Subresource> createWithData(Device device, const TextureDesc& desc, uint32_t texelBytes, uint32_t seed, Texture& texture)
    {
        const bool volume = desc.type == TextureType::Tex3D;
        std::vector<Subresource> subresources;
        for (uint32_t index = 0; index < desc.mips * desc.layers; ++index)
        {
            const uint32_t mip = index % desc.mips;
            const uint64_t width = std::max(desc.extent.width >> mip, 1u);
            const uint64_t height = std::max(desc.extent.height >> mip, 1u);
            const uint64_t depth = volume ? std::max(desc.extent.depth >> mip, 1u) : 1u;
            Subresource sub;
            const uint64_t row = width * texelBytes;
            sub.bytesPerRow = row + 16;
            sub.bytesPerImage = volume ? sub.bytesPerRow * height + 64 : 0;
            const uint64_t image = volume ? sub.bytesPerImage : sub.bytesPerRow * height;
            sub.tight = test::pattern(row * height * depth, seed + index);
            sub.padded.assign(image * depth, std::byte{ 0 });
            for (uint64_t slice = 0; slice < depth; ++slice)
            {
                for (uint64_t y = 0; y < height; ++y)
                {
                    std::copy_n(
                        sub.tight.begin() + static_cast<std::ptrdiff_t>((slice * height + y) * row),
                        row,
                        sub.padded.begin() + static_cast<std::ptrdiff_t>(slice * image + y * sub.bytesPerRow)
                    );
                }
            }
            subresources.push_back(std::move(sub));
        }
        std::vector<TextureData> data;
        for (const Subresource& sub : subresources)
        {
            data.push_back(TextureData{ sub.padded, sub.bytesPerRow, sub.bytesPerImage });
        }
        texture = test::requireCreated(device.createTexture(desc, data), "texture");
        return subresources;
    }

    void checkEverySubresource(test::GpuKit& kit, Texture texture, const TextureDesc& desc, const std::vector<Subresource>& subresources)
    {
        // A texture created with initial data is in ShaderRead; the readback copies from CopySrc.
        CommandList list = kit.list(QueueType::Graphics, "test.layout");
        const std::array<TextureBarrier, 1> barriers{ TextureBarrier{ .texture = texture,
                                                                      .srcStage = Stage::FragmentShader | Stage::ComputeShader,
                                                                      .srcAccess = Access::ShaderRead,
                                                                      .dstStage = Stage::Copy,
                                                                      .dstAccess = Access::CopyRead,
                                                                      .oldLayout = Layout::ShaderRead,
                                                                      .newLayout = Layout::CopySrc } };
        list.barrier({}, {}, barriers);
        kit.run(std::array{ list });
        for (uint32_t layer = 0; layer < desc.layers; ++layer)
        {
            for (uint32_t mip = 0; mip < desc.mips; ++mip)
            {
                CAPTURE(layer, mip);
                const TextureRegion region{ .mip = mip,
                                            .layer = layer,
                                            .extent = { std::max(desc.extent.width >> mip, 1u),
                                                        std::max(desc.extent.height >> mip, 1u),
                                                        desc.type == TextureType::Tex3D ? std::max(desc.extent.depth >> mip, 1u) : 1u } };
                const std::vector<std::byte> textureBytes = kit.readTexture(texture, region, desc.format);
                CHECK(textureBytes == subresources[layer * desc.mips + mip].tight);
            }
        }
    }
} // namespace

TEST_CASE("a Gpu buffer's initial data, dedicated and placed, reads back through a copy", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const std::vector<std::byte> dedicatedBytes = test::pattern(1024, 1);
    const Buffer dedicated = kit.buffer(1024, Memory::Gpu, BufferUsage::None, dedicatedBytes);
    const std::vector<std::byte> dedicatedBytes2 = kit.readBuffer(dedicated);
    CHECK(dedicatedBytes2 == dedicatedBytes);

    const PlacementRequirements requirements = kit.device.placementRequirements(BufferDesc{ .size = 1024 });
    const Heap heap = test::requireCreated(kit.device.createHeap(HeapDesc{ .size = requirements.alignment + requirements.size, .label = "test.heap" }), "heap");
    const std::vector<std::byte> placedBytes = test::pattern(1024, 2);
    // Placed one alignment into the heap, so its data does not start at the heap's start.
    const Buffer placed = kit.buffer(1024, Memory::Gpu, BufferUsage::None, placedBytes, Placement{ heap, requirements.alignment });
    const std::vector<std::byte> placedBytes2 = kit.readBuffer(placed);
    CHECK(placedBytes2 == placedBytes);
    const std::vector<std::byte> placedBytes3 = kit.readBuffer(placed, QueueType::Copy);
    CHECK(placedBytes3 == placedBytes);
}

TEST_CASE("a texture's initial data reads back from every mip and layer", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(Format::RGBA8Unorm, Format::RGBA16Float, Format::R8Unorm);
    CAPTURE(static_cast<int>(format));
    const uint32_t texelBytes = format == Format::RGBA16Float ? 8 : (format == Format::R8Unorm ? 1 : 4);
    test::GpuKit kit;
    const TextureDesc desc{ .type = TextureType::Tex2DArray,
                            .format = format,
                            .extent = { 8, 8, 1 },
                            .mips = 4,
                            .layers = 3,
                            .usage = TextureUsage::Sampled,
                            .label = "test.texture" };
    Texture texture;
    const std::vector<Subresource> subresources = createWithData(kit.device, desc, texelBytes, 10, texture);
    checkEverySubresource(kit, texture, desc, subresources);
}

TEST_CASE("a cube's faces and a volume's slices read back their initial data", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const TextureDesc cubeDesc{ .type = TextureType::Cube,
                                .format = Format::RGBA8Unorm,
                                .extent = { 4, 4, 1 },
                                .mips = 2,
                                .layers = 6,
                                .usage = TextureUsage::Sampled,
                                .label = "test.cube" };
    Texture cube;
    const std::vector<Subresource> faces = createWithData(kit.device, cubeDesc, 4, 20, cube);
    checkEverySubresource(kit, cube, cubeDesc, faces);

    const TextureDesc volumeDesc{
        .type = TextureType::Tex3D, .format = Format::RGBA8Unorm, .extent = { 8, 8, 4 }, .mips = 2, .usage = TextureUsage::Sampled, .label = "test.volume"
    };
    Texture volume;
    const std::vector<Subresource> slices = createWithData(kit.device, volumeDesc, 4, 40, volume);
    checkEverySubresource(kit, volume, volumeDesc, slices);
}
