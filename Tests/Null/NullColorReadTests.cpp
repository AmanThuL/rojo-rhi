//----------------------------------------------------------------------------------------------------------------------
/// @file NullColorReadTests.cpp
/// @brief Tests valid color attachment reads inside a render pass and the recorded command counter on the Null backend.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Pipelines.h"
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
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kSize = 64;
#ifdef NDEBUG
    constexpr bool kValidate = false;
#else
    constexpr bool kValidate = true;
#endif

    // Holds one Null device and the objects a case creates, destroying each before device teardown so validation emits no leak warning.
    struct ColorReadSession
    {
        Device device;
        std::vector<Texture> textures;
        std::vector<Pipeline> pipelines;
        std::vector<ShaderLibrary> libraries;

        ColorReadSession() : device(test::requireCreated(createDevice(DeviceDesc{ .validation = kValidate, .pipelineCacheData = false }), "device"))
        {
        }

        ShaderLibrary library(uint32_t readMask = 1u)
        {
            std::vector<std::byte> blob =
                test::nullLibrary({ { "vsMain", "vertex" }, { "fsWrite", "fragment" }, { "fsRead", "fragment" } }, core::kShaderAbiVersion);
            const std::string line = std::format("colorreads fsRead {}\n", readMask);
            const auto* bytes = reinterpret_cast<const std::byte*>(line.data());
            blob.insert(blob.end(), bytes, bytes + line.size());
            const ShaderLibrary loaded = test::requireCreated(device.loadShaderLibrary(blob, "null.colorread.library"), "shader library");
            libraries.push_back(loaded);
            return loaded;
        }

        Texture target(Format format = Format::RGBA8Unorm)
        {
            const Texture created = test::requireCreated(
                device.createTexture(
                    TextureDesc{ .format = format,
                                 .extent = { kSize, kSize, 1 },
                                 .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead,
                                 .label = "null.colorread.target" }
                ),
                "texture"
            );
            textures.push_back(created);
            return created;
        }

        Pipeline graphics(ShaderLibrary lib, std::span<const ColorTarget> targets, std::string_view fragment)
        {
            const Pipeline created = test::requireCreated(
                device.createPipeline(
                    GraphicsPipelineDesc{ .vertex = { lib, "vsMain" }, .fragment = { lib, fragment }, .colors = targets, .label = "null.colorread.pipe" }
                ),
                "graphics pipeline"
            );
            pipelines.push_back(created);
            return created;
        }

        Counters finish(CommandList list)
        {
            list.end();
            device.queue(QueueType::Graphics).submit(std::array{ list });
            device.endFrame();
            const Counters counts = device.counters();
            for (const Pipeline pipeline : pipelines)
            {
                device.destroy(pipeline);
            }
            for (const ShaderLibrary lib : libraries)
            {
                device.destroy(lib);
            }
            for (const Texture texture : textures)
            {
                device.destroy(texture);
            }
            destroyDevice(device);
            return counts;
        }
    };

    void setViewportAndScissor(CommandList list)
    {
        list.setViewport({ .width = static_cast<float>(kSize), .height = static_cast<float>(kSize) });
        list.setScissor({ 0, 0, kSize, kSize });
    }
} // namespace

TEST_CASE("a write, colorReadBarrier and read of a color attachment in one pass are accepted", "[null]")
{
    ColorReadSession session;
    const ShaderLibrary library = session.library(1u << 0);
    const Texture target = session.target();
    const std::array<ColorTarget, 1> writeTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::All } };
    const std::array<ColorTarget, 1> readTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None } };
    const Pipeline writer = session.graphics(library, writeTargets, "fsWrite");
    const Pipeline reader = session.graphics(library, readTargets, "fsRead");
    session.device.beginFrame();
    CommandList list = session.device.acquireCommandList(QueueType::Graphics, "null.colorread.w_b_r");
    test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
    const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .readInPass = true } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize }, .label = "pass" });
    setViewportAndScissor(list);
    list.setPipeline(writer);
    list.draw(3, 1);
    list.colorReadBarrier();
    list.setPipeline(reader);
    list.draw(3, 1);
    list.endRenderPass();
    (void)session.finish(list);
}

