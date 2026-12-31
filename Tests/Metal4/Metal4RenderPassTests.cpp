//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4RenderPassTests.cpp
/// @brief Tests how Metal 4 records render passes: the lazily opened render encoder, its descriptor, store actions and debug groups.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/Recording.h"
#include "Metal4Device.h"
#include "Metal4Recording.h"
#include "Support/Backend.h"
#include "Support/GpuKit.h"
#include "Support/Metal4/Metal4Timing.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <Foundation/Foundation.hpp>
#include <Metal/Metal.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

using namespace rojoRHI;

namespace {
    const metal4::Encoders& encodersOf(CommandList list)
    {
        return CommandListImpl::of(list).encoders;
    }

    const metal4::ListState& stateOf(CommandList list)
    {
        return CommandListImpl::of(list).state;
    }

    const metal4::DrawState& drawOf(CommandList list)
    {
        return CommandListImpl::of(list).draw;
    }

    // Fails the case when a scope the list recorded holds no timestamp pair, since the pinned counts include both
    // timestamp writes.
    const core::RecordCounts& countsOf(CommandList list)
    {
        return test::timedCounts(list);
    }

    // The Metal getters these helpers call may autorelease, so each reads inside a pool.
    std::string textOf(NS::String* string)
    {
        const metal4::AutoreleasePool pool;
        return metal4::toStdString(string);
    }

    std::string renderLabel(CommandList list)
    {
        MTL4::RenderCommandEncoder* encoder = encodersOf(list).renderEncoder();
        REQUIRE(encoder != nullptr);
        const metal4::AutoreleasePool pool;
        return metal4::toStdString(encoder->label());
    }

    // The descriptor keeps the attachment alive past the pool.
    const MTL::RenderPassColorAttachmentDescriptor* colorOf(CommandList list, NS::UInteger index)
    {
        const metal4::AutoreleasePool pool;
        return drawOf(list).descriptor->colorAttachments()->object(index);
    }

    const MTL::RenderPassDepthAttachmentDescriptor* depthOf(CommandList list)
    {
        const metal4::AutoreleasePool pool;
        return drawOf(list).descriptor->depthAttachment();
    }

    const MTL::RenderPassStencilAttachmentDescriptor* stencilOf(CommandList list)
    {
        const metal4::AutoreleasePool pool;
        return drawOf(list).descriptor->stencilAttachment();
    }

    bool holdsTexture(const MTL::RenderPassAttachmentDescriptor* attachment)
    {
        const metal4::AutoreleasePool pool;
        return attachment->texture() != nullptr;
    }

    const MTL::Texture* textureOf(const MTL::RenderPassAttachmentDescriptor* attachment)
    {
        const metal4::AutoreleasePool pool;
        return attachment->texture();
    }

    const MTL::Texture* resolveOf(CommandList list, NS::UInteger index)
    {
        const metal4::AutoreleasePool pool;
        return drawOf(list).descriptor->colorAttachments()->object(index)->resolveTexture();
    }

    bool holdsResolve(const MTL::RenderPassAttachmentDescriptor* attachment)
    {
        const metal4::AutoreleasePool pool;
        return attachment->resolveTexture() != nullptr;
    }

    Texture makeTexture(Device device, Format format, TextureUsage usage = TextureUsage::RenderTarget, uint32_t samples = 1)
    {
        return test::requireCreated(
            device.createTexture(
                TextureDesc{ .type = TextureType::Tex2D, .format = format, .extent = { 16, 16, 1 }, .samples = samples, .usage = usage, .label = "test.target" }
            ),
            "texture"
        );
    }

    // A new texture is Undefined, so a pass's attachment moves out of it first; the move makes no native call.
    Texture makeAttachment(Device device, CommandList list, Format format, TextureUsage usage = TextureUsage::RenderTarget, uint32_t samples = 1)
    {
        const Texture texture = makeTexture(device, format, usage, samples);
        test::moveNewTexture(list, texture, usage == TextureUsage::DepthStencil ? Layout::DepthStencilWrite : Layout::ColorAttachment);
        return texture;
    }

    // Orders a pass after the earlier passes' writes to the attachments it shares with them.
    void orderPasses(CommandList list)
    {
        constexpr Stage kStages = Stage::ColorAttachment | Stage::DepthStencil | Stage::Resolve;
        constexpr Access kWrites = Access::ColorAttachmentWrite | Access::DepthStencilWrite | Access::Resolve;
        constexpr Access kReads = Access::ColorAttachmentRead | Access::DepthStencilRead;
        list.barrier(std::array{ GlobalBarrier{ .srcStage = kStages, .srcAccess = kWrites, .dstStage = kStages, .dstAccess = kReads | kWrites } });
    }

    RenderPassDesc passOf(std::span<const ColorAttachment> colors, const DepthAttachment& depth = {}, std::string_view label = {})
    {
        return RenderPassDesc{ .colors = colors, .depth = depth, .area = { 0, 0, 16, 16 }, .label = label };
    }

    void finish(Device device, CommandList list)
    {
        list.end();
        const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
        const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
        device.queue(QueueType::Graphics).submit(std::array{ list }, {}, signal);
        CHECK(device.wait({ fence, 1 }, UINT64_MAX));
        device.endFrame();
    }

    uint64_t endPassCalls(CommandList list)
    {
        const uint64_t before = countsOf(list).nativeRecordCalls;
        list.endRenderPass();
        return countsOf(list).nativeRecordCalls - before;
    }
} // namespace

