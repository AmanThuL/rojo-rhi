//----------------------------------------------------------------------------------------------------------------------
/// @file NullColorReadDeathTests.cpp
/// @brief Death tests for the rules of reading a color attachment in its render pass, on the Null backend.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Pipelines.h"
#include "Support/Death.h"
#include "Support/Null/NullLibrary.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kSize = 64;

    Device makeDevice(bool validation = false)
    {
        return test::requireCreated(createDevice(DeviceDesc{ .validation = validation, .pipelineCacheData = false }), "device");
    }

    ShaderLibrary makeLibrary(Device device, uint32_t readMask = 1u)
    {
        std::vector<std::byte> blob =
            test::nullLibrary({ { "vsMain", "vertex" }, { "msMain", "mesh" }, { "fsWrite", "fragment" }, { "fsRead", "fragment" } }, core::kShaderAbiVersion);
        const std::string line = std::format("colorreads fsRead {}\n", readMask);
        const auto* bytes = reinterpret_cast<const std::byte*>(line.data());
        blob.insert(blob.end(), bytes, bytes + line.size());
        return test::requireCreated(device.loadShaderLibrary(blob, "death.colorread.library"), "shader library");
    }

    Texture makeTexture(
        Device device, Format format = Format::RGBA8Unorm, TextureUsage usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead, uint32_t samples = 1
    )
    {
        return test::requireCreated(
            device.createTexture(
                TextureDesc{ .format = format, .extent = { kSize, kSize, 1 }, .samples = samples, .usage = usage, .label = "death.colorread.texture" }
            ),
            "texture"
        );
    }

    Pipeline makeGraphics(Device device, ShaderLibrary library, std::span<const ColorTarget> targets, std::string_view fragment, bool mesh = false)
    {
        GraphicsPipelineDesc desc{ .fragment = { library, fragment }, .colors = targets, .label = "death.colorread.pipeline" };
        if (mesh)
        {
            desc.mesh = { library, "msMain" };
        }
        else
        {
            desc.vertex = { library, "vsMain" };
        }
        return test::requireCreated(device.createPipeline(desc), "graphics pipeline");
    }

    void setViewportAndScissor(CommandList list)
    {
        list.setViewport({ .width = static_cast<float>(kSize), .height = static_cast<float>(kSize) });
        list.setScissor({ 0, 0, kSize, kSize });
    }

    // Opens a pass whose attachment 0 lacks readInPass and attachment 1 has it, records a colorReadBarrier so every
    // ordering rule holds, and binds a pipeline whose fragment entry reads attachment 0.
    struct UnreadablePass
    {
        Device device;
        CommandList list;
        Buffer indices;
        Buffer args;
    };

    UnreadablePass beginUnreadablePass(bool mesh = false)
    {
        Device device = makeDevice();
        const ShaderLibrary library = makeLibrary(device, 1u << 0);
        const Texture plain = makeTexture(device, Format::RGBA8Unorm, TextureUsage::RenderTarget);
        const Texture readable = makeTexture(device, Format::RGBA8Unorm, TextureUsage::RenderTarget | TextureUsage::AttachmentRead);
        const std::array<ColorTarget, 2> targets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None },
                                                  ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None } };
        const Pipeline reader = makeGraphics(device, library, targets, "fsRead", mesh);
        const Buffer indices = test::requireCreated(device.createBuffer(BufferDesc{ .size = 64, .usage = BufferUsage::Index }), "index buffer");
        const Buffer args = test::requireCreated(device.createBuffer(BufferDesc{ .size = 256, .usage = BufferUsage::IndirectArgs }), "indirect buffer");
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.0088");
        test::transition(list, plain, Layout::Undefined, Layout::ColorAttachment);
        test::transition(list, readable, Layout::Undefined, Layout::AttachmentRead);
        const std::array<ColorAttachment, 2> colors{ ColorAttachment{ .texture = plain, .load = LoadOp::Clear },
                                                     ColorAttachment{ .texture = readable, .load = LoadOp::Clear, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize }, .label = "death.0088.pass" });
        list.colorReadBarrier();
        list.setPipeline(reader);
        setViewportAndScissor(list);
        return { device, list, indices, args };
    }

    // Opens a validating pass with one readInPass attachment in Layout::AttachmentRead and pipelines that write and read it.
    struct ValidatingPass
    {
        Device device;
        CommandList list;
        Pipeline writer;
        Pipeline reader;
        Buffer args;
    };

    ValidatingPass beginValidatingPass()
    {
        Device device = makeDevice(true);
        const ShaderLibrary library = makeLibrary(device, 1u << 0);
        const Texture target = makeTexture(device);
        const std::array<ColorTarget, 1> writeTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::All } };
        const std::array<ColorTarget, 1> readTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None } };
        const Pipeline writer = makeGraphics(device, library, writeTargets, "fsWrite");
        const Pipeline reader = makeGraphics(device, library, readTargets, "fsRead");
        const Buffer args = test::requireCreated(device.createBuffer(BufferDesc{ .size = 256, .usage = BufferUsage::IndirectArgs }), "indirect buffer");
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.order");
        test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize }, .label = "death.order.pass" });
        setViewportAndScissor(list);
        return { device, list, writer, reader, args };
    }
} // namespace

