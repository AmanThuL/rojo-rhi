//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4CommandPoolTests.cpp
/// @brief Pins when the Metal 4 backend opens an autorelease pool around a native command: only under the validation layer.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Metal4Device.h"
#include "Metal4Recording.h"
#include "Support/Backend.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kCommands = 64;

    constexpr uint32_t kEdge = 64;

    enum class Counting
    {
        AllPools,
        CommandPools,
    };

    // Moves a new target out of Undefined in a frame of its own, outside every count.
    void moveToAttachment(Device device, Texture target)
    {
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.move");
        test::moveNewTexture(list, target, Layout::ColorAttachment);
        list.end();
        device.queue(QueueType::Graphics).submit(std::array{ list });
        device.endFrame();
    }

    // A target with a layer for each pass of the larger measurement, so no two passes of a list write the same layer and
    // none owes a barrier.
    Texture passTargets(Device device)
    {
        const Texture target = test::requireCreated(
            device.createTexture(
                TextureDesc{ .type = TextureType::Tex2DArray,
                             .format = Format::RGBA8Unorm,
                             .extent = { kEdge, kEdge, 1 },
                             .layers = 2 * kCommands,
                             .usage = TextureUsage::RenderTarget,
                             .label = "test.target" }
            ),
            "texture"
        );
        moveToAttachment(device, target);
        return target;
    }

    template<typename Record> uint64_t poolsOpenedBy(Device device, Record record, uint32_t count, Counting counting)
    {
        const uint64_t& counter = counting == Counting::AllPools ? metal4::poolsOpened() : metal4::commandPoolsOpened();
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        const uint64_t before = counter;
        record(list, count);
        const uint64_t opened = counter - before;
        list.end();
        const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
        const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
        device.queue(QueueType::Graphics).submit(std::array{ list }, {}, signal);
        CHECK(device.wait({ fence, 1 }, UINT64_MAX));
        device.endFrame();
        return opened;
    }

    // Under the validation layer each of `kCommands` more commands opens `perCommand` pools, and none without it. The
    // list's encoder opens pools of its own, which both sizes share, so only their difference counts.
    template<typename Record> void checkPoolsPerCommand(Device device, Record record, uint64_t perCommand, Counting counting = Counting::AllPools)
    {
        const uint64_t small = poolsOpenedBy(device, record, kCommands, counting);
        const uint64_t large = poolsOpenedBy(device, record, 2 * kCommands, counting);
        const uint64_t expected = DeviceImpl::of(device).commandPools ? perCommand * kCommands : 0;
        CHECK(large - small == expected);
    }
} // namespace

TEST_CASE("a dispatch opens a command pool only under the validation layer", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const std::vector<std::byte> blob = test::standardLibrary();
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "test.library"), "shader library");
    const Pipeline pipeline =
        test::requireCreated(device.createPipeline(ComputePipelineDesc{ .compute = { library, "csMain" }, .label = "test.compute" }), "pipeline");
    checkPoolsPerCommand(
        device,
        [&](CommandList list, uint32_t count) {
            list.setPipeline(pipeline);
            for (uint32_t i = 0; i < count; ++i)
            {
                list.dispatch(1, 1, 1);
            }
        },
        1
    );
    destroyDevice(device);
}

TEST_CASE("a buffer copy and a fill open a command pool only under the validation layer", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const Buffer source = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.source" }), "buffer");
    const Buffer target =
        test::requireCreated(device.createBuffer({ .size = 128 * kCommands, .usage = BufferUsage::ShaderWrite, .label = "test.target" }), "buffer");
    // Each command writes 64 bytes of its own, so no two commands of a list overlap.
    checkPoolsPerCommand(
        device,
        [&](CommandList list, uint32_t count) {
            for (uint32_t i = 0; i < count; ++i)
            {
                list.copyBuffer(source, 0, target, uint64_t{ 64 } * i, 64);
            }
        },
        1
    );
    checkPoolsPerCommand(
        device,
        [&](CommandList list, uint32_t count) {
            for (uint32_t i = 0; i < count; ++i)
            {
                list.fillBuffer(target, uint64_t{ 64 } * i, 64, 0xABu * 0x01010101u);
            }
        },
        1
    );
    // A fill whose pattern is not one byte dispatches the fill kernel, one dispatch per call for this size.
    checkPoolsPerCommand(
        device,
        [&](CommandList list, uint32_t count) {
            for (uint32_t i = 0; i < count; ++i)
            {
                list.fillBuffer(target, uint64_t{ 64 } * i, 64, 0x01020304u);
            }
        },
        1
    );
    destroyDevice(device);
}