TEST_CASE("a read, colorReadBarrier and write of a color attachment in one pass are accepted", "[null]")
{
    ColorReadSession session;
    const ShaderLibrary library = session.library(1u << 0);
    const Texture target = session.target();
    const std::array<ColorTarget, 1> writeTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::All } };
    const std::array<ColorTarget, 1> readTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None } };
    const Pipeline writer = session.graphics(library, writeTargets, "fsWrite");
    const Pipeline reader = session.graphics(library, readTargets, "fsRead");
    session.device.beginFrame();
    CommandList list = session.device.acquireCommandList(QueueType::Graphics, "null.colorread.r_b_w");
    test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
    const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .readInPass = true } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize }, .label = "pass" });
    setViewportAndScissor(list);
    list.colorReadBarrier();
    list.setPipeline(reader);
    list.draw(3, 1);
    list.colorReadBarrier();
    list.setPipeline(writer);
    list.draw(3, 1);
    list.endRenderPass();
    (void)session.finish(list);
}

TEST_CASE("a clear followed by colorReadBarrier and a reading draw is accepted", "[null]")
{
    ColorReadSession session;
    const ShaderLibrary library = session.library(1u << 0);
    const Texture target = session.target();
    const std::array<ColorTarget, 1> readTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None } };
    const Pipeline reader = session.graphics(library, readTargets, "fsRead");
    session.device.beginFrame();
    CommandList list = session.device.acquireCommandList(QueueType::Graphics, "null.colorread.clear_b_r");
    test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
    const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .readInPass = true } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize }, .label = "pass" });
    setViewportAndScissor(list);
    list.colorReadBarrier();
    list.setPipeline(reader);
    list.draw(3, 1);
    list.endRenderPass();
    (void)session.finish(list);
}

TEST_CASE("reading one color attachment and writing another need no colorReadBarrier between them", "[null]")
{
    ColorReadSession session;
    const ShaderLibrary library = session.library(1u << 0);
    const Texture first = session.target();
    const Texture second = session.target();
    const std::array<ColorTarget, 2> readZeroWriteOne{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None },
                                                       ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::All } };
    const std::array<ColorTarget, 2> writeOneOnly{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None },
                                                   ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::All } };
    const Pipeline readerWriter = session.graphics(library, readZeroWriteOne, "fsRead");
    const Pipeline writer = session.graphics(library, writeOneOnly, "fsWrite");
    session.device.beginFrame();
    CommandList list = session.device.acquireCommandList(QueueType::Graphics, "null.colorread.two");
    test::transition(list, first, Layout::Undefined, Layout::AttachmentRead);
    test::transition(list, second, Layout::Undefined, Layout::AttachmentRead);
    const std::array<ColorAttachment, 2> colors{ ColorAttachment{ .texture = first, .load = LoadOp::Clear, .readInPass = true },
                                                 ColorAttachment{ .texture = second, .load = LoadOp::Clear, .readInPass = true } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize }, .label = "pass" });
    setViewportAndScissor(list);
    list.colorReadBarrier();
    // Draw 1 reads attachment 0 and writes attachment 1; draws 2 and 3 keep to those same disjoint attachments without another barrier.
    list.setPipeline(readerWriter);
    list.draw(3, 1);
    list.setPipeline(writer);
    list.draw(3, 1);
    list.setPipeline(readerWriter);
    list.draw(3, 1);
    list.endRenderPass();
    (void)session.finish(list);
}

TEST_CASE("a pass with readInPass and no reading draw needs no colorReadBarrier", "[null]")
{
    ColorReadSession session;
    const ShaderLibrary library = session.library(1u << 0);
    const Texture target = session.target();
    const std::array<ColorTarget, 1> writeTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::All } };
    const Pipeline writer = session.graphics(library, writeTargets, "fsWrite");
    session.device.beginFrame();
    CommandList list = session.device.acquireCommandList(QueueType::Graphics, "null.colorread.noread");
    test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
    const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .readInPass = true } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize }, .label = "pass" });
    setViewportAndScissor(list);
    list.setPipeline(writer);
    list.draw(3, 1);
    list.endRenderPass();
    (void)session.finish(list);
}