TEST_CASE("beginRenderPass closes the compute encoder, pushes the pass's debug group and opens no encoder", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const Buffer a = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.a" }), "buffer");
    const Buffer b = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.b" }), "buffer");
    const Texture target = makeTexture(device, Format::RGBA8Unorm);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    test::moveNewTexture(list, target, Layout::ColorAttachment);
    const uint64_t label = test::encoderLabel(list);
    list.copyBuffer(a, 0, b, 0, 256);
    REQUIRE(encodersOf(list).kind() == metal4::EncoderKind::Compute);
    const core::RecordCounts& counts = countsOf(list);
    REQUIRE(counts.nativeRecordCalls == 2 + 2 + label + 1);
    const std::array colors{ ColorAttachment{ .texture = target } };
    list.beginRenderPass(passOf(colors, {}, "test.pass"));
    // The compute encoder ends (1), and the pass's group (1) goes on the command buffer; its begin timestamp waits for the
    // pass's first encoder.
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.nativeRecordCalls == 5 + label + 2);
    CHECK(counts2.encodersOpened == 1);
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::None);
    REQUIRE(stateOf(list).scopeLabels.size() == 1);
    CHECK(textOf(stateOf(list).scopeLabels.back()) == "test.pass");
    CHECK(drawOf(list).passOpen);
    REQUIRE(drawOf(list).colors.size() == 1);
    CHECK(drawOf(list).colors[0].texture == core::coreOf(list).device->pool<Texture>().native(target));
    list.endRenderPass();
    finish(device, list);
    destroyDevice(device);
}

TEST_CASE("a pass with no command opens its render encoder at endRenderPass", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const Texture target = makeTexture(device, Format::RGBA8Unorm);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    test::moveNewTexture(list, target, Layout::ColorAttachment);
    const uint64_t label = test::encoderLabel(list);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    list.beginRenderPass(passOf(colors));
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.nativeRecordCalls == 2 + 1);
    CHECK(counts.encodersOpened == 0);
    // The factory and the label, the begin and end timestamps on the encoder, and the pass's group popped on the command
    // buffer; the encoder draws nothing, so it binds no table, and stays open, running no further command, until the next
    // encoder or `end`.
    list.endRenderPass();
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.nativeRecordCalls == 3 + 4 + label);
    CHECK(counts2.encodersOpened == 1);
    CHECK(counts2.nativeBarriers == 0);
    CHECK(encodersOf(list).lingering());
    CHECK(encodersOf(list).renderEncoder() == nullptr);
    CHECK(stateOf(list).scopeLabels.empty());
    CHECK_FALSE(drawOf(list).passOpen);
    // The list ends right after the pass.
    finish(device, list);
    destroyDevice(device);
}

TEST_CASE("a pass sets every attachment's store action in the descriptor and sends none at the end", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .debugMarkers = true, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    // An empty pass's encoder records its factory, label when encoders carry one and the pass's two timestamps, then the
    // pass's group pops; it binds no table, since it draws nothing, and ends at the next beginRenderPass.
    const uint64_t base = 4 + test::encoderLabel(list);
    const MTL::RenderPassColorAttachmentDescriptor* color = nullptr;
    SECTION("color attachments")
    {
        const std::array stored{ ColorAttachment{ .texture = makeAttachment(device, list, Format::RGBA8Unorm), .load = LoadOp::Clear } };
        list.beginRenderPass(passOf(stored));
        const uint64_t ended = endPassCalls(list);
        CHECK(ended == base);
        color = colorOf(list, 0);
        CHECK(color->storeAction() == MTL::StoreActionStore);
        const std::array discarded{ ColorAttachment{ .texture = makeAttachment(device, list, Format::RGBA8Unorm), .store = StoreOp::DontCare } };
        list.beginRenderPass(passOf(discarded));
        const uint64_t ended2 = endPassCalls(list);
        CHECK(ended2 == base);
        CHECK(color->storeAction() == MTL::StoreActionDontCare);
        const std::array resolveOnly{ ColorAttachment{ .texture = makeAttachment(device, list, Format::RGBA8Unorm, TextureUsage::RenderTarget, 4),
                                                       .load = LoadOp::Clear,
                                                       .store = StoreOp::DontCare,
                                                       .resolve = makeAttachment(device, list, Format::RGBA8Unorm) } };
        list.beginRenderPass(passOf(resolveOnly));
        CHECK(endPassCalls(list) == base);
        CHECK(color->storeAction() == MTL::StoreActionMultisampleResolve);
        CHECK(holdsResolve(color));
        const std::array storeAndResolve{ ColorAttachment{ .texture = makeAttachment(device, list, Format::RGBA8Unorm, TextureUsage::RenderTarget, 4),
                                                           .load = LoadOp::Clear,
                                                           .store = StoreOp::Store,
                                                           .resolve = makeAttachment(device, list, Format::RGBA8Unorm) } };
        list.beginRenderPass(passOf(storeAndResolve));
        CHECK(endPassCalls(list) == base);
        CHECK(color->storeAction() == MTL::StoreActionStoreAndMultisampleResolve);
        CHECK(holdsResolve(color));
        // Eight attachments, two of which discard.
        std::array<ColorAttachment, 8> eight{};
        for (size_t i = 0; i < eight.size(); ++i)
        {
            eight[i] = ColorAttachment{ .texture = makeAttachment(device, list, Format::R8Unorm), .store = i % 4 == 1 ? StoreOp::DontCare : StoreOp::Store };
        }
        list.beginRenderPass(passOf(eight));
        CHECK(endPassCalls(list) == base);
    }
    SECTION("depth and stencil attachments")
    {
        list.beginRenderPass(
            passOf({}, DepthAttachment{ .texture = makeAttachment(device, list, Format::D32Float, TextureUsage::DepthStencil), .load = LoadOp::Clear })
        );
        CHECK(endPassCalls(list) == base);
        CHECK(depthOf(list)->storeAction() == MTL::StoreActionStore);
        list.beginRenderPass(
            passOf({}, DepthAttachment{ .texture = makeAttachment(device, list, Format::D32Float, TextureUsage::DepthStencil), .store = StoreOp::DontCare })
        );
        CHECK(endPassCalls(list) == base);
        CHECK(depthOf(list)->storeAction() == MTL::StoreActionDontCare);
        // A format without stencil ignores the stencil fields, whose defaults discard.
        CHECK_FALSE(holdsTexture(stencilOf(list)));
        // The stencil operations default to DontCare.
        list.beginRenderPass(
            passOf({}, DepthAttachment{ .texture = makeAttachment(device, list, Format::D32FloatS8, TextureUsage::DepthStencil), .load = LoadOp::Clear })
        );
        CHECK(endPassCalls(list) == base);
        CHECK(depthOf(list)->storeAction() == MTL::StoreActionStore);
        CHECK(stencilOf(list)->storeAction() == MTL::StoreActionDontCare);
        // Depth discarded and stencil stored.
        list.beginRenderPass(passOf(
            {},
            DepthAttachment{ .texture = makeAttachment(device, list, Format::D32FloatS8, TextureUsage::DepthStencil),
                             .load = LoadOp::Clear,
                             .store = StoreOp::DontCare,
                             .stencilLoad = LoadOp::Clear,
                             .stencilStore = StoreOp::Store }
        ));
        CHECK(endPassCalls(list) == base);
        CHECK(depthOf(list)->storeAction() == MTL::StoreActionDontCare);
        CHECK(stencilOf(list)->storeAction() == MTL::StoreActionStore);
        list.beginRenderPass(passOf(
            {},
            DepthAttachment{ .texture = makeAttachment(device, list, Format::D32FloatS8, TextureUsage::DepthStencil),
                             .store = StoreOp::DontCare,
                             .stencilStore = StoreOp::DontCare }
        ));
        CHECK(endPassCalls(list) == base);
    }
    finish(device, list);
    destroyDevice(device);
}