TEST_CASE("a draw opens a command pool only under the validation layer", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const std::vector<std::byte> blob = test::standardLibrary();
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "test.library"), "shader library");
    const std::array colors{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Pipeline pipeline = test::requireCreated(
        device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = colors, .label = "test.pipeline" }
        ),
        "pipeline"
    );
    const Texture target = test::requireCreated(
        device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
        ),
        "texture"
    );
    moveToAttachment(device, target);
    const std::array<uint16_t, 3> values{ 0, 1, 2 };
    const Buffer indices = test::requireCreated(
        device.createBuffer(BufferDesc{ .size = sizeof(values), .usage = BufferUsage::Index, .label = "test.indices" }, std::as_bytes(std::span(values))),
        "buffer"
    );
    checkPoolsPerCommand(
        device,
        [&](CommandList list, uint32_t count) {
            const std::array attachments{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
            list.beginRenderPass(RenderPassDesc{ .colors = attachments, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
            list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
            list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
            list.setPipeline(pipeline);
            for (uint32_t i = 0; i < count; ++i)
            {
                list.draw(3, 1, 0, 0);
                list.drawIndexed(indices, IndexType::UInt16, 3, 1, 0, 0, 0);
            }
            list.endRenderPass();
        },
        2
    );
    destroyDevice(device);
}

TEST_CASE("the detected flag matches the layer the process runs under", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    // The test, not the library, reads the environment: the layer is on exactly when MTL_DEBUG_LAYER is set to 1. A bare
    // driver device is the only one whose commands open no pool.
    const char* layer = std::getenv("MTL_DEBUG_LAYER");
    const bool layerOn = layer != nullptr && std::strcmp(layer, "1") == 0;
    CHECK(DeviceImpl::of(device).commandPools == layerOn);
    destroyDevice(device);
}

TEST_CASE("a scope between encoders and a render pass open their command pools only under the validation layer", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    // A scope writes a timestamp on the command buffer at its begin and at its end, between encoders.
    checkPoolsPerCommand(
        device,
        [&](CommandList list, uint32_t count) {
            for (uint32_t i = 0; i < count; ++i)
            {
                list.beginScope("test.scope");
                list.endScope();
            }
        },
        2,
        Counting::CommandPools
    );
    const Texture target = passTargets(device);
    // A pass writes its two timestamps on its render encoder, which opens no pool, and ends that encoder once.
    checkPoolsPerCommand(
        device,
        [&](CommandList list, uint32_t count) {
            for (uint32_t i = 0; i < count; ++i)
            {
                const std::array attachments{ ColorAttachment{ .texture = target, .layer = i, .load = LoadOp::Clear } };
                list.beginRenderPass(RenderPassDesc{ .colors = attachments, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
                list.endRenderPass();
            }
        },
        1,
        Counting::CommandPools
    );
    destroyDevice(device);
}

TEST_CASE("a render pass opens one pool for its debug group and one around its descriptor and encoder factory", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const Texture target = passTargets(device);
    const auto passes = [&](CommandList list, uint32_t count) {
        for (uint32_t i = 0; i < count; ++i)
        {
            const std::array attachments{ ColorAttachment{ .texture = target, .layer = i, .load = LoadOp::Clear } };
            list.beginRenderPass(RenderPassDesc{ .colors = attachments, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
            list.endRenderPass();
        }
    };
    const uint64_t small = poolsOpenedBy(device, passes, kCommands, Counting::AllPools);
    const uint64_t large = poolsOpenedBy(device, passes, 2 * kCommands, Counting::AllPools);
    // Under the validation layer the end of each pass's encoder opens a command pool too.
    const uint64_t perPass = 2 + (DeviceImpl::of(device).commandPools ? 1 : 0);
    CHECK(large - small == perPass * kCommands);
    destroyDevice(device);
}

TEST_CASE("counted draws open their kernel and replay command pools only under the validation layer", "[metal4]")
{
    constexpr uint32_t kRecords = 8;
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const std::vector<std::byte> blob = test::standardLibrary();
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "test.library"), "shader library");
    const std::array colors{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Pipeline pipeline = test::requireCreated(
        device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = colors, .label = "test.pipeline" }
        ),
        "pipeline"
    );
    const Texture target = test::requireCreated(
        device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
        ),
        "texture"
    );
    moveToAttachment(device, target);
    std::vector<DrawIndirectArgs> draws;
    for (uint32_t i = 0; i < kRecords; ++i)
    {
        draws.push_back(DrawIndirectArgs{ .drawId = i, .vertexCount = 3, .instanceCount = 1 });
    }
    const Buffer records = test::requireCreated(
        device.createBuffer(
            BufferDesc{ .size = sizeof(DrawIndirectArgs) * kRecords, .usage = BufferUsage::IndirectArgs, .label = "test.records" },
            std::as_bytes(std::span(draws))
        ),
        "buffer"
    );
    const std::array<uint32_t, 1> many{ kRecords };
    const Buffer counts = test::requireCreated(
        device.createBuffer(BufferDesc{ .size = sizeof(many), .usage = BufferUsage::IndirectArgs, .label = "test.counts" }, std::as_bytes(std::span(many))),
        "buffer"
    );
    // Inside one pass, each counted draw runs a kernel dispatch in the batch form and replays the commands it wrote with
    // executeCommandsInBuffer: two command pools.
    checkPoolsPerCommand(
        device,
        [&](CommandList list, uint32_t count) {
            const std::array attachments{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
            list.beginRenderPass(RenderPassDesc{ .colors = attachments, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
            list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
            list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
            list.setPipeline(pipeline);
            for (uint32_t i = 0; i < count; ++i)
            {
                list.drawIndirect(device.address(records), kRecords, device.address(counts));
            }
            list.endRenderPass();
        },
        2,
        Counting::CommandPools
    );
    destroyDevice(device);
}

TEST_CASE("mesh draws open a command pool only under the validation layer", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    if (!device.capabilities().meshTasksIndirect)
    {
        destroyDevice(device);
        SKIP("the device has no mesh shaders");
    }
    const std::vector<std::byte> blob = test::standardLibrary();
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "test.library"), "shader library");
    const std::array colors{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Pipeline pipeline = test::requireCreated(
        device.createPipeline(GraphicsPipelineDesc{ .mesh = { library, "msMain" }, .fragment = { library, "fsMain" }, .colors = colors, .label = "test.mesh" }),
        "pipeline"
    );
    const Texture target = test::requireCreated(
        device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
        ),
        "texture"
    );
    moveToAttachment(device, target);
    const std::array<DrawMeshTasksIndirectArgs, 1> args{ DrawMeshTasksIndirectArgs{ .drawId = 0, .x = 1, .y = 1, .z = 1 } };
    const Buffer records = test::requireCreated(
        device.createBuffer(BufferDesc{ .size = sizeof(args), .usage = BufferUsage::IndirectArgs, .label = "test.records" }, std::as_bytes(std::span(args))),
        "buffer"
    );
    const auto inPass = [&](auto draw) {
        return [&, draw](CommandList list, uint32_t count) {
            const std::array attachments{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
            list.beginRenderPass(RenderPassDesc{ .colors = attachments, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
            list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
            list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
            list.setPipeline(pipeline);
            for (uint32_t i = 0; i < count; ++i)
            {
                draw(list);
            }
            list.endRenderPass();
        };
    };
    // A direct mesh draw and a lone indirect record each send one native draw.
    checkPoolsPerCommand(device, inPass([](CommandList list) { list.drawMeshTasks(1, 1, 1); }), 1, Counting::CommandPools);
    checkPoolsPerCommand(device, inPass([&](CommandList list) { list.drawMeshTasksIndirect(device.address(records), 1); }), 1, Counting::CommandPools);
    destroyDevice(device);
}

TEST_CASE("a list empties its pass descriptor's attachments without an autorelease pool", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const Texture target = test::requireCreated(
        device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
        ),
        "texture"
    );
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    test::moveNewTexture(list, target, Layout::ColorAttachment);
    const std::array attachments{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    list.beginRenderPass(RenderPassDesc{ .colors = attachments, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
    list.endRenderPass();
    metal4::DrawState& draw = CommandListImpl::of(list).draw;
    REQUIRE(draw.descriptorColors == 1);
    // What end calls to let go of the pass's textures, alone: it sets them through the attachment descriptors it keeps.
    const uint64_t before = metal4::poolsOpened();
    draw.forgetTextures();
    CHECK(metal4::poolsOpened() == before);
    CHECK(draw.descriptorColors == 0);
    {
        const metal4::AutoreleasePool pool;
        CHECK(draw.descriptor->colorAttachments()->object(0)->texture() == nullptr);
        CHECK(draw.descriptor->depthAttachment()->texture() == nullptr);
    }
    list.end();
    device.queue(QueueType::Graphics).submit(std::array{ list });
    device.endFrame();
    destroyDevice(device);
}