TEST_CASE("a zero-count reading draw logs no ColorAttachmentRead on its pass", "[null]")
{
    ColorReadSession session;
    const ShaderLibrary library = session.library(1u << 0);
    const Texture target = session.target();
    const std::array<ColorTarget, 1> readTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None } };
    const Pipeline reader = session.graphics(library, readTargets, "fsRead");
    session.device.beginFrame();
    CommandList list = session.device.acquireCommandList(QueueType::Graphics, "null.colorread.zeroread");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    const std::array<ColorAttachment, 1> firstColors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    list.beginRenderPass(RenderPassDesc{ .colors = firstColors, .area = { 0, 0, kSize, kSize }, .label = "first" });
    list.endRenderPass();
    // Omits ColorAttachmentRead so logging the zero-count reading draw's attachment read would fail VU-rojo-sync-0024.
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
    setViewportAndScissor(list);
    list.colorReadBarrier();
    list.setPipeline(reader);
    list.draw(0, 1);
    list.draw(3, 0);
    list.endRenderPass();
    (void)session.finish(list);
}

TEST_CASE("a pass without color reads is unaffected by zero-count draws", "[null]")
{
    ColorReadSession session;
    const ShaderLibrary library = session.library(1u << 0);
    const Texture target = test::requireCreated(
        session.device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kSize, kSize, 1 }, .usage = TextureUsage::RenderTarget, .label = "null.colorread.plain" }
        ),
        "texture"
    );
    session.textures.push_back(target);
    const std::array<ColorTarget, 1> blendedTargets{ ColorTarget{
        .format = Format::RGBA8Unorm, .blend = { .enable = true }, .writeMask = ColorWriteMask::All } };
    const std::array<ColorTarget, 1> writeTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::All } };
    const Pipeline blendedWriter = session.graphics(library, blendedTargets, "fsWrite");
    const Pipeline plainWriter = session.graphics(library, writeTargets, "fsWrite");
    session.device.beginFrame();
    CommandList list = session.device.acquireCommandList(QueueType::Graphics, "null.colorread.zeroplain");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize }, .label = "first" });
    list.endRenderPass();
    // Omits ColorAttachmentRead so a zero-count blended draw marking its target read would fail VU-rojo-sync-0024.
    const std::array<TextureBarrier, 1> between{ TextureBarrier{ .texture = target,
                                                                 .srcStage = Stage::ColorAttachment,
                                                                 .srcAccess = Access::ColorAttachmentWrite,
                                                                 .dstStage = Stage::ColorAttachment,
                                                                 .dstAccess = Access::ColorAttachmentWrite,
                                                                 .oldLayout = Layout::ColorAttachment,
                                                                 .newLayout = Layout::ColorAttachment } };
    list.barrier({}, {}, between);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize }, .label = "second" });
    setViewportAndScissor(list);
    list.setPipeline(blendedWriter);
    list.draw(0, 1);
    list.draw(3, 0);
    list.setPipeline(plainWriter);
    list.draw(3, 1);
    list.endRenderPass();
    (void)session.finish(list);
}

TEST_CASE("two reading passes keeping Layout::AttachmentRead are ordered by a barrier naming ColorAttachmentRead", "[null]")
{
    ColorReadSession session;
    const ShaderLibrary library = session.library(1u << 0);
    const Texture target = session.target();
    const std::array<ColorTarget, 1> writeTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::All } };
    const std::array<ColorTarget, 1> readTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None } };
    const Pipeline writer = session.graphics(library, writeTargets, "fsWrite");
    const Pipeline reader = session.graphics(library, readTargets, "fsRead");
    session.device.beginFrame();
    CommandList list = session.device.acquireCommandList(QueueType::Graphics, "null.colorread.twopasses");
    test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
    const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .readInPass = true } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize }, .label = "first" });
    setViewportAndScissor(list);
    list.setPipeline(writer);
    list.draw(3, 1);
    list.endRenderPass();
    const std::array<GlobalBarrier, 1> between{ GlobalBarrier{ .srcStage = Stage::ColorAttachment,
                                                               .srcAccess = Access::ColorAttachmentWrite,
                                                               .dstStage = Stage::ColorAttachment,
                                                               .dstAccess = Access::ColorAttachmentRead | Access::ColorAttachmentWrite } };
    list.barrier(between);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize }, .label = "second" });
    setViewportAndScissor(list);
    list.colorReadBarrier();
    list.setPipeline(reader);
    list.draw(3, 1);
    list.endRenderPass();
    (void)session.finish(list);
}