TEST_CASE("the render encoder is labelled after the pass across nested scopes and a later counted draw", "[metal4]")
{
    // Debug markers are on: without them no encoder carries a label.
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    const std::array colorTargets{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Pipeline pipeline = test::requireCreated(
        device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = colorTargets, .label = "test.pipeline" }
        ),
        "pipeline"
    );
    const std::array<DrawIndirectArgs, 1> drawArgs{ DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 } };
    const Buffer args = test::requireCreated(
        device.createBuffer(
            BufferDesc{ .size = sizeof(drawArgs), .usage = BufferUsage::IndirectArgs, .label = "test.args" }, std::as_bytes(std::span(drawArgs))
        ),
        "buffer"
    );
    const uint32_t one = 1;
    const Buffer count = test::requireCreated(
        device.createBuffer(BufferDesc{ .size = sizeof(one), .usage = BufferUsage::IndirectArgs, .label = "test.count" }, std::as_bytes(std::span(&one, 1))),
        "buffer"
    );
    const Texture target = makeTexture(device, Format::RGBA8Unorm);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    test::moveNewTexture(list, target, Layout::ColorAttachment);
    REQUIRE(test::encoderLabel(list) == 1);
    const std::array colors{ ColorAttachment{ .texture = target } };
    list.beginScope("test.outer");
    list.beginRenderPass(passOf(colors, {}, "test.pass"));
    list.setPipeline(pipeline);
    list.setViewport(Viewport{ .width = 16.0f, .height = 16.0f });
    list.setScissor(Rect2D{ 0, 0, 16, 16 });
    // The scope opens the encoder before its own group goes on it.
    list.beginScope("test.a");
    CHECK(renderLabel(list) == "test.pass");
    list.drawIndirect(device.address(args), 1, device.address(count));
    list.beginScope("test.b");
    CHECK(renderLabel(list) == "test.pass");
    CHECK(countsOf(list).encodersOpened == 1);
    list.endScope();
    list.endScope();
    list.endRenderPass();
    // An unnamed pass takes the default label.
    orderPasses(list);
    list.beginRenderPass(passOf(colors));
    list.beginScope({});
    CHECK(renderLabel(list) == "rojorhi.pass.unnamed");
    list.endScope();
    list.endRenderPass();
    list.endScope();
    finish(device, list);
    destroyDevice(device);
}

TEST_CASE("a scope inside a pass opens the render encoder and its debug group goes on the encoder", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const Texture target = makeTexture(device, Format::RGBA8Unorm);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    test::moveNewTexture(list, target, Layout::ColorAttachment);
    const uint64_t label = test::encoderLabel(list);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    list.beginRenderPass(passOf(colors, {}, "test.pass"));
    const core::RecordCounts& counts = countsOf(list);
    REQUIRE(counts.nativeRecordCalls == 3);
    // The factory and the label, the pass's begin timestamp, then the group pushed on the encoder; the scope writes no
    // timestamp, and nothing draws, so no table.
    list.beginScope("test.inner");
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.nativeRecordCalls == 3 + 3 + label);
    CHECK(counts2.encodersOpened == 1);
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::Render);
    REQUIRE(stateOf(list).scopeLabels.size() == 2);
    CHECK(textOf(stateOf(list).scopeLabels.back()) == "test.inner");
    CHECK(core::coreOf(list).scopeLog.back().timestamp == metal4::kScopeInPass);
    // The group pops from the encoder, which stays open.
    list.endScope();
    const core::RecordCounts& counts3 = countsOf(list);
    CHECK(counts3.nativeRecordCalls == 6 + label + 1);
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::Render);
    CHECK(stateOf(list).scopeLabels.size() == 1);
    // endRenderPass finds the encoder open: the pass's end timestamp and the pop of its group on the command buffer. The
    // encoder stays open, and `end` ends it.
    list.endRenderPass();
    const core::RecordCounts& counts4 = countsOf(list);
    CHECK(counts4.nativeRecordCalls == 7 + label + 2);
    CHECK(counts4.encodersOpened == 1);
    finish(device, list);
    destroyDevice(device);
}

