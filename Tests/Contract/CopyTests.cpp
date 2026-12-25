//----------------------------------------------------------------------------------------------------------------------
/// @file CopyTests.cpp
/// @brief Tests copies, fills and clears against chapter 07 and the copy roles of chapter 03.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace rojoRHI;
using test::PassKit;
using test::transition;

namespace {
    constexpr uint64_t kBig = 1 << 20;

    TextureRegion box(uint32_t width, uint32_t height, uint32_t depth = 1)
    {
        return TextureRegion{ .extent = { width, height, depth } };
    }

    // Orders the earlier copy-stage commands, which made the `earlier` accesses, before the later ones.
    void orderCopies(CommandList list, Access earlier, Access later)
    {
        list.barrier(std::array<GlobalBarrier, 1>{ GlobalBarrier{ Stage::Copy, earlier, Stage::Copy, later } });
    }

    // A clear needs every subresource in CopyDst (VU-rojo-cmd-0072).
    Texture inCopyDst(PassKit& kit, Texture texture)
    {
        transition(kit.list, texture, Layout::Undefined, Layout::CopyDst);
        return texture;
    }

    // For a texture a case both copies from and copies into.
    Texture inGeneral(PassKit& kit, Texture texture)
    {
        transition(kit.list, texture, Layout::Undefined, Layout::General);
        return texture;
    }

    void checkBufferTextureRoundTrip(TextureType type, Extent3D extent, uint32_t layers, const BufferTextureLayout& layout)
    {
        const uint64_t rows = extent.height;
        const uint64_t rowBytes = uint64_t{ extent.width } * 4;
        const uint64_t images = uint64_t{ extent.depth } * layers;
        const uint64_t rowsPerImage = layout.rowsPerImage != 0 ? layout.rowsPerImage : rows;
        const uint64_t imageBytes = layout.rowPitch * rowsPerImage;
        const uint64_t size = layout.offset + (images - 1) * imageBytes + (rows - 1) * layout.rowPitch + rowBytes;
        const auto rowOffset = [&](uint64_t row) { return layout.offset + row / rows * imageBytes + row % rows * layout.rowPitch; };

        const std::vector<std::byte> texels = test::pattern(images * rows * rowBytes, 1);
        std::vector<std::byte> source(size);
        for (uint64_t row = 0; row < images * rows; ++row)
        {
            std::memcpy(source.data() + rowOffset(row), texels.data() + row * rowBytes, rowBytes);
        }

        test::GpuKit kit;
        const Buffer upload = kit.buffer(size, Memory::Upload, BufferUsage::None, source);
        const Buffer readback = kit.buffer(size, Memory::Readback);
        const Result<Texture> texture = kit.device.createTexture(
            { .type = type, .format = Format::RGBA8Unorm, .extent = extent, .layers = layers, .usage = TextureUsage::Sampled, .label = "test.texture" }
        );
        REQUIRE(texture.has_value());
        const TextureRegion region{ .layers = layers, .extent = extent };

        CommandList write = kit.list(QueueType::Graphics, "test.write");
        transition(write, *texture, Layout::Undefined, Layout::CopyDst);
        write.copyBufferToTexture(upload, layout, *texture, region);
        kit.run(std::array{ write });

        CommandList read = kit.list(QueueType::Graphics, "test.read");
        transition(read, *texture, Layout::CopyDst, Layout::CopySrc);
        read.copyTextureToBuffer(*texture, region, readback, layout);
        kit.run(std::array{ read });

        const std::byte* result = kit.device.cpuPointer(readback);
        REQUIRE(result != nullptr);
        // Only backends that execute the copies produce texels in readback memory.
        if (!test::runsOnGpu())
        {
            return;
        }
        for (uint64_t row = 0; row < images * rows; ++row)
        {
            const uint64_t offset = rowOffset(row);
            CAPTURE(offset);
            CHECK(std::memcmp(result + offset, texels.data() + row * rowBytes, rowBytes) == 0);
        }
    }
} // namespace

TEST_CASE("copyBuffer copies between every pair of buffers the copy roles allow", "[contract]")
{
    PassKit kit;
    const Buffer gpu = kit.buffer(BufferUsage::None, 256);
    const Buffer other = kit.buffer(BufferUsage::None, 256);
    const Buffer upload = kit.buffer(BufferUsage::None, 256, Memory::Upload);
    const Buffer readback = kit.buffer(BufferUsage::None, 256, Memory::Readback);
    kit.list.copyBuffer(gpu, 0, other, 0, 256);
    orderCopies(kit.list, Access::CopyRead, Access::CopyWrite);
    kit.list.copyBuffer(upload, 0, gpu, 0, 256);
    orderCopies(kit.list, Access::CopyWrite, Access::CopyRead);
    kit.list.copyBuffer(gpu, 0, readback, 0, 256);
    orderCopies(kit.list, Access::CopyWrite, Access::CopyWrite);
    kit.list.copyBuffer(upload, 4, readback, 8, 4);
    kit.finish();
}