TEST_CASE("VU-rojo-texture-0046 AttachmentRead is requested without RenderTarget", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-texture-0046", [] {
        Device device = makeDevice();
        (void)device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kSize, kSize, 1 }, .usage = TextureUsage::Sampled | TextureUsage::AttachmentRead }
        );
    });
}

TEST_CASE("VU-rojo-texture-0047 AttachmentRead is requested without colorAttachmentRead", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-texture-0047", [] {
        Device device = makeDevice();
        core::coreOf(device).capabilities().colorAttachmentRead = false;
        (void)device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kSize, kSize, 1 }, .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead }
        );
    });
}

TEST_CASE("VU-rojo-sync-0028 a barrier moves a texture without AttachmentRead to Layout::AttachmentRead", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0028", [] {
        Device device = makeDevice();
        const Texture texture = makeTexture(device, Format::RGBA8Unorm, TextureUsage::RenderTarget);
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.sync0028");
        const std::array<TextureBarrier, 1> barriers{ TextureBarrier{ .texture = texture,
                                                                      .dstStage = Stage::ColorAttachment,
                                                                      .dstAccess = Access::ColorAttachmentWrite,
                                                                      .oldLayout = Layout::Undefined,
                                                                      .newLayout = Layout::AttachmentRead } };
        list.barrier({}, {}, barriers);
    });
}

TEST_CASE("VU-rojo-sync-0016 a barrier into Layout::AttachmentRead names Resolve access", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0016", [] {
        Device device = makeDevice();
        const Texture texture = makeTexture(device);
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.sync0016");
        const std::array<TextureBarrier, 1> barriers{ TextureBarrier{ .texture = texture,
                                                                      .dstStage = Stage::Resolve,
                                                                      .dstAccess = Access::Resolve,
                                                                      .oldLayout = Layout::Undefined,
                                                                      .newLayout = Layout::AttachmentRead } };
        list.barrier({}, {}, barriers);
    });
}

TEST_CASE("VU-rojo-cmd-0078 readInPass is set on a texture created without AttachmentRead", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0078", [] {
        Device device = makeDevice();
        const Texture texture = makeTexture(device, Format::RGBA8Unorm, TextureUsage::RenderTarget);
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.cmd0078");
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize } });
    });
}

TEST_CASE("VU-rojo-cmd-0079 readInPass is set on a multisampled texture", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0079", [] {
        Device device = makeDevice();
        const Texture texture = makeTexture(device, Format::RGBA8Unorm, TextureUsage::RenderTarget | TextureUsage::AttachmentRead, 4);
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.cmd0079.msaa");
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize } });
    });
}

TEST_CASE("VU-rojo-cmd-0079 readInPass is set with a resolve target", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0079", [] {
        Device device = makeDevice();
        const Texture texture = makeTexture(device);
        const Texture resolve = makeTexture(device, Format::RGBA8Unorm, TextureUsage::RenderTarget);
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.cmd0079.resolve");
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .resolve = resolve, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize } });
    });
}

TEST_CASE("VU-rojo-cmd-0080 readInPass is set on an unsigned-integer format", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0080", [] {
        Device device = makeDevice();
        const Texture texture = makeTexture(device, Format::RGBA8Uint);
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.cmd0080");
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = texture, .load = LoadOp::DontCare, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize } });
    });
}

TEST_CASE("VU-rojo-cmd-0081 a readInPass attachment is in Layout::ColorAttachment at beginRenderPass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0081", [] {
        Device device = makeDevice(true);
        const Texture texture = makeTexture(device);
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.cmd0081");
        test::transition(list, texture, Layout::Undefined, Layout::ColorAttachment);
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize } });
        list.endRenderPass();
        list.end();
        device.queue(QueueType::Graphics).submit(std::array{ list });
    });
}

