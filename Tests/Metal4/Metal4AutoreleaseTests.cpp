//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4AutoreleaseTests.cpp
/// @brief Tests that the Metal 4 entries which hand a label to the driver leave nothing in the caller's autorelease pool.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Metal4Device.h"
#include "Metal4Recording.h"
#include "Support/Backend.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <dlfcn.h>
#include <span>

using namespace rojoRHI;

namespace {
    // A pool pushed and popped first marks where the next boundary lands when nothing sits in between, so the probe
    // boundary pushed after `body` lands there too unless `body` autoreleased an object.
    template<typename Body> bool autoreleasesInto(Body&& body)
    {
        // The runtime's own entries, since the pool tokens are what show where an object lands.
        using Push = void* (*)();
        using Pop = void (*)(void*);
        const auto poolPush = reinterpret_cast<Push>(dlsym(RTLD_DEFAULT, "objc_autoreleasePoolPush"));
        const auto poolPop = reinterpret_cast<Pop>(dlsym(RTLD_DEFAULT, "objc_autoreleasePoolPop"));
        REQUIRE(poolPush != nullptr);
        REQUIRE(poolPop != nullptr);
        // The outer pool pops on every way out, a throw from `body` included.
        struct PopOnExit
        {
            Pop pop;
            void* token;
            ~PopOnExit()
            {
                pop(token);
            }
        };
        const PopOnExit guard{ poolPop, poolPush() };
        void* const empty = poolPush();
        poolPop(empty);
        body();
        void* const probe = poolPush();
        return probe != empty;
    }

    void checkLabelsLeaveNothing(const char* label)
    {
        // Debug markers are on: without them the scope, pass and encoder calls after the command buffer's own label send no
        // label or group to the driver, and the scope inside the pass opens no encoder.
        Device device = test::requireCreated(createDevice({ .debugMarkers = true, .pipelineCacheData = false }), "device");
        const Buffer a = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.a" }), "buffer");
        const Buffer b = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.b" }), "buffer");
        const Texture target = test::requireCreated(
            device.createTexture(
                TextureDesc{ .type = TextureType::Tex2D,
                             .format = Format::RGBA8Unorm,
                             .extent = { 16, 16, 1 },
                             .usage = TextureUsage::RenderTarget,
                             .label = "test.target" }
            ),
            "texture"
        );
        const std::array colors{ ColorAttachment{ .texture = target } };
        device.beginFrame();
        CommandList list;
        CHECK_FALSE(autoreleasesInto([&] { list = device.acquireCommandList(QueueType::Graphics, label); }));
        test::moveNewTexture(list, target, Layout::ColorAttachment);
        CHECK_FALSE(autoreleasesInto([&] { list.beginScope(label); }));
        CHECK_FALSE(autoreleasesInto([&] { list.copyBuffer(a, 0, b, 0, 256); }));
        CHECK_FALSE(autoreleasesInto([&] { list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, 16, 16 }, .label = label }); }));
        // A scope inside the pass opens the render encoder, labelled after the pass, and pushes its group on it.
        CHECK_FALSE(autoreleasesInto([&] { list.beginScope(label); }));
        CHECK(CommandListImpl::of(list).encoders.kind() == metal4::EncoderKind::Render);
        CHECK_FALSE(autoreleasesInto([&] { list.endScope(); }));
        CHECK(CommandListImpl::of(list).encoders.kind() == metal4::EncoderKind::Render);
        CHECK_FALSE(autoreleasesInto([&] { list.endRenderPass(); }));
        CHECK_FALSE(autoreleasesInto([&] { list.endScope(); }));
        CHECK_FALSE(autoreleasesInto([&] { list.end(); }));
        const std::array<CommandList, 1> lists{ list };
        device.queue(QueueType::Graphics).submit(lists);
        device.endFrame();
        destroyDevice(device);
    }
} // namespace

TEST_CASE("a short label reaches the driver inside a pool of the call's own", "[metal4]")
{
    // A short label is a tagged-pointer string, and the driver reads its text through an autoreleased container.
    checkLabelsLeaveNothing("l");
}

TEST_CASE("a non-ASCII label reaches the driver inside a pool of the call's own", "[metal4]")
{
    checkLabelsLeaveNothing("p\xC3\xA4sse");
}