TEST_CASE("a later counted draw inside nested scopes keeps one render encoder and preserves load and store actions", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    const std::array colorTargets{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Pipeline pipeline = test::requireCreated(
        device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = colorTargets, .label = "test.pipeline" }
        ),
        "pipeline"
    );
    const std::array<DrawIndirectArgs, 1> drawArgs{ DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 } };
    const Buffer args = test::requireCreated(
        device.createBuffer(
            BufferDesc{ .size = sizeof(drawArgs), .usage = BufferUsage::IndirectArgs, .label = "test.args" }, std::as_bytes(std::span(drawArgs))
        ),
        "buffer"
    );
    const uint32_t one = 1;
    const Buffer count = test::requireCreated(
        device.createBuffer(BufferDesc{ .size = sizeof(one), .usage = BufferUsage::IndirectArgs, .label = "test.count" }, std::as_bytes(std::span(&one, 1))),
        "buffer"
    );
    const Texture target = makeTexture(device, Format::RGBA8Unorm);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    test::moveNewTexture(list, target, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = StoreOp::DontCare } };
    list.beginRenderPass(passOf(colors, {}, "test.pass"));
    list.setPipeline(pipeline);
    list.setViewport(Viewport{ .width = 16.0f, .height = 16.0f });
    list.setScissor(Rect2D{ 0, 0, 16, 16 });
    list.beginScope("test.a");
    list.beginScope("test.b");
    const MTL::RenderPassColorAttachmentDescriptor* color = colorOf(list, 0);
    CHECK(color->loadAction() == MTL::LoadActionClear);
    CHECK(color->storeAction() == MTL::StoreActionDontCare);
    const uint64_t before = countsOf(list).nativeRecordCalls;
    list.drawIndirect(device.address(args), 1, device.address(count));
    CHECK(countsOf(list).nativeRecordCalls == before);
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::Render);
    CHECK(encodersOf(list).directRenderEncoder() == nullptr);
    // Ending the inner scope flushes onto the same encoder (binding the table since no draw ran yet) and pops the group
    // without closing or reopening the encoder; the scope writes no timestamp.
    list.endScope();
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.nativeRecordCalls - before == 1 + 6 + 1);
    CHECK(counts2.encodersOpened == 1);
    CHECK(color->loadAction() == MTL::LoadActionClear);
    CHECK(color->storeAction() == MTL::StoreActionDontCare);
    CHECK(renderLabel(list) == "test.pass");
    list.endScope();
    list.endRenderPass();
    const core::RecordCounts& counts3 = countsOf(list);
    CHECK(counts3.nativeRecordCalls - before == 1 + 6 + 1 + 1 + 2);
    CHECK(counts3.encodersOpened == 1);
    finish(device, list);
    destroyDevice(device);
}

TEST_CASE("a barrier pending before the pass is emitted by the render encoder for the render stages", "[metal4]")
{
    // Debug markers are on: only then does a scope inside a pass open the render encoder.
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const Texture target = makeTexture(device, Format::RGBA8Unorm);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    test::moveNewTexture(list, target, Layout::ColorAttachment);
    list.barrier(
        std::array{ GlobalBarrier{ .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::All, .dstAccess = Access::CopyWrite } }
    );
    const metal4::BarrierState& barriers = encodersOf(list).barriers();
    REQUIRE(barriers.pendingDestination == (metal4::kComputeStages | metal4::kRenderStages));
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    list.beginRenderPass(passOf(colors));
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.nativeBarriers == 0);
    // The encoder's opening barrier holds back every render stage.
    list.beginScope("test.inner");
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.nativeBarriers == 1);
    CHECK(barriers.openDestination == metal4::kRenderStages);
    CHECK(barriers.pendingDestination == metal4::kComputeStages);
    list.endScope();
    list.endRenderPass();
    // The encoder ran only its load and store actions, so the stages in which it ran nothing are owed again.
    const core::RecordCounts& counts3 = countsOf(list);
    CHECK(counts3.nativeBarriers == 1);
    CHECK(barriers.pendingDestination == (metal4::kComputeStages | (metal4::kRenderStages & ~MTL::StageFragment)));
    // The pass's encoder waited for every source and carries the rest at end; the All destination names IndirectArgs, so
    // one barrier holds back every stage left, the dispatch stage included.
    list.end();
    const core::RecordCounts& counts4 = countsOf(list);
    CHECK(counts4.nativeBarriers == 2);
    CHECK(counts4.encodersOpened == 1);
    const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
    device.queue(QueueType::Graphics).submit(std::array{ list }, {}, std::array{ FenceValue{ fence, 1 } });
    CHECK(device.wait({ fence, 1 }, UINT64_MAX));
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a second pass reuses the list's descriptor and clears attachments the first had", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    CHECK(drawOf(list).descriptor == nullptr);
    const std::array three{ ColorAttachment{ .texture = makeAttachment(device, list, Format::RGBA8Unorm, TextureUsage::RenderTarget, 4),
                                             .store = StoreOp::DontCare,
                                             .resolve = makeAttachment(device, list, Format::RGBA8Unorm) },
                            ColorAttachment{ .texture = makeAttachment(device, list, Format::RGBA8Unorm, TextureUsage::RenderTarget, 4) },
                            ColorAttachment{ .texture = makeAttachment(device, list, Format::RGBA8Unorm, TextureUsage::RenderTarget, 4) } };
    list.beginRenderPass(passOf(three, DepthAttachment{ .texture = makeAttachment(device, list, Format::D32FloatS8, TextureUsage::DepthStencil, 4) }));
    list.endRenderPass();
    const MTL4::RenderPassDescriptor* descriptor = drawOf(list).descriptor;
    REQUIRE(descriptor != nullptr);
    CHECK(drawOf(list).descriptorColors == 3);
    CHECK(holdsTexture(colorOf(list, 2)));
    CHECK(holdsTexture(stencilOf(list)));
    const std::array one{ ColorAttachment{ .texture = makeAttachment(device, list, Format::RGBA8Unorm) } };
    list.beginRenderPass(passOf(one));
    list.endRenderPass();
    CHECK(drawOf(list).descriptor == descriptor);
    CHECK(drawOf(list).descriptorColors == 1);
    CHECK(holdsTexture(colorOf(list, 0)));
    CHECK_FALSE(holdsResolve(colorOf(list, 0)));
    CHECK_FALSE(holdsTexture(colorOf(list, 1)));
    CHECK_FALSE(holdsTexture(colorOf(list, 2)));
    CHECK_FALSE(holdsTexture(depthOf(list)));
    CHECK_FALSE(holdsTexture(stencilOf(list)));
    finish(device, list);
    // A list acquired again forgets its pass and keeps its descriptor.
    const uint32_t slots = core::coreOf(device).framesInFlight();
    for (uint32_t frame = 1; frame < slots; ++frame)
    {
        device.beginFrame();
        device.endFrame();
    }
    device.beginFrame();
    CommandList again = device.acquireCommandList(QueueType::Graphics, "test.again");
    REQUIRE(&CommandListImpl::of(again) == &CommandListImpl::of(list));
    CHECK(drawOf(again).descriptor == descriptor);
    CHECK_FALSE(drawOf(again).passOpen);
    CHECK(drawOf(again).colors.empty());
    finish(device, again);
    destroyDevice(device);
}