TEST_CASE("copyBuffer within one buffer accepts ranges that touch but do not overlap", "[contract]")
{
    PassKit kit;
    const Buffer gpu = kit.buffer(BufferUsage::None, 256);
    kit.list.copyBuffer(gpu, 0, gpu, 64, 64);
    orderCopies(kit.list, Access::CopyRead | Access::CopyWrite, Access::CopyRead | Access::CopyWrite);
    kit.list.copyBuffer(gpu, 64, gpu, 0, 64);
    orderCopies(kit.list, Access::CopyWrite, Access::CopyWrite);
    kit.list.copyBuffer(gpu, 192, gpu, 0, 64);
    kit.finish();
}

TEST_CASE("copies are recorded on every queue type's list", "[contract]")
{
    for (const QueueType type : { QueueType::Graphics, QueueType::Compute, QueueType::Copy })
    {
        PassKit kit(type);
        const Buffer a = kit.buffer(BufferUsage::None, kBig);
        const Buffer b = kit.buffer(BufferUsage::None, kBig);
        const Texture texture = kit.texture();
        const Texture copy = kit.texture();
        // `texture` is written and then read. A Copy list finds both in General and takes no layout barrier.
        if (type != QueueType::Copy)
        {
            inGeneral(kit, texture);
            inCopyDst(kit, copy);
        }
        kit.list.copyBuffer(a, 0, b, 0, 64);
        kit.list.copyBufferToTexture(a, { .rowPitch = 256 }, texture, TextureRegion{ .extent = { 4, 1, 1 } });
        orderCopies(kit.list, Access::CopyWrite, Access::CopyRead | Access::CopyWrite);
        kit.list.copyTextureToBuffer(texture, TextureRegion{ .extent = { 4, 1, 1 } }, b, { .rowPitch = 256 });
        kit.list.copyTexture(texture, box(8, 8), copy, box(8, 8));
        kit.finish();
    }
}

TEST_CASE("copyBufferToTexture and copyTextureToBuffer take regions of mips, layers and depth slices", "[contract]")
{
    PassKit kit;
    const Buffer buffer = kit.buffer(BufferUsage::None, kBig);
    const Texture layered = inGeneral(kit, kit.texture(Format::RGBA8Unorm, TextureUsage::Sampled, 4, 3));
    const BufferTextureLayout layout{ .offset = 512, .rowPitch = 256, .rowsPerImage = 16 };
    const TextureRegion region{ .mip = 1, .layer = 1, .layers = 2, .offset = { 8, 8, 0 }, .extent = { 16, 16, 1 } };
    kit.list.copyBufferToTexture(buffer, layout, layered, region);
    orderCopies(kit.list, Access::CopyRead | Access::CopyWrite, Access::CopyRead | Access::CopyWrite);
    kit.list.copyTextureToBuffer(layered, region, buffer, layout);
    const Texture volume = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .type = TextureType::Tex3D, .format = Format::RGBA8Unorm, .extent = { 16, 16, 4 }, .usage = TextureUsage::Sampled, .label = "volume" }
        ),
        "volume texture"
    );
    inCopyDst(kit, volume);
    orderCopies(kit.list, Access::CopyWrite, Access::CopyRead);
    kit.list.copyBufferToTexture(buffer, { .rowPitch = 256, .rowsPerImage = 16 }, volume, box(16, 16, 4));
    kit.finish();
}

TEST_CASE("a layout reaching exactly the end of the buffer is accepted", "[contract]")
{
    PassKit kit;
    // 4 rows of 256 bytes, the last one holding only 16 bytes of the 4 by 4 texels: 3 * 256 + 16 bytes from offset 512.
    const Buffer buffer = kit.buffer(BufferUsage::None, 512 + 3 * 256 + 16);
    kit.list.copyBufferToTexture(buffer, { .offset = 512, .rowPitch = 256 }, inCopyDst(kit, kit.texture()), box(4, 4));
    kit.finish();
}

TEST_CASE("two array layers round trip at consecutive image offsets", "[contract][copy-round-trip]")
{
    // The second layer starts four rows after the first, with 256 bytes between texel rows.
    checkBufferTextureRoundTrip(TextureType::Tex2DArray, { 4, 4, 1 }, 2, { .rowPitch = 256, .rowsPerImage = 4 });
}