TEST_CASE("colorReadBarrier adds one nativeRecordCalls on the Null backend", "[null]")
{
    const auto run = [](bool withBarrier) {
        ColorReadSession session;
        const Texture target = session.target();
        session.device.beginFrame();
        CommandList list = session.device.acquireCommandList(QueueType::Graphics, "null.colorread.counter");
        test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kSize, kSize }, .label = "pass" });
        if (withBarrier)
        {
            list.colorReadBarrier();
        }
        list.endRenderPass();
        return session.finish(list);
    };
    const Counters base = run(false);
    const Counters with = run(true);
    CHECK(with.nativeRecordCalls - base.nativeRecordCalls == 1);
    CHECK(with.nativeBarriers == base.nativeBarriers);
    CHECK(with.globalBarriers == base.globalBarriers);
    CHECK(with.bufferBarriers == base.bufferBarriers);
    CHECK(with.textureBarriers == base.textureBarriers);
    CHECK(with.encodersOpened == base.encodersOpened);
}

namespace {
    // A vertex, two fragment and one compute entry, with `tail` after the entry lines.
    std::vector<std::byte> colorReadLibrary(std::string_view tail)
    {
        std::vector<std::byte> blob =
            test::nullLibrary({ { "vsMain", "vertex" }, { "fsOne", "fragment" }, { "fsTwo", "fragment" }, { "csMain", "compute" } }, core::kShaderAbiVersion);
        const auto* bytes = reinterpret_cast<const std::byte*>(tail.data());
        blob.insert(blob.end(), bytes, bytes + tail.size());
        return blob;
    }

    std::vector<uint32_t> colorReadsOf(Device device, ShaderLibrary library)
    {
        std::vector<uint32_t> masks;
        for (const core::ShaderEntryRecord& entry : core::coreOf(device).pool<ShaderLibrary>().lookup(library).record->entries)
        {
            masks.push_back(entry.colorReads);
        }
        return masks;
    }
} // namespace

TEST_CASE("a Null library's colorreads lines record each fragment entry's mask and reach the pipeline record", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const std::string_view tail : { "drawid\n", "" })
    {
        const ShaderLibrary none = test::requireCreated(device.loadShaderLibrary(colorReadLibrary(tail), "null.colorreads.none"), "shader library");
        CHECK(colorReadsOf(device, none) == std::vector<uint32_t>{ 0, 0, 0, 0 });
    }
    for (const std::string_view tail : { "drawid\ncolorreads fsOne 1\n", "colorreads fsOne 1\n" })
    {
        const ShaderLibrary one = test::requireCreated(device.loadShaderLibrary(colorReadLibrary(tail), "null.colorreads.one"), "shader library");
        CHECK(colorReadsOf(device, one) == std::vector<uint32_t>{ 0, 1, 0, 0 });
    }
    const ShaderLibrary two = test::requireCreated(
        device.loadShaderLibrary(colorReadLibrary("drawid\ncolorreads fsOne 1\ncolorreads fsTwo 15\n"), "null.colorreads.two"), "shader library"
    );
    CHECK(colorReadsOf(device, two) == std::vector<uint32_t>{ 0, 1, 15, 0 });

    const std::array<ColorTarget, 1> oneTarget{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None } };
    const Pipeline pipeOne = test::requireCreated(
        device.createPipeline(GraphicsPipelineDesc{ .vertex = { two, "vsMain" }, .fragment = { two, "fsOne" }, .colors = oneTarget }), "pipeline one"
    );
    const std::array<ColorTarget, 4> fourTargets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None },
                                                  ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None },
                                                  ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None },
                                                  ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::None } };
    const Pipeline pipeTwo = test::requireCreated(
        device.createPipeline(GraphicsPipelineDesc{ .vertex = { two, "vsMain" }, .fragment = { two, "fsTwo" }, .colors = fourTargets }), "pipeline two"
    );
#ifndef NDEBUG
    CHECK(core::coreOf(device).pool<Pipeline>().lookup(pipeOne).record->colorReads == 1);
    CHECK(core::coreOf(device).pool<Pipeline>().lookup(pipeTwo).record->colorReads == 15);
#else
    (void)pipeOne;
    (void)pipeTwo;
#endif
    destroyDevice(device);
}

TEST_CASE("a Null library's colorreads lines follow every other header line", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const std::string_view tail =
        "drawid\nvertexwrites vsMain\npointsize vsMain\nfloat16 csMain\nwaves csMain:ballot\ncolorreads fsOne 1\ncolorreads fsTwo 15\n";
    const ShaderLibrary loaded = test::requireCreated(device.loadShaderLibrary(colorReadLibrary(tail), "null.colorreads.order"), "shader library");
    const std::vector<core::ShaderEntryRecord>& entries = core::coreOf(device).pool<ShaderLibrary>().lookup(loaded).record->entries;
    CHECK(entries[0].vertexWrites);
    CHECK(entries[0].writesPointSize);
    CHECK(entries[1].colorReads == 1);
    CHECK(entries[2].colorReads == 15);
    CHECK(entries[3].usesFloat16);
    CHECK(entries[3].waveClasses == core::kWaveBallot);
    destroyDevice(device);
}

