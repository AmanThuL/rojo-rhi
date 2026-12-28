//----------------------------------------------------------------------------------------------------------------------
/// @file TransientDeathTests.cpp
/// @brief Death tests for the valid-usage rules of Transient textures across creation, placement, passes, copies and barriers.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Support/Death.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>

using namespace rojoRHI;
using test::PassKit;

namespace {
    constexpr uint64_t kCopyBufferBytes = 1 << 20;
    constexpr BufferTextureLayout kLayout{ .rowPitch = 256 };

    TextureRegion box16()
    {
        return TextureRegion{ .extent = { 16, 16, 1 } };
    }

    Device makeDevice()
    {
        return test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    }

    Texture makeTransientColor(Device device, uint32_t samples = 1)
    {
        return test::requireCreated(
            device.createTexture(
                TextureDesc{ .format = Format::RGBA8Unorm,
                             .extent = { PassKit::kSize, PassKit::kSize, 1 },
                             .samples = samples,
                             .usage = TextureUsage::RenderTarget | TextureUsage::Transient,
                             .label = "death.transient.color" }
            ),
            "transient color texture"
        );
    }

    Texture makeTransientDepth(Device device, Format format = Format::D32Float)
    {
        return test::requireCreated(
            device.createTexture(
                TextureDesc{ .format = format,
                             .extent = { PassKit::kSize, PassKit::kSize, 1 },
                             .usage = TextureUsage::DepthStencil | TextureUsage::Transient,
                             .label = "death.transient.depth" }
            ),
            "transient depth texture"
        );
    }

    void recordTextureBarrier(PassKit& kit, const TextureBarrier& entry)
    {
        const std::array<TextureBarrier, 1> barriers{ entry };
        kit.list.barrier({}, {}, barriers);
    }
} // namespace

TEST_CASE("VU-rojo-texture-0048 Transient has neither RenderTarget nor DepthStencil", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-texture-0048", [] {
        Device device = makeDevice();
        (void)device.createTexture(TextureDesc{ .format = Format::RGBA8Unorm, .extent = { 64, 64, 1 }, .usage = TextureUsage::Transient });
    });
}

TEST_CASE("VU-rojo-texture-0048 Transient is combined with Sampled", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-texture-0048", [] {
        Device device = makeDevice();
        (void)device.createTexture(
            TextureDesc{
                .format = Format::RGBA8Unorm, .extent = { 64, 64, 1 }, .usage = TextureUsage::RenderTarget | TextureUsage::Transient | TextureUsage::Sampled }
        );
    });
}

TEST_CASE("VU-rojo-texture-0048 Transient is combined with Storage", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-texture-0048", [] {
        Device device = makeDevice();
        (void)device.createTexture(
            TextureDesc{
                .format = Format::RGBA8Unorm, .extent = { 64, 64, 1 }, .usage = TextureUsage::RenderTarget | TextureUsage::Transient | TextureUsage::Storage }
        );
    });
}

TEST_CASE("VU-rojo-texture-0048 Transient is combined with Sparse", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-texture-0048", [] {
        Device device = makeDevice();
        core::coreOf(device).capabilities().placementSparse = true;
        (void)device.createTexture(
            TextureDesc{
                .format = Format::RGBA8Unorm, .extent = { 64, 64, 1 }, .usage = TextureUsage::RenderTarget | TextureUsage::Transient | TextureUsage::Sparse }
        );
    });
}

TEST_CASE("VU-rojo-texture-0048 Transient is combined with an unknown usage bit", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-texture-0048", [] {
        Device device = makeDevice();
        (void)device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm,
                         .extent = { 64, 64, 1 },
                         .usage = TextureUsage::RenderTarget | TextureUsage::Transient | static_cast<TextureUsage>(1u << 7) }
        );
    });
}

TEST_CASE("VU-rojo-texture-0049 a Transient texture is not Tex2D", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-texture-0049", [] {
        Device device = makeDevice();
        (void)device.createTexture(
            TextureDesc{ .type = TextureType::Tex1D,
                         .format = Format::RGBA8Unorm,
                         .extent = { 64, 1, 1 },
                         .usage = TextureUsage::RenderTarget | TextureUsage::Transient }
        );
    });
}

TEST_CASE("VU-rojo-texture-0049 a Transient texture has two mips", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-texture-0049", [] {
        Device device = makeDevice();
        (void)device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { 64, 64, 1 }, .mips = 2, .usage = TextureUsage::RenderTarget | TextureUsage::Transient }
        );
    });
}

TEST_CASE("VU-rojo-heap-0007 placement requirements are requested for a Transient texture", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-heap-0007", [] {
        Device device = makeDevice();
        (void)device.placementRequirements(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { 64, 64, 1 }, .usage = TextureUsage::RenderTarget | TextureUsage::Transient }
        );
    });
}