TEST_CASE("a later counted draw keeps cleared and drawn contents in one render encoder and one resolve", "[metal4]")
{
    test::GpuKit kit(2, true);
    const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    const ClearColor clear{ 1.0f, 0.0f, 0.2f, 0.6f };
    const std::array<std::byte, 4> texel{ std::byte{ 255 }, std::byte{ 0 }, std::byte{ 51 }, std::byte{ 153 } };
    const TextureDesc desc{ .type = TextureType::Tex2D,
                            .format = Format::RGBA8Unorm,
                            .extent = { 16, 16, 1 },
                            .usage = TextureUsage::RenderTarget | TextureUsage::Sampled,
                            .label = "test.target" };
    const std::vector<std::byte> initial = test::pattern(16 * 16 * 4, 7);
    const std::array data{ TextureData{ initial, 16 * 4, 0 } };
    const Texture target = test::requireCreated(kit.device.createTexture(desc, data), "texture");
    const std::array<DrawIndirectArgs, 1> drawArgs{ DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 } };
    const Buffer args = kit.buffer(sizeof(drawArgs), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(drawArgs)));
    const uint32_t one = 1;
    const Buffer count = kit.buffer(sizeof(one), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&one, 1)));
    // Everything that creates comes before the list: a failed creation unwinds into the kit's destructor, which ends the frame, and a
    // list acquired and not submitted would still be open.
    std::array<ColorAttachment, 1> colors{};
    Texture read = target;
    Texture multisample;
    bool multisampled = false;
    uint32_t samples = 1;
    SECTION("a stored attachment")
    {
        colors[0] = ColorAttachment{ .texture = target, .load = LoadOp::Clear, .clear = clear };
    }
    SECTION("a multisample attachment resolved once at the end")
    {
        multisample = test::requireCreated(
            kit.device.createTexture(
                TextureDesc{ .type = TextureType::Tex2D,
                             .format = Format::RGBA8Unorm,
                             .extent = { 16, 16, 1 },
                             .samples = 4,
                             .usage = TextureUsage::RenderTarget,
                             .label = "test.ms" }
            ),
            "multisample texture"
        );
        multisampled = true;
        colors[0] = ColorAttachment{ .texture = multisample, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clear = clear, .resolve = target };
        samples = 4;
    }
    // A fullscreen triangle that writes alpha alone, 1.0 exactly, so a resolve of covered texels is exact too: over the left
    // half by a direct draw, the top-right quarter by a counted draw, and the bottom half by a direct draw.
    const std::array targets{ ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::A } };
    const Pipeline alpha = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = targets, .samples = samples, .label = "test.alpha" }
        ),
        "pipeline"
    );
    CommandList list = kit.list(QueueType::Graphics, "test.inPass");
    if (multisampled)
    {
        test::transition(list, multisample, Layout::Undefined, Layout::ColorAttachment);
    }
    test::transition(list, target, Layout::ShaderRead, Layout::ColorAttachment);
    list.beginRenderPass(passOf(colors));
    list.setPipeline(alpha);
    list.setViewport(Viewport{ .width = 16.0f, .height = 16.0f });
    list.setScissor(Rect2D{ 0, 0, 8, 16 });
    list.beginScope("test.scope");
    list.draw(3);
    list.setScissor(Rect2D{ 8, 0, 8, 4 });
    list.drawIndirect(kit.device.address(args), 1, kit.device.address(count));
    list.setScissor(Rect2D{ 0, 8, 16, 8 });
    list.draw(3);
    list.endScope();
    list.endRenderPass();
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.encodersOpened == 1);
    test::transition(list, read, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    std::vector<std::byte> expected;
    for (uint32_t y = 0; y < 16; ++y)
    {
        for (uint32_t x = 0; x < 16; ++x)
        {
            expected.insert(expected.end(), texel.begin(), texel.end());
            if (x < 8 || y >= 8 || (x >= 8 && y < 4))
            {
                expected.back() = std::byte{ 255 };
            }
        }
    }
    // readTexture creates a readback buffer through test::requireCreated and can end the case, so it is evaluated before the CHECK.
    const std::vector<std::byte> actual = kit.readTexture(read, TextureRegion{ .extent = { 16, 16, 1 } }, Format::RGBA8Unorm);
    CHECK(actual == expected);
}