TEST_CASE("a malformed colorreads line is a DriverFailure naming its line", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const std::string noEntries = std::format("rojorhi.null.shaderlibrary\nabi {}\ncolorreads fsOne 1\n", core::kShaderAbiVersion);
    const auto* noEntryBytes = reinterpret_cast<const std::byte*>(noEntries.data());
    const Result<ShaderLibrary> early = device.loadShaderLibrary({ noEntryBytes, noEntryBytes + noEntries.size() }, "null.colorreads.early");
    REQUIRE_FALSE(early.has_value());
    CHECK(early.error().category == ErrorCategory::DriverFailure);
    CHECK(early.error().message.find("line 3 is a `colorreads` line before any entry line") != std::string::npos);

    // The entry lines are lines 3 to 6, so the first tail line is line 7 and a colorreads line after `drawid` is line 8.
    const std::vector<std::pair<std::string, std::string>> cases{
        { "drawid\ncolorreads fsOne 1\ncolorreads fsOne 2\n", "line 9, the `colorreads` line, names \"fsOne\" twice" },
        { "drawid\ncolorreads otherMain 1\n", "line 8, the `colorreads` line, names \"otherMain\", which is no entry of the library" },
        { "drawid\ncolorreads vsMain 1\n", "line 8, the `colorreads` line, names the vertex entry \"vsMain\", which is no fragment entry" },
        { "drawid\ncolorreads csMain 1\n", "line 8, the `colorreads` line, names the compute entry \"csMain\", which is no fragment entry" },
        { "drawid\ncolorreads\n", "line 8, the `colorreads` line, is not `colorreads <name> <mask>`" },
        { "drawid\ncolorreads fsOne\n", "line 8, the `colorreads` line, is not `colorreads <name> <mask>`" },
        { "drawid\ncolorreads  fsOne 1\n", "line 8, the `colorreads` line, has an empty name" },
        { "drawid\ncolorreads fsOne \n", "line 8, the `colorreads` line, gives \"fsOne\" the mask \"\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne 1 2\n", "line 8, the `colorreads` line, gives \"fsOne\" the mask \"1 2\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne 1 \n", "line 8, the `colorreads` line, gives \"fsOne\" the mask \"1 \", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne 0\n", "line 8, the `colorreads` line, gives \"fsOne\" the mask \"0\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne 01\n", "line 8, the `colorreads` line, gives \"fsOne\" the mask \"01\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne 16\n", "line 8, the `colorreads` line, gives \"fsOne\" the mask \"16\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne -1\n", "line 8, the `colorreads` line, gives \"fsOne\" the mask \"-1\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne 1a\n", "line 8, the `colorreads` line, gives \"fsOne\" the mask \"1a\", which is not a canonical number from 1 to 15" },
        { "colorreads fsOne 1\ndrawid\n", "line 8 follows the `colorreads` line" },
        { "drawid\ncolorreads fsOne 1\nwaves\n", "line 9 follows the `colorreads` line" },
        { "drawid\ncolorreads fsOne 1\nfloat16\n", "line 9 follows the `colorreads` line" },
        { "drawid\ncolorreads fsOne 1\nvertexwrites\n", "line 9 follows the `colorreads` line" },
        { "drawid\ncolorreads fsOne 1\npointsize\n", "line 9 follows the `colorreads` line" },
        { "drawid\ncolorreads fsOne 1\nentry lateMain vertex\n", "line 9 follows the `colorreads` line" },
        { "drawid\ncolorreads fsOne 1", "line 8, the `colorreads` line, ends without a line feed" },
    };
    for (const auto& [tail, message] : cases)
    {
        INFO(tail);
        const Result<ShaderLibrary> loaded = device.loadShaderLibrary(colorReadLibrary(tail), "null.colorreads.malformed");
        REQUIRE_FALSE(loaded.has_value());
        CHECK(loaded.error().category == ErrorCategory::DriverFailure);
        CHECK(loaded.error().message.find(message) != std::string::npos);
    }
    destroyDevice(device);
}