TEST_CASE("a long label reaches the driver inside a pool of the call's own", "[metal4]")
{
    checkLabelsLeaveNothing("test.a.label.much.longer.than.any.tagged.pointer.string.can.hold");
}

TEST_CASE("ending a command list leaves nothing in the caller's pool", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Heap heap = test::requireCreated(device.createHeap(HeapDesc{ .size = 64 * 65536, .memory = Memory::Gpu, .label = "test.heap" }), "heap");
    const Buffer sparse = test::requireCreated(
        device.createBuffer(BufferDesc{ .size = 4 * 65536, .memory = Memory::Gpu, .usage = BufferUsage::Sparse, .label = "test.sparse" }), "sparse buffer"
    );
    const Buffer source = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.source" }), "buffer");
    device.beginFrame();
    for (const int count : { 1, 10, 100 })
    {
        int leaks = 0;
        for (int i = 0; i < count; ++i)
        {
            // A new mapping puts a first use in front of the copy, which the list orders with a compute encoder.
            device.queue(QueueType::Graphics).mapTiles(std::array{ TileMapping{ .buffer = sparse, .bufferSize = 65536, .heap = heap } });
            CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
            list.barrier(std::array{ GlobalBarrier{ Stage::Copy, Access::CopyWrite, Stage::Copy, Access::CopyWrite } });
            list.copyBuffer(source, 0, sparse, 0, 256);
            leaks += autoreleasesInto([&] { list.end(); }) ? 1 : 0;
            const std::array<CommandList, 1> lists{ list };
            device.queue(QueueType::Graphics).submit(lists);
        }
        WARN("ends " << count << " leaks " << leaks);
        CHECK(leaks == 0);
    }
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("flushing a queued later counted draw leaves nothing in the caller's pool", "[metal4]")
{
    // Debug markers are on: without them a scope inside a pass sends nothing, and ending it would not flush the draw.
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    const std::array colorTargets{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Pipeline pipeline = test::requireCreated(
        device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = colorTargets, .label = "test.pipe" }
        ),
        "pipeline"
    );
    const Texture target = test::requireCreated(
        device.createTexture(
            TextureDesc{
                .type = TextureType::Tex2D, .format = Format::RGBA8Unorm, .extent = { 16, 16, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
        ),
        "texture"
    );
    const std::array<DrawIndirectArgs, 2> drawArgs{ DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 },
                                                    DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 } };
    const Buffer args = test::requireCreated(
        device.createBuffer(
            BufferDesc{ .size = sizeof(drawArgs), .usage = BufferUsage::IndirectArgs, .label = "test.args" }, std::as_bytes(std::span(drawArgs))
        ),
        "buffer"
    );
    const uint32_t two = 2;
    const Buffer count = test::requireCreated(
        device.createBuffer(BufferDesc{ .size = sizeof(two), .usage = BufferUsage::IndirectArgs, .label = "test.count" }, std::as_bytes(std::span(&two, 1))),
        "buffer"
    );
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.flush");
    test::moveNewTexture(list, target, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, 16, 16 }, .label = "test.pass" });
    list.setPipeline(pipeline);
    list.setViewport(Viewport{ .width = 16.0f, .height = 16.0f });
    list.setScissor(Rect2D{ 0, 0, 16, 16 });
    list.draw(3);
    list.beginScope("test.inPass");
    list.drawIndirect(device.address(args), 2, device.address(count));
    REQUIRE(CommandListImpl::of(list).encoders.directRenderEncoder() == nullptr);
    CHECK_FALSE(autoreleasesInto([&] { list.endScope(); }));
    CHECK(CommandListImpl::of(list).encoders.directRenderEncoder() != nullptr);
    list.drawIndirect(device.address(args), 2, device.address(count));
    REQUIRE(CommandListImpl::of(list).encoders.directRenderEncoder() == nullptr);
    CHECK_FALSE(autoreleasesInto([&] { list.endRenderPass(); }));
    list.end();
    const std::array<CommandList, 1> lists{ list };
    device.queue(QueueType::Graphics).submit(lists);
    device.endFrame();
    destroyDevice(device);
}