TEST_CASE("VU-rojo-cmd-0007 a non-readInPass attachment is in Layout::AttachmentRead at beginRenderPass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0007", [] {
        Device device = makeDevice(true);
        const Texture texture = makeTexture(device);
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.cmd0007");
        test::transition(list, texture, Layout::Undefined, Layout::AttachmentRead);
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .readInPass = false } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize } });
        list.endRenderPass();
        list.end();
        device.queue(QueueType::Graphics).submit(std::array{ list });
    });
}

TEST_CASE("VU-rojo-cmd-0082 readInPass is set on color attachment 4", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0082", [] {
        Device device = makeDevice();
        std::array<ColorAttachment, 5> colors;
        for (size_t i = 0; i < 4; ++i)
        {
            colors[i] = ColorAttachment{ .texture = makeTexture(device, Format::R8Unorm, TextureUsage::RenderTarget), .load = LoadOp::Clear };
        }
        colors[4] = ColorAttachment{ .texture = makeTexture(device, Format::R8Unorm), .load = LoadOp::Clear, .readInPass = true };
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.cmd0082");
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize } });
    });
}

TEST_CASE("VU-rojo-cmd-0083 colorReadBarrier is recorded outside a render pass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0083", [] {
        Device device = makeDevice();
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.cmd0083");
        list.colorReadBarrier();
    });
}

TEST_CASE("VU-rojo-cmd-0084 colorReadBarrier is recorded in a pass with no readInPass attachment", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0084", [] {
        Device device = makeDevice();
        const Texture texture = makeTexture(device, Format::RGBA8Unorm, TextureUsage::RenderTarget);
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.cmd0084");
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize } });
        list.colorReadBarrier();
    });
}

TEST_CASE("VU-rojo-cmd-0085 a reading draw follows a writing draw with no colorReadBarrier between", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0085", [] {
        ValidatingPass pass = beginValidatingPass();
        // A barrier before the writing draw satisfies VU-rojo-cmd-0087, leaving only VU-rojo-cmd-0085 broken.
        pass.list.colorReadBarrier();
        pass.list.setPipeline(pass.writer);
        pass.list.draw(3, 1);
        pass.list.setPipeline(pass.reader);
        pass.list.draw(3, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0085 an indirect reading draw follows a writing draw with no colorReadBarrier between", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0085", [] {
        ValidatingPass pass = beginValidatingPass();
        pass.list.colorReadBarrier();
        pass.list.setPipeline(pass.writer);
        pass.list.draw(3, 1);
        pass.list.setPipeline(pass.reader);
        pass.list.drawIndirect(pass.device.address(pass.args), 1);
    });
}