TEST_CASE("VU-rojo-heap-0008 a Transient texture is placed in a heap", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-heap-0008", [] {
        Device device = makeDevice();
        const Heap heap = test::requireCreated(device.createHeap({ .size = 1 << 20 }), "heap");
        (void)device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { 64, 64, 1 }, .usage = TextureUsage::RenderTarget | TextureUsage::Transient }, {}, { heap, 0 }
        );
    });
}

TEST_CASE("VU-rojo-cmd-0089 a Transient color attachment uses LoadOp::Load", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0089", [] {
        PassKit kit;
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{
            .texture = makeTransientColor(kit.device), .load = LoadOp::Load, .store = StoreOp::DontCare } };
        kit.list.beginRenderPass(test::fullPass(colors));
    });
}

TEST_CASE("VU-rojo-cmd-0089 a Transient color attachment uses StoreOp::Store", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0089", [] {
        PassKit kit;
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{
            .texture = makeTransientColor(kit.device), .load = LoadOp::Clear, .store = StoreOp::Store } };
        kit.list.beginRenderPass(test::fullPass(colors));
    });
}

TEST_CASE("VU-rojo-cmd-0090 a resolve target is Transient", "[contract][death]")
{
    const uint32_t samples = test::requireDeathTestMultisampledCount(Format::RGBA8Unorm, "RGBA8Unorm", ~0u, true);
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0090", [samples] {
        PassKit kit;
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = kit.target(Format::RGBA8Unorm, samples),
                                                                      .load = LoadOp::Clear,
                                                                      .store = StoreOp::DontCare,
                                                                      .resolve = makeTransientColor(kit.device) } };
        kit.list.beginRenderPass(test::fullPass(colors));
    });
}

TEST_CASE("VU-rojo-cmd-0091 a Transient D32Float depth attachment uses LoadOp::Load", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0091", [] {
        PassKit kit;
        kit.list.beginRenderPass(
            RenderPassDesc{ .depth = { .texture = makeTransientDepth(kit.device), .load = LoadOp::Load, .store = StoreOp::DontCare },
                            .area = { 0, 0, PassKit::kSize, PassKit::kSize } }
        );
    });
}

TEST_CASE("VU-rojo-cmd-0091 a Transient D32Float depth attachment uses StoreOp::Store", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0091", [] {
        PassKit kit;
        kit.list.beginRenderPass(
            RenderPassDesc{ .depth = { .texture = makeTransientDepth(kit.device), .load = LoadOp::Clear, .store = StoreOp::Store },
                            .area = { 0, 0, PassKit::kSize, PassKit::kSize } }
        );
    });
}

TEST_CASE("VU-rojo-cmd-0091 a Transient D32FloatS8 depth attachment uses stencil LoadOp::Load", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0091", [] {
        PassKit kit;
        kit.list.beginRenderPass(
            RenderPassDesc{ .depth = { .texture = makeTransientDepth(kit.device, Format::D32FloatS8),
                                       .load = LoadOp::Clear,
                                       .store = StoreOp::DontCare,
                                       .stencilLoad = LoadOp::Load,
                                       .stencilStore = StoreOp::DontCare },
                            .area = { 0, 0, PassKit::kSize, PassKit::kSize } }
        );
    });
}

TEST_CASE("VU-rojo-cmd-0091 a Transient D32FloatS8 depth attachment uses stencil StoreOp::Store", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0091", [] {
        PassKit kit;
        kit.list.beginRenderPass(
            RenderPassDesc{ .depth = { .texture = makeTransientDepth(kit.device, Format::D32FloatS8),
                                       .load = LoadOp::Clear,
                                       .store = StoreOp::DontCare,
                                       .stencilLoad = LoadOp::Clear,
                                       .stencilStore = StoreOp::Store },
                            .area = { 0, 0, PassKit::kSize, PassKit::kSize } }
        );
    });
}

TEST_CASE("VU-rojo-cmd-0092 copyBufferToTexture writes a Transient texture", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0092", [] {
        PassKit kit;
        kit.list.copyBufferToTexture(kit.buffer(BufferUsage::None, kCopyBufferBytes), kLayout, makeTransientColor(kit.device), box16());
    });
}

TEST_CASE("VU-rojo-cmd-0093 copyTextureToBuffer reads a Transient texture", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0093", [] {
        PassKit kit;
        kit.list.copyTextureToBuffer(makeTransientColor(kit.device), box16(), kit.buffer(BufferUsage::None, kCopyBufferBytes), kLayout);
    });
}

TEST_CASE("VU-rojo-cmd-0094 copyTexture reads a Transient texture", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0094", [] {
        PassKit kit;
        kit.list.copyTexture(makeTransientColor(kit.device), box16(), kit.texture(), box16());
    });
}

TEST_CASE("VU-rojo-cmd-0094 copyTexture writes a Transient texture", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0094", [] {
        PassKit kit;
        kit.list.copyTexture(kit.texture(), box16(), makeTransientColor(kit.device), box16());
    });
}

TEST_CASE("VU-rojo-cmd-0095 clearTexture clears a Transient texture", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0095", [] {
        PassKit kit;
        kit.list.clearTexture(makeTransientColor(kit.device), {}, {});
    });
}