TEST_CASE("a padded 3D region round trips with its last slice ending at the buffer's end", "[contract][copy-round-trip]")
{
    // Four padding rows separate the texel rows of the first slice from the start of the last slice.
    checkBufferTextureRoundTrip(TextureType::Tex3D, { 4, 4, 2 }, 1, { .rowPitch = 256, .rowsPerImage = 8 });
}

TEST_CASE("a 3D region round trips two padded slices and a short last slice at a 2048-row stride", "[contract][copy-round-trip]")
{
    // The first two slices each have a stride of 2048 texel rows. The buffer ends at the last texel of the third slice.
    checkBufferTextureRoundTrip(TextureType::Tex3D, { 4, 4, 3 }, 1, { .rowPitch = 512, .rowsPerImage = 2048 });
}

TEST_CASE("a 3D region with a 2049-row stride round trips each depth slice", "[contract][copy-round-trip]")
{
    // Each depth slice starts 2049 texel rows after the previous one. A 512-byte row pitch keeps each start aligned.
    checkBufferTextureRoundTrip(TextureType::Tex3D, { 4, 4, 3 }, 1, { .rowPitch = 512, .rowsPerImage = 2049 });
}

TEST_CASE("a block-compressed region follows blocks and may end at the mip's edge", "[contract]")
{
    test::requireSampled(Format::BC1Unorm);
    PassKit kit;
    const Buffer buffer = kit.buffer(BufferUsage::None, kBig);
    const Texture bc1 = inCopyDst(kit, kit.texture(Format::BC1Unorm, TextureUsage::Sampled, 7));
    kit.list.copyBufferToTexture(buffer, { .rowPitch = 256 }, bc1, TextureRegion{ .offset = { 4, 8, 0 }, .extent = { 8, 4, 1 } });
    // Mip 5 is 2 by 2 texels: not a multiple of the block size, but the box reaches the mip's edge.
    kit.list.copyBufferToTexture(buffer, { .rowPitch = 256 }, bc1, TextureRegion{ .mip = 5, .extent = { 2, 2, 1 } });
    kit.finish();
}

TEST_CASE("copyTexture copies between textures of one format or of sRGB partners", "[contract]")
{
    PassKit kit;
    const Texture linear = inGeneral(kit, kit.texture(Format::RGBA8Unorm));
    const Texture srgb = inGeneral(kit, kit.texture(Format::RGBA8Unorm_sRGB));
    const Texture layered = inGeneral(kit, kit.texture(Format::RGBA8Unorm, TextureUsage::Sampled, 1, 4));
    kit.list.copyTexture(linear, box(64, 64), srgb, box(64, 64));
    orderCopies(kit.list, Access::CopyWrite, Access::CopyRead | Access::CopyWrite);
    kit.list.copyTexture(srgb, box(16, 16), linear, box(16, 16));
    kit.list.copyTexture(
        layered, TextureRegion{ .layers = 2, .extent = { 8, 8, 1 } }, layered, TextureRegion{ .layer = 2, .layers = 2, .extent = { 8, 8, 1 } }
    );
    // Disjoint boxes of layer 3 are still one subresource.
    orderCopies(kit.list, Access::CopyWrite, Access::CopyWrite);
    kit.list.copyTexture(
        layered, TextureRegion{ .layer = 1, .extent = { 8, 8, 1 } }, layered, TextureRegion{ .layer = 3, .offset = { 8, 8, 0 }, .extent = { 8, 8, 1 } }
    );
    // A device need not sample a BC format.
    if (kit.device.formatCapabilities(Format::BC1Unorm).sampled && kit.device.formatCapabilities(Format::BC1Unorm_sRGB).sampled)
    {
        const Texture bc1 = kit.texture(Format::BC1Unorm);
        transition(kit.list, bc1, Layout::Undefined, Layout::CopySrc);
        const Texture bc1Srgb = inCopyDst(kit, kit.texture(Format::BC1Unorm_sRGB));
        kit.list.copyTexture(bc1, box(16, 8), bc1Srgb, box(16, 8));
    }
    kit.finish();
}

TEST_CASE("copyTexture accepts regions of different mips of one texture", "[contract]")
{
    PassKit kit;
    const Texture texture = inGeneral(kit, kit.texture(Format::RGBA8Unorm, TextureUsage::Sampled, 3));
    kit.list.copyTexture(texture, box(8, 8), texture, TextureRegion{ .mip = 1, .extent = { 8, 8, 1 } });
    kit.finish();
}