TEST_CASE("an RGB9E5Float target stores the shared exponent with an R|G|B write mask", "[metal4]")
{
    test::GpuKit kit;
    constexpr Format kFormat = Format::RGB9E5Float;
    // Chapter 15: RGB9E5Float is rendered to on Metal 4, so a missing capability fails the case.
    REQUIRE(kit.device.formatCapabilities(kFormat).colorAttachment);
    const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    const std::array targets{ ColorTarget{ .format = kFormat, .writeMask = ColorWriteMask::R | ColorWriteMask::G | ColorWriteMask::B } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = targets, .label = "test.sharedexponent" }
        ),
        "pipeline"
    );
    const Texture target = makeTexture(kit.device, kFormat);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    CommandList list = kit.list(QueueType::Graphics, "test.sharedexponent");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(passOf(colors));
    list.setPipeline(pipeline);
    list.setViewport(Viewport{ .width = 16.0f, .height = 16.0f });
    list.setScissor(Rect2D{ 0, 0, 16, 16 });
    list.draw(3);
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    const std::vector<std::byte> bytes = kit.readTexture(target, TextureRegion{ .offset = { 8, 8, 0 }, .extent = { 1, 1, 1 } }, kFormat);
    uint32_t texel = 0;
    REQUIRE(bytes.size() == sizeof(texel));
    std::memcpy(&texel, bytes.data(), sizeof(texel));
    // fsMain writes (0.25, 0.5, 0.75). Exponent 15 gives a step of 2^(15 - 24), so the mantissas are 128, 256 and 384.
    // The packed word is (15 << 27) | (384 << 18) | (256 << 9) | 128.
    CHECK(texel == 0x7E02'0080u);
}

TEST_CASE("the descriptor takes each pass's attachment values though it is set only where they change", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const Texture first = makeTexture(device, Format::RGBA8Unorm);
    const Texture second = makeTexture(device, Format::RGBA8Unorm);
    const Texture depth = makeTexture(device, Format::D32Float, TextureUsage::DepthStencil);
    const auto* firstNative = static_cast<const MTL::Texture*>(core::coreOf(device).pool<Texture>().native(first));
    const auto* depthNative = static_cast<const MTL::Texture*>(core::coreOf(device).pool<Texture>().native(depth));
    const std::array red{ ColorAttachment{ .texture = first, .load = LoadOp::Clear, .clear = { 1.0f, 0.0f, 0.0f, 1.0f } } };
    const std::array loaded{ ColorAttachment{ .texture = first, .load = LoadOp::Load, .clear = { 1.0f, 0.0f, 0.0f, 1.0f } } };
    const std::array green{ ColorAttachment{ .texture = second, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clear = { 0.0f, 1.0f, 0.0f, 1.0f } } };
    const DepthAttachment cleared{ .texture = depth, .load = LoadOp::Clear, .clearDepth = 0.5f };
    const Texture depthStencil = makeTexture(device, Format::D32FloatS8, TextureUsage::DepthStencil);
    const auto* depthStencilNative = static_cast<const MTL::Texture*>(core::coreOf(device).pool<Texture>().native(depthStencil));
    const DepthAttachment zeroed{ .texture = depthStencil, .load = LoadOp::Clear, .clearDepth = 0.0f, .stencilLoad = LoadOp::Clear };
    const DepthAttachment stenciled{ .texture = depthStencil, .load = LoadOp::Clear, .clearDepth = -0.0f, .stencilLoad = LoadOp::Clear, .clearStencil = 7 };
    const Texture multiA = makeTexture(device, Format::RGBA8Unorm, TextureUsage::RenderTarget, 4);
    const Texture multiB = makeTexture(device, Format::RGBA8Unorm, TextureUsage::RenderTarget, 4);
    const Texture resolved = makeTexture(device, Format::RGBA8Unorm);
    const auto* resolvedNative = static_cast<const MTL::Texture*>(core::coreOf(device).pool<Texture>().native(resolved));
    const std::array two{ ColorAttachment{ .texture = multiA, .load = LoadOp::Clear }, ColorAttachment{ .texture = multiB, .load = LoadOp::Clear } };
    const std::array resolving{ ColorAttachment{ .texture = multiA, .load = LoadOp::Clear, .store = StoreOp::DontCare, .resolve = resolved } };
    const uint32_t slots = core::coreOf(device).framesInFlight();
    for (int recording = 0; recording < 2; ++recording)
    {
        CAPTURE(recording);
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        if (recording == 0)
        {
            for (const Texture color : { first, second, multiA, multiB, resolved })
            {
                test::moveNewTexture(list, color, Layout::ColorAttachment);
            }
            test::moveNewTexture(list, depth, Layout::DepthStencilWrite);
            test::moveNewTexture(list, depthStencil, Layout::DepthStencilWrite);
        }
        // Each pass opens its encoder at endRenderPass, from the values it configured.
        list.beginRenderPass(passOf(red, cleared));
        list.endRenderPass();
        CHECK(textureOf(colorOf(list, 0)) == firstNative);
        CHECK(colorOf(list, 0)->loadAction() == MTL::LoadActionClear);
        CHECK(colorOf(list, 0)->clearColor().red == 1.0);
        CHECK(colorOf(list, 0)->storeAction() == MTL::StoreActionStore);
        CHECK(textureOf(depthOf(list)) == depthNative);
        CHECK(depthOf(list)->clearDepth() == 0.5);
        CHECK(drawOf(list).colorHeld[0].texture == firstNative);
        // Only the load action differs from what the descriptor holds, and the pass has no depth attachment.
        orderPasses(list);
        list.beginRenderPass(passOf(loaded));
        list.endRenderPass();
        CHECK(textureOf(colorOf(list, 0)) == firstNative);
        CHECK(colorOf(list, 0)->loadAction() == MTL::LoadActionLoad);
        CHECK(colorOf(list, 0)->clearColor().red == 1.0);
        CHECK_FALSE(holdsTexture(depthOf(list)));
        CHECK(drawOf(list).depthHeld.texture == nullptr);
        // Another texture, clear color and store action.
        list.beginRenderPass(passOf(green));
        list.endRenderPass();
        CHECK(textureOf(colorOf(list, 0)) != firstNative);
        CHECK(colorOf(list, 0)->loadAction() == MTL::LoadActionClear);
        CHECK(colorOf(list, 0)->clearColor().red == 0.0);
        CHECK(colorOf(list, 0)->clearColor().green == 1.0);
        CHECK(colorOf(list, 0)->storeAction() == MTL::StoreActionDontCare);
        // A depth-stencil texture takes both attachments, and a negative zero after a zero is a clear depth of its own.
        orderPasses(list);
        list.beginRenderPass(passOf(red, zeroed));
        list.endRenderPass();
        CHECK_FALSE(std::signbit(depthOf(list)->clearDepth()));
        orderPasses(list);
        list.beginRenderPass(passOf(red, stenciled));
        list.endRenderPass();
        CHECK(textureOf(depthOf(list)) == depthStencilNative);
        CHECK(std::signbit(depthOf(list)->clearDepth()));
        CHECK(textureOf(stencilOf(list)) == depthStencilNative);
        CHECK(stencilOf(list)->clearStencil() == 7);
        CHECK(stencilOf(list)->loadAction() == MTL::LoadActionClear);
        // A narrower pass after a wider one nulls the slot it no longer names, and the depth and stencil it lacks.
        list.beginRenderPass(passOf(two));
        list.endRenderPass();
        CHECK(holdsTexture(colorOf(list, 1)));
        orderPasses(list);
        list.beginRenderPass(passOf(resolving));
        list.endRenderPass();
        CHECK(holdsTexture(colorOf(list, 0)));
        CHECK(resolveOf(list, 0) == resolvedNative);
        CHECK_FALSE(holdsTexture(colorOf(list, 1)));
        CHECK(drawOf(list).colorHeld[1].texture == nullptr);
        CHECK_FALSE(holdsTexture(depthOf(list)));
        CHECK_FALSE(holdsTexture(stencilOf(list)));
        // end lets go of the textures, and the descriptor's record of them follows.
        list.end();
        CHECK_FALSE(holdsTexture(colorOf(list, 0)));
        CHECK_FALSE(holdsResolve(colorOf(list, 0)));
        CHECK(drawOf(list).colorHeld[0].resolve == nullptr);
        CHECK_FALSE(holdsTexture(depthOf(list)));
        CHECK_FALSE(holdsTexture(stencilOf(list)));
        CHECK(drawOf(list).colorHeld[0].texture == nullptr);
        CHECK(drawOf(list).depthHeld.texture == nullptr);
        CHECK(drawOf(list).stencilHeld.texture == nullptr);
        const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
        device.queue(QueueType::Graphics).submit(std::array{ list }, {}, std::array{ FenceValue{ fence, 1 } });
        CHECK(device.wait({ fence, 1 }, UINT64_MAX));
        device.endFrame();
        // The next recording takes the same list from the same slot.
        for (uint32_t frame = 1; frame < slots; ++frame)
        {
            device.beginFrame();
            device.endFrame();
        }
    }
    destroyDevice(device);
}