TEST_CASE("VU-rojo-sync-0029 a barrier of a Transient texture is recorded on a Compute list", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0029", [] {
        PassKit kit(QueueType::Compute);
        recordTextureBarrier(
            kit,
            TextureBarrier{
                .texture = makeTransientColor(kit.device), .dstStage = Stage::All, .oldLayout = Layout::Undefined, .newLayout = Layout::ColorAttachment }
        );
    });
}

TEST_CASE("VU-rojo-sync-0029 a barrier of a Transient texture is recorded on a Copy list", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0029", [] {
        PassKit kit(QueueType::Copy);
        recordTextureBarrier(
            kit,
            TextureBarrier{
                .texture = makeTransientColor(kit.device), .dstStage = Stage::All, .oldLayout = Layout::Undefined, .newLayout = Layout::ColorAttachment }
        );
    });
}

TEST_CASE("VU-rojo-sync-0029 a barrier of a Transient texture starts from General", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0029", [] {
        PassKit kit;
        recordTextureBarrier(
            kit,
            TextureBarrier{ .texture = makeTransientColor(kit.device),
                            .dstStage = Stage::ColorAttachment,
                            .dstAccess = Access::ColorAttachmentWrite,
                            .oldLayout = Layout::General,
                            .newLayout = Layout::ColorAttachment }
        );
    });
}

TEST_CASE("VU-rojo-sync-0029 a barrier of a Transient texture starts from ShaderRead", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0029", [] {
        PassKit kit;
        recordTextureBarrier(
            kit,
            TextureBarrier{ .texture = makeTransientColor(kit.device),
                            .dstStage = Stage::ColorAttachment,
                            .dstAccess = Access::ColorAttachmentWrite,
                            .oldLayout = Layout::ShaderRead,
                            .newLayout = Layout::ColorAttachment }
        );
    });
}

TEST_CASE("VU-rojo-sync-0029 a barrier of a Transient texture starts from ShaderWrite", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0029", [] {
        PassKit kit;
        recordTextureBarrier(
            kit,
            TextureBarrier{ .texture = makeTransientColor(kit.device),
                            .dstStage = Stage::ColorAttachment,
                            .dstAccess = Access::ColorAttachmentWrite,
                            .oldLayout = Layout::ShaderWrite,
                            .newLayout = Layout::ColorAttachment }
        );
    });
}

TEST_CASE("VU-rojo-sync-0029 a barrier of a Transient texture starts from DepthStencilRead", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0029", [] {
        PassKit kit;
        recordTextureBarrier(
            kit,
            TextureBarrier{ .texture = makeTransientColor(kit.device),
                            .dstStage = Stage::ColorAttachment,
                            .dstAccess = Access::ColorAttachmentWrite,
                            .oldLayout = Layout::DepthStencilRead,
                            .newLayout = Layout::ColorAttachment }
        );
    });
}

TEST_CASE("VU-rojo-sync-0029 a barrier of a Transient texture starts from CopySrc", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0029", [] {
        PassKit kit;
        recordTextureBarrier(
            kit,
            TextureBarrier{ .texture = makeTransientColor(kit.device),
                            .dstStage = Stage::ColorAttachment,
                            .dstAccess = Access::ColorAttachmentWrite,
                            .oldLayout = Layout::CopySrc,
                            .newLayout = Layout::ColorAttachment }
        );
    });
}

TEST_CASE("VU-rojo-sync-0029 a barrier of a Transient texture starts from CopyDst", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0029", [] {
        PassKit kit;
        recordTextureBarrier(
            kit,
            TextureBarrier{ .texture = makeTransientColor(kit.device),
                            .dstStage = Stage::ColorAttachment,
                            .dstAccess = Access::ColorAttachmentWrite,
                            .oldLayout = Layout::CopyDst,
                            .newLayout = Layout::ColorAttachment }
        );
    });
}

TEST_CASE("VU-rojo-sync-0029 a barrier of a Transient texture moves to General", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0029", [] {
        PassKit kit;
        recordTextureBarrier(
            kit,
            TextureBarrier{ .texture = makeTransientColor(kit.device), .dstStage = Stage::Copy, .oldLayout = Layout::Undefined, .newLayout = Layout::General }
        );
    });
}

TEST_CASE("VU-rojo-sync-0029 a barrier of a Transient texture moves to CopySrc", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0029", [] {
        PassKit kit;
        recordTextureBarrier(
            kit,
            TextureBarrier{ .texture = makeTransientColor(kit.device), .dstStage = Stage::Copy, .oldLayout = Layout::Undefined, .newLayout = Layout::CopySrc }
        );
    });
}

TEST_CASE("VU-rojo-sync-0029 a barrier of a Transient texture moves to CopyDst", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0029", [] {
        PassKit kit;
        recordTextureBarrier(
            kit,
            TextureBarrier{ .texture = makeTransientColor(kit.device), .dstStage = Stage::Copy, .oldLayout = Layout::Undefined, .newLayout = Layout::CopyDst }
        );
    });
}