TEST_CASE("fillBuffer fills a ShaderWrite buffer on a Graphics and a Compute list", "[contract]")
{
    for (const QueueType type : { QueueType::Graphics, QueueType::Compute })
    {
        PassKit kit(type);
        const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite, 256);
        kit.list.fillBuffer(buffer, 0, 256, 0xDEADBEEFu);
        orderCopies(kit.list, Access::CopyWrite, Access::CopyWrite);
        kit.list.fillBuffer(buffer, 4, 4, 0);
        kit.finish();
    }
}

TEST_CASE("clearTexture clears color, depth-stencil and storage textures", "[contract]")
{
    PassKit kit;
    kit.list.clearTexture(inCopyDst(kit, kit.texture(Format::RGBA8Unorm, TextureUsage::RenderTarget, 3, 2)), {}, { .color = { 1, 0, 0, 1 } });
    kit.list.clearTexture(
        inCopyDst(kit, kit.texture(Format::RGBA8Unorm, TextureUsage::RenderTarget)),
        SubresourceRange{ .baseMip = 0, .mipCount = 1, .baseLayer = 0, .layerCount = 1 },
        {}
    );
    kit.list.clearTexture(inCopyDst(kit, kit.texture(Format::D32Float, TextureUsage::DepthStencil)), {}, { .depth = 1.0f });
    kit.list.clearTexture(inCopyDst(kit, kit.texture(Format::D32FloatS8, TextureUsage::DepthStencil)), {}, { .depth = 0.0f, .stencil = 255 });
    kit.list.clearTexture(inCopyDst(kit, kit.texture(Format::RGBA16Float, TextureUsage::Storage)), {}, {});
    kit.finish();
}

TEST_CASE("clearTexture on a Compute list clears a Storage texture", "[contract]")
{
    PassKit kit(QueueType::Compute);
    kit.list.clearTexture(inCopyDst(kit, kit.texture(Format::RGBA8Unorm, TextureUsage::Storage)), {}, {});
    kit.finish();
}

TEST_CASE("copies, fills and clears record again after a render pass", "[contract]")
{
    PassKit kit;
    const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite, 256);
    kit.beginSimplePass();
    kit.list.endRenderPass();
    kit.list.fillBuffer(buffer, 0, 16, 1);
    orderCopies(kit.list, Access::CopyWrite, Access::CopyRead);
    kit.list.copyBuffer(buffer, 0, kit.buffer(BufferUsage::None, 256), 0, 16);
    kit.finish();
}

TEST_CASE("clearTexture accepts maxStorageClearsPerFrame storage mips in each of two frames", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const uint32_t limit = device.capabilities().limits.maxStorageClearsPerFrame;
    // A backend whose storage clears take no descriptor reports UINT32_MAX; clearing that many is not a test.
    if (limit > 65'536)
    {
        destroyDevice(device);
        SKIP("maxStorageClearsPerFrame is " << limit << ", above the 65,536 this case clears");
    }
    const Texture storage = test::requireCreated(
        device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { 16, 16, 1 }, .mips = 4, .usage = TextureUsage::Storage, .label = "test.storage" }
        ),
        "storage texture"
    );
    const Texture attachment = test::requireCreated(
        device.createTexture(
            TextureDesc{
                .format = Format::RGBA8Unorm, .extent = { 16, 16, 1 }, .usage = TextureUsage::RenderTarget | TextureUsage::Storage, .label = "test.target" }
        ),
        "attachment texture"
    );
    const Fence done = test::requireCreated(device.createFence(0, "test.done"), "done fence");
    for (uint64_t frame = 1; frame <= 2; ++frame)
    {
        // Each frame clears exactly the limit, split over two lists; a texture with an attachment usage is not counted.
        device.beginFrame();
        std::array<CommandList, 2> lists{ device.acquireCommandList(QueueType::Graphics, "test.first"),
                                          device.acquireCommandList(QueueType::Graphics, "test.second") };
        test::transition(lists[0], storage, Layout::Undefined, Layout::CopyDst);
        test::transition(lists[0], attachment, Layout::Undefined, Layout::CopyDst);
        for (uint32_t cleared = 0; cleared < limit; cleared += 4)
        {
            CommandList list = lists[cleared < limit / 2 ? 0 : 1];
            if (cleared != 0)
            {
                orderCopies(list, Access::CopyWrite, Access::CopyWrite);
            }
            list.clearTexture(storage, {}, {});
        }
        lists[1].clearTexture(attachment, {}, {});
        for (CommandList& list : lists)
        {
            list.end();
        }
        const std::array<FenceValue, 1> signal{ FenceValue{ done, frame } };
        device.queue(QueueType::Graphics).submit(lists, {}, signal);
        REQUIRE(device.wait(signal[0], UINT64_MAX));
        device.endFrame();
    }
    device.destroy(storage);
    device.destroy(attachment);
    device.destroy(done);
    destroyDevice(device);
}