TEST_CASE("an unsigned-integer target's clear is clearUint's, set again by a pass that changes only clearUint", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const Texture target = makeTexture(device, Format::R32Uint);
    const Texture floatTarget = makeTexture(device, Format::RGBA8Unorm);
    // The float clears are equal, so only the member an unsigned format takes tells the passes apart.
    constexpr ClearColor kSame{ 0.5f, 0.5f, 0.5f, 0.5f };
    const std::array bound{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .clear = kSame, .clearUint = { 16'777'216, 1, 2, 3 } } };
    const std::array seven{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .clear = kSame, .clearUint = { 7, 1, 2, 3 } } };
    const std::array floats{ ColorAttachment{ .texture = floatTarget, .load = LoadOp::Clear, .clear = kSame, .clearUint = { 9, 9, 9, 9 } } };
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    test::moveNewTexture(list, target, Layout::ColorAttachment);
    test::moveNewTexture(list, floatTarget, Layout::ColorAttachment);
    list.beginRenderPass(passOf(bound));
    list.endRenderPass();
    CHECK(colorOf(list, 0)->clearColor().red == 16'777'216.0);
    CHECK(colorOf(list, 0)->clearColor().alpha == 3.0);
    orderPasses(list);
    list.beginRenderPass(passOf(seven));
    list.endRenderPass();
    CHECK(colorOf(list, 0)->clearColor().red == 7.0);
    // A float format takes `clear` and ignores `clearUint`.
    list.beginRenderPass(passOf(floats));
    list.endRenderPass();
    CHECK(colorOf(list, 0)->clearColor().red == 0.5);
    // Back on the unsigned target, the held state reads its format again.
    orderPasses(list);
    list.beginRenderPass(passOf(seven));
    list.endRenderPass();
    CHECK(colorOf(list, 0)->clearColor().red == 7.0);
    list.end();
    const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
    device.queue(QueueType::Graphics).submit(std::array{ list }, {}, std::array{ FenceValue{ fence, 1 } });
    CHECK(device.wait({ fence, 1 }, UINT64_MAX));
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("end empties the list's descriptor so it keeps no texture alive in the pool", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const std::array colors{ ColorAttachment{ .texture = makeAttachment(device, list, Format::RGBA8Unorm, TextureUsage::RenderTarget, 4),
                                              .store = StoreOp::DontCare,
                                              .resolve = makeAttachment(device, list, Format::RGBA8Unorm) },
                             ColorAttachment{ .texture = makeAttachment(device, list, Format::RGBA8Unorm, TextureUsage::RenderTarget, 4) } };
    list.beginRenderPass(passOf(colors, DepthAttachment{ .texture = makeAttachment(device, list, Format::D32FloatS8, TextureUsage::DepthStencil, 4) }));
    list.endRenderPass();
    REQUIRE(holdsTexture(colorOf(list, 1)));
    REQUIRE(holdsResolve(colorOf(list, 0)));
    REQUIRE(holdsTexture(depthOf(list)));
    const uint64_t calls = countsOf(list).nativeRecordCalls;
    list.end();
    CHECK(drawOf(list).descriptor != nullptr);
    CHECK(drawOf(list).descriptorColors == 0);
    CHECK_FALSE(holdsTexture(colorOf(list, 0)));
    CHECK_FALSE(holdsResolve(colorOf(list, 0)));
    CHECK_FALSE(holdsTexture(colorOf(list, 1)));
    CHECK_FALSE(holdsTexture(depthOf(list)));
    CHECK_FALSE(holdsTexture(stencilOf(list)));
    // Descriptor setters are no message to a command buffer, encoder or table: end counts only the pass's endEncoding and
    // endCommandBuffer.
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.nativeRecordCalls == calls + 2);
    const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
    device.queue(QueueType::Graphics).submit(std::array{ list }, {}, std::array{ FenceValue{ fence, 1 } });
    CHECK(device.wait({ fence, 1 }, UINT64_MAX));
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("narrowing after two resolving color attachments resets the emptied slot's resolve store action", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const Texture multiA = makeTexture(device, Format::RGBA8Unorm, TextureUsage::RenderTarget, 4);
    const Texture multiB = makeTexture(device, Format::RGBA8Unorm, TextureUsage::RenderTarget, 4);
    const Texture resolveA = makeTexture(device, Format::RGBA8Unorm);
    const Texture resolveB = makeTexture(device, Format::RGBA8Unorm);
    const std::array twoResolving{
        ColorAttachment{ .texture = multiA, .load = LoadOp::Clear, .store = StoreOp::DontCare, .resolve = resolveA },
        ColorAttachment{ .texture = multiB, .load = LoadOp::Clear, .store = StoreOp::Store, .resolve = resolveB },
    };
    const std::array oneResolving{
        ColorAttachment{ .texture = multiA, .load = LoadOp::Clear, .store = StoreOp::DontCare, .resolve = resolveA },
    };
    const uint32_t slots = core::coreOf(device).framesInFlight();
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const CommandListImpl* const firstList = &CommandListImpl::of(list);
    for (const Texture color : { multiA, multiB, resolveA, resolveB })
    {
        test::moveNewTexture(list, color, Layout::ColorAttachment);
    }
    list.beginRenderPass(passOf(twoResolving));
    list.endRenderPass();
    CHECK(colorOf(list, 1)->storeAction() == MTL::StoreActionStoreAndMultisampleResolve);
    CHECK(holdsResolve(colorOf(list, 1)));
    orderPasses(list);
    list.beginRenderPass(passOf(oneResolving));
    list.endRenderPass();
    CHECK_FALSE(holdsTexture(colorOf(list, 1)));
    CHECK_FALSE(holdsResolve(colorOf(list, 1)));
    CHECK(colorOf(list, 1)->storeAction() == MTL::StoreActionDontCare);
    CHECK(drawOf(list).colorHeld[1].texture == nullptr);
    CHECK(drawOf(list).colorHeld[1].resolve == nullptr);
    CHECK(drawOf(list).colorHeld[1].store == MTL::StoreActionDontCare);
    // Re-opening with two resolving attachments sets the resolve store action again.
    orderPasses(list);
    list.beginRenderPass(passOf(twoResolving));
    list.endRenderPass();
    CHECK(colorOf(list, 1)->storeAction() == MTL::StoreActionStoreAndMultisampleResolve);
    CHECK(holdsResolve(colorOf(list, 1)));
    list.end();
    CHECK_FALSE(holdsTexture(colorOf(list, 1)));
    CHECK_FALSE(holdsResolve(colorOf(list, 1)));
    CHECK(colorOf(list, 1)->storeAction() == MTL::StoreActionDontCare);
    CHECK(drawOf(list).colorHeld[1].texture == nullptr);
    CHECK(drawOf(list).colorHeld[1].resolve == nullptr);
    CHECK(drawOf(list).colorHeld[1].store == MTL::StoreActionDontCare);
    const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
    device.queue(QueueType::Graphics).submit(std::array{ list }, {}, std::array{ FenceValue{ fence, 1 } });
    CHECK(device.wait({ fence, 1 }, UINT64_MAX));
    device.endFrame();
    // Advance back to the same frame slot so the second recording reuses the same list object.
    for (uint32_t frame = 1; frame < slots; ++frame)
    {
        device.beginFrame();
        device.endFrame();
    }
    device.beginFrame();
    CommandList again = device.acquireCommandList(QueueType::Graphics, "test.list");
    REQUIRE(&CommandListImpl::of(again) == firstList);
    again.beginRenderPass(passOf(oneResolving));
    again.endRenderPass();
    CHECK_FALSE(holdsTexture(colorOf(again, 1)));
    CHECK_FALSE(holdsResolve(colorOf(again, 1)));
    CHECK(colorOf(again, 1)->storeAction() == MTL::StoreActionDontCare);
    CHECK(drawOf(again).colorHeld[1].texture == nullptr);
    CHECK(drawOf(again).colorHeld[1].resolve == nullptr);
    CHECK(drawOf(again).colorHeld[1].store == MTL::StoreActionDontCare);
    again.end();
    device.queue(QueueType::Graphics).submit(std::array{ again }, {}, std::array{ FenceValue{ fence, 2 } });
    CHECK(device.wait({ fence, 2 }, UINT64_MAX));
    device.endFrame();
    destroyDevice(device);
}