TEST_CASE("VU-rojo-cmd-0085 a reading draw follows a zero-count writing draw with no colorReadBarrier between", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0085", [] {
        ValidatingPass pass = beginValidatingPass();
        pass.list.colorReadBarrier();
        pass.list.setPipeline(pass.writer);
        pass.list.draw(0, 1);
        pass.list.setPipeline(pass.reader);
        pass.list.draw(3, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0086 a writing draw follows a reading draw with no colorReadBarrier between", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0086", [] {
        ValidatingPass pass = beginValidatingPass();
        pass.list.colorReadBarrier();
        pass.list.setPipeline(pass.reader);
        pass.list.draw(3, 1);
        pass.list.setPipeline(pass.writer);
        pass.list.draw(3, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0086 a writing draw follows a zero-count reading draw with no colorReadBarrier between", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0086", [] {
        ValidatingPass pass = beginValidatingPass();
        pass.list.colorReadBarrier();
        pass.list.setPipeline(pass.reader);
        pass.list.draw(0, 1);
        pass.list.setPipeline(pass.writer);
        pass.list.draw(3, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0087 a reading draw runs with no colorReadBarrier in the pass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0087", [] {
        ValidatingPass pass = beginValidatingPass();
        pass.list.setPipeline(pass.reader);
        pass.list.draw(3, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0087 a zero-count reading draw runs with no colorReadBarrier in the pass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0087", [] {
        ValidatingPass pass = beginValidatingPass();
        pass.list.setPipeline(pass.reader);
        pass.list.draw(0, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0088 draw reads a color attachment without readInPass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0088", [] {
        UnreadablePass pass = beginUnreadablePass();
        pass.list.draw(3, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0088 a zero-count draw reads a color attachment without readInPass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0088", [] {
        UnreadablePass pass = beginUnreadablePass();
        pass.list.draw(0, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0088 drawIndexed reads a color attachment without readInPass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0088", [] {
        UnreadablePass pass = beginUnreadablePass();
        pass.list.drawIndexed(pass.indices, IndexType::UInt16, 3);
    });
}

TEST_CASE("VU-rojo-cmd-0088 drawMeshTasks reads a color attachment without readInPass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0088", [] {
        UnreadablePass pass = beginUnreadablePass(true);
        pass.list.drawMeshTasks(1, 1, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0088 drawIndirect reads a color attachment without readInPass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0088", [] {
        UnreadablePass pass = beginUnreadablePass();
        pass.list.drawIndirect(pass.device.address(pass.args), 1);
    });
}

TEST_CASE("VU-rojo-cmd-0088 drawIndexedIndirect reads a color attachment without readInPass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0088", [] {
        UnreadablePass pass = beginUnreadablePass();
        pass.list.drawIndexedIndirect(pass.indices, IndexType::UInt16, pass.device.address(pass.args), 1);
    });
}

TEST_CASE("VU-rojo-cmd-0088 drawMeshTasksIndirect reads a color attachment without readInPass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0088", [] {
        UnreadablePass pass = beginUnreadablePass(true);
        pass.list.drawMeshTasksIndirect(pass.device.address(pass.args), 1);
    });
}

TEST_CASE("VU-rojo-pipeline-0035 a fragment entry reads a color attachment without colorAttachmentRead", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0035", [] {
        Device device = makeDevice();
        const ShaderLibrary library = makeLibrary(device, 1u << 0);
        core::coreOf(device).capabilities().colorAttachmentRead = false;
        const std::array<ColorTarget, 1> colors{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None } };
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsRead" }, .colors = colors });
    });
}

TEST_CASE("VU-rojo-pipeline-0036 a fragment entry reads a color attachment index outside colors", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0036", [] {
        Device device = makeDevice();
        const ShaderLibrary library = makeLibrary(device, 1u << 1);
        const std::array<ColorTarget, 1> colors{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None } };
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsRead" }, .colors = colors });
    });
}

TEST_CASE("VU-rojo-pipeline-0036 a fragment entry reads an unsigned-integer color target", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0036", [] {
        Device device = makeDevice();
        const ShaderLibrary library = makeLibrary(device, 1u << 0);
        const std::array<ColorTarget, 1> colors{ ColorTarget{ .format = Format::RGBA8Uint, .writeMask = ColorWriteMask::None } };
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsRead" }, .colors = colors });
    });
}

TEST_CASE("VU-rojo-pipeline-0037 a fragment entry reads a color target whose writeMask is not None", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0037", [] {
        Device device = makeDevice();
        const ShaderLibrary library = makeLibrary(device, 1u << 0);
        const std::array<ColorTarget, 1> colors{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::R } };
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsRead" }, .colors = colors });
    });
}

TEST_CASE("VU-rojo-sync-0024 a barrier into a reading pass omits ColorAttachmentRead", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-sync-0024", [] {
        Device device = makeDevice(true);
        const ShaderLibrary library = makeLibrary(device, 1u << 0);
        const Texture target = makeTexture(device);
        const std::array<ColorTarget, 1> readTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None } };
        const Pipeline reader = makeGraphics(device, library, readTargets, "fsRead");
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "death.sync0024");
        test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
        const std::array<ColorAttachment, 1> firstColors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = firstColors, .area = { 0, 0, kSize, kSize }, .label = "first" });
        list.endRenderPass();
        // Moves to AttachmentRead and covers writes, but omits ColorAttachmentRead which the next pass's reading draw adds.
        const std::array<TextureBarrier, 1> toRead{ TextureBarrier{ .texture = target,
                                                                    .srcStage = Stage::ColorAttachment,
                                                                    .srcAccess = Access::ColorAttachmentWrite,
                                                                    .dstStage = Stage::ColorAttachment,
                                                                    .dstAccess = Access::ColorAttachmentWrite,
                                                                    .oldLayout = Layout::ColorAttachment,
                                                                    .newLayout = Layout::AttachmentRead } };
        list.barrier({}, {}, toRead);
        const std::array<ColorAttachment, 1> secondColors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = secondColors, .area = { 0, 0, kSize, kSize }, .label = "second" });
        list.colorReadBarrier();
        list.setPipeline(reader);
        setViewportAndScissor(list);
        list.draw(3, 1);
        list.endRenderPass();
        list.end();
        device.queue(QueueType::Graphics).submit(std::array{ list });
    });
}
