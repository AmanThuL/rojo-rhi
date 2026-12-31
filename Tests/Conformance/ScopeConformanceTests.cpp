//----------------------------------------------------------------------------------------------------------------------
/// @file ScopeConformanceTests.cpp
/// @brief Observes chapter 14's scope timings on a GPU: durations around GPU work, order, queue, and the scopes of passes and upscales.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/RequireCreated.h"
#include "Support/ScopeSpan.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kFramesInFlight = 2;

    // Long enough to take measurable GPU time.
    constexpr uint64_t kBig = uint64_t{ 64 } << 20;

    // Bytes that differ, so the fill runs as a kernel over the whole range.
    constexpr uint32_t kUnequal = 0x01020304u;

    // Joins the compute lists into the frame's graphics queue through a fence, then waits on the host for all of them.
    void submit(Device device, std::span<const CommandList> lists, std::span<const QueueType> types)
    {
        const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
        uint64_t value = 0;
        for (size_t i = 0; i < lists.size(); ++i)
        {
            CommandList list = lists[i];
            list.end();
            const std::array<FenceValue, 1> signal{ FenceValue{ fence, ++value } };
            const std::array<FenceValue, 1> wait{ FenceValue{ fence, value - 1 } };
            device.queue(types[i]).submit(std::array{ lists[i] }, value > 1 ? std::span<const FenceValue>(wait) : std::span<const FenceValue>(), signal);
        }
        const std::array<FenceValue, 1> wait{ FenceValue{ fence, value } };
        const std::array<FenceValue, 1> signal{ FenceValue{ fence, value + 1 } };
        device.queue(QueueType::Graphics).submit({}, wait, signal);
        REQUIRE(device.wait({ fence, value + 1 }, UINT64_MAX));
    }

    // Begins frames until the one `beginFrame` waits for is the frame that was open, so `Device::scopeTimings` reports its
    // scopes; a frame is open on return.
    void retireOpenFrame(Device device)
    {
        device.endFrame();
        for (uint32_t frame = 1; frame < kFramesInFlight; ++frame)
        {
            device.beginFrame();
            device.endFrame();
        }
        device.beginFrame();
    }

    // Large enough that drawing it takes measurable GPU time.
    constexpr uint32_t kDrawnEdge = 1024;

    // Each instance covers every texel of the target.
    constexpr uint32_t kInstances = 64;

    constexpr uint32_t kUpscaleInput = 64;
    constexpr uint32_t kUpscaleOutput = 128;

    constexpr SubresourceRange kWhole{ .baseMip = 0, .mipCount = 1, .baseLayer = 0, .layerCount = 1 };

    Pipeline solidPipeline(Device device, ShaderLibrary library)
    {
        const std::array colors{ ColorTarget{ .format = Format::RGBA16Float } };
        return test::requireCreated(
            device.createPipeline(
                GraphicsPipelineDesc{
                    .vertex = { library, "fullscreenVertexMain" }, .fragment = { library, "solidFragmentMain" }, .colors = colors, .label = "test.solid" }
            ),
            "pipeline"
        );
    }

    Texture square(Device device, Format format, uint32_t edge, TextureUsage usage, const char* label)
    {
        return test::requireCreated(
            device.createTexture(TextureDesc{ .format = format, .extent = { edge, edge, 1 }, .usage = usage, .label = label }), "texture"
        );
    }

    void transition(CommandList list, Texture texture, Layout oldLayout, Layout newLayout, Stage srcStage, Access srcAccess, Stage dstStage, Access dstAccess)
    {
        const std::array<TextureBarrier, 1> barriers{ TextureBarrier{ .texture = texture,
                                                                      .range = kWhole,
                                                                      .srcStage = srcStage,
                                                                      .srcAccess = srcAccess,
                                                                      .dstStage = dstStage,
                                                                      .dstAccess = dstAccess,
                                                                      .oldLayout = oldLayout,
                                                                      .newLayout = newLayout } };
        list.barrier({}, {}, barriers);
    }

    void beginDrawing(CommandList list, Texture target, uint32_t edge, Pipeline pipeline, std::string_view label)
    {
        const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, edge, edge }, .label = label });
        list.setPipeline(pipeline);
        list.setViewport(Viewport{ .width = static_cast<float>(edge), .height = static_cast<float>(edge) });
        list.setScissor(Rect2D{ 0, 0, edge, edge });
    }

    void betweenPasses(CommandList list, Texture target)
    {
        transition(
            list,
            target,
            Layout::ColorAttachment,
            Layout::ColorAttachment,
            Stage::ColorAttachment,
            Access::ColorAttachmentWrite,
            Stage::ColorAttachment,
            Access::ColorAttachmentRead | Access::ColorAttachmentWrite
        );
    }

    Buffer drawRecords(Device device, uint32_t count, uint32_t instances)
    {
        const std::vector<DrawIndirectArgs> records(count, DrawIndirectArgs{ .drawId = 0, .vertexCount = 3, .instanceCount = instances });
        return test::requireCreated(
            device.createBuffer(
                BufferDesc{ .size = records.size() * sizeof(DrawIndirectArgs), .usage = BufferUsage::IndirectArgs, .label = "test.records" },
                std::as_bytes(std::span(records))
            ),
            "buffer"
        );
    }

    bool finiteAndNonNegative(const ScopeTiming& timing)
    {
        return std::isfinite(timing.gpuMilliseconds) && timing.gpuMilliseconds >= 0.0;
    }
} // namespace

TEST_CASE("a scope around GPU work reports a positive duration", "[conformance]")
{
    test::requireGpu();
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    const Buffer target =
        test::requireCreated(device.createBuffer({ .size = kBig, .usage = BufferUsage::ShaderWrite, .label = "test.target" }), "target buffer");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    list.beginScope("test.fill");
    list.fillBuffer(target, 0, kBig, kUnequal);
    list.endScope();
    submit(device, std::array{ list }, std::array{ QueueType::Graphics });
    retireOpenFrame(device);
    // Chapter 14, `ScopeTiming`: the GPU wall time between the scope's two timestamps, which enclose the fill.
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 1);
    CHECK(report[0].label == "test.fill");
    CHECK(report[0].frame == 1);
    CHECK(std::isfinite(report[0].gpuMilliseconds));
    CHECK(report[0].gpuMilliseconds > 0.0);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("nested scopes report parents before children with finite non-negative durations", "[conformance]")
{
    test::requireGpu();
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    const Buffer target =
        test::requireCreated(device.createBuffer({ .size = kBig, .usage = BufferUsage::ShaderWrite, .label = "test.target" }), "target buffer");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    list.beginScope("test.outer");
    list.beginScope("test.first");
    list.fillBuffer(target, 0, kBig / 2, kUnequal);
    list.endScope();
    list.beginScope("test.second");
    list.beginScope("test.innermost");
    list.fillBuffer(target, kBig / 2, kBig / 2, kUnequal);
    list.endScope();
    list.endScope();
    list.endScope();
    submit(device, std::array{ list }, std::array{ QueueType::Graphics });
    retireOpenFrame(device);
    // Chapter 14, `Device::scopeTimings`: within a command list in the order the scopes began, a parent before its children.
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 4);
    const std::array<std::string_view, 4> labels{ "test.outer", "test.first", "test.second", "test.innermost" };
    const std::array<uint32_t, 4> depths{ 0, 1, 1, 2 };
    for (size_t i = 0; i < report.size(); ++i)
    {
        CAPTURE(i);
        CHECK(report[i].label == labels[i]);
        CHECK(report[i].depth == depths[i]);
        CHECK(finiteAndNonNegative(report[i]));
    }
    // Chapter 14, `ScopeTiming`: each duration is the wall time between the scope's two timestamps, and a nested scope
    // begins no earlier and ends no later than its parent, so it reports no more than its parent: no child outlasts it.
    CHECK(report[0].gpuMilliseconds > 0.0);
    CHECK(report[0].gpuMilliseconds >= report[1].gpuMilliseconds);
    CHECK(report[0].gpuMilliseconds >= report[2].gpuMilliseconds);
    CHECK(report[2].gpuMilliseconds >= report[3].gpuMilliseconds);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("scopes on the compute queue are timed and reported with their queue", "[conformance]")
{
    test::requireGpu();
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    const Buffer target =
        test::requireCreated(device.createBuffer({ .size = kBig, .usage = BufferUsage::ShaderWrite, .label = "test.target" }), "target buffer");
    device.beginFrame();
    std::array<CommandList, 2> lists{ device.acquireCommandList(QueueType::Graphics, "test.graphics"),
                                      device.acquireCommandList(QueueType::Compute, "test.compute") };
    lists[0].beginScope("test.graphics");
    lists[0].endScope();
    lists[1].beginScope("test.compute");
    lists[1].fillBuffer(target, 0, kBig, kUnequal);
    lists[1].endScope();
    submit(device, lists, std::array{ QueueType::Graphics, QueueType::Compute });
    retireOpenFrame(device);
    // Chapter 14: `queue` is the queue type of the list that recorded the scope; records are in submission order per queue.
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 2);
    const ScopeTiming* compute = nullptr;
    for (const ScopeTiming& timing : report)
    {
        CHECK(finiteAndNonNegative(timing));
        if (timing.label == "test.compute")
        {
            compute = &timing;
        }
    }
    REQUIRE(compute != nullptr);
    CHECK(compute->queue == QueueType::Compute);
    CHECK(compute->gpuMilliseconds > 0.0);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("an empty scope reports a finite duration of at least zero", "[conformance]")
{
    test::requireGpu();
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    list.beginScope("test.empty");
    list.endScope();
    submit(device, std::array{ list }, std::array{ QueueType::Graphics });
    retireOpenFrame(device);
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 1);
    CHECK(report[0].label == "test.empty");
    CHECK(finiteAndNonNegative(report[0]));
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a render pass that draws reports a positive duration", "[conformance]")
{
    test::requireGpu();
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "shader library");
    const Pipeline solid = solidPipeline(device, library);
    const Texture target = square(device, Format::RGBA16Float, kDrawnEdge, TextureUsage::RenderTarget, "test.target");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    transition(list, target, Layout::Undefined, Layout::ColorAttachment, Stage::None, Access::None, Stage::ColorAttachment, Access::ColorAttachmentWrite);
    beginDrawing(list, target, kDrawnEdge, solid, "test.pass");
    list.draw(3, kInstances);
    list.endRenderPass();
    submit(device, std::array{ list }, std::array{ QueueType::Graphics });
    retireOpenFrame(device);
    // Chapter 14, `ScopeTiming`: every render pass forms its own scope, whose duration is the GPU wall time between its two
    // timestamps, which enclose the pass's draws.
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 1);
    CHECK(report[0].label == "test.pass");
    CHECK(report[0].frame == 1);
    CHECK(report[0].depth == 0);
    CHECK(std::isfinite(report[0].gpuMilliseconds));
    CHECK(report[0].gpuMilliseconds > 0.0);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE(
    "a pass, a scope inside it and an upscale are each reported with their label and depth, the scope with a time within its pass or none", "[conformance]"
)
{
    test::requireGpu();
    test::requireScopeTimings();
    test::requireUpscaleCompletion();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    if (device.capabilities().upscalers.empty())
    {
        destroyDevice(device);
        SKIP("the device lists no upscaler");
    }
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "shader library");
    const Pipeline solid = solidPipeline(device, library);
    const Upscaler upscaler = test::requireCreated(
        device.createUpscaler(
            UpscalerDesc{ .input = { kUpscaleInput, kUpscaleInput }, .output = { kUpscaleOutput, kUpscaleOutput }, .label = "test.upscaler" }
        ),
        "upscaler"
    );
    constexpr TextureUsage kInput = TextureUsage::Sampled | TextureUsage::RenderTarget;
    const Texture color = square(device, Format::RGBA16Float, kUpscaleInput, kInput, "test.color");
    const Texture depth = square(device, Format::D32Float, kUpscaleInput, TextureUsage::Sampled | TextureUsage::DepthStencil, "test.depth");
    const Texture motion = square(device, Format::RG16Float, kUpscaleInput, kInput, "test.motion");
    const Texture output = square(device, Format::RGBA16Float, kUpscaleOutput, TextureUsage::Storage | TextureUsage::RenderTarget, "test.output");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    // The depth and motion inputs hold uniform values, the color input is what the pass draws, and the output is written whole.
    const auto clearInput = [&](Texture input, const ClearValue& value) {
        transition(list, input, Layout::Undefined, Layout::CopyDst, Stage::None, Access::None, Stage::Copy, Access::CopyWrite);
        list.clearTexture(input, kWhole, value);
        transition(list, input, Layout::CopyDst, Layout::ShaderRead, Stage::Copy, Access::CopyWrite, Stage::ComputeShader, Access::ShaderRead);
    };
    clearInput(depth, ClearValue{ .depth = 0.5f });
    clearInput(motion, ClearValue{});
    transition(list, color, Layout::Undefined, Layout::ColorAttachment, Stage::None, Access::None, Stage::ColorAttachment, Access::ColorAttachmentWrite);
    transition(list, output, Layout::Undefined, Layout::ShaderWrite, Stage::None, Access::None, Stage::ComputeShader, Access::ShaderWrite);
    beginDrawing(list, color, kUpscaleInput, solid, "test.pass");
    list.beginScope("test.inner");
    list.draw(3);
    list.endScope();
    list.endRenderPass();
    transition(
        list, color, Layout::ColorAttachment, Layout::ShaderRead, Stage::ColorAttachment, Access::ColorAttachmentWrite, Stage::ComputeShader, Access::ShaderRead
    );
    list.upscale(upscaler, UpscaleParams{ .color = color, .depth = depth, .motion = motion, .output = output, .reset = true, .label = "test.upscale" });
    submit(device, std::array{ list }, std::array{ QueueType::Graphics });
    retireOpenFrame(device);
    // Chapter 14: every render pass and every upscale forms its own scope; within a command list the records are in the order
    // the scopes began, a parent before its children, and a scope inside a pass is nested in the pass's. The pass and the
    // upscale report a time; the scope inside the pass reports one within the pass's or, left untimed, zero in both fields.
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 3);
    const std::array<std::string_view, 3> labels{ "test.pass", "test.inner", "test.upscale" };
    const std::array<uint32_t, 3> depths{ 0, 1, 0 };
    for (size_t i = 0; i < report.size(); ++i)
    {
        CAPTURE(i);
        CHECK(report[i].label == labels[i]);
        CHECK(report[i].depth == depths[i]);
        CHECK(report[i].frame == 1);
        CHECK(report[i].queue == QueueType::Graphics);
    }
    test::checkPassTimed(report[0]);
    CHECK(finiteAndNonNegative(report[2]));
    CHECK(std::isfinite(report[2].gpuBeginMilliseconds));
    CHECK(report[2].gpuBeginMilliseconds > 0.0);
    test::checkScopeInPass(report[1], report[0]);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a render pass that draws reports more than an empty pass", "[conformance]")
{
    test::requireGpu();
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "shader library");
    const Pipeline solid = solidPipeline(device, library);
    const Texture target = square(device, Format::RGBA16Float, kDrawnEdge, TextureUsage::RenderTarget, "test.target");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    transition(list, target, Layout::Undefined, Layout::ColorAttachment, Stage::None, Access::None, Stage::ColorAttachment, Access::ColorAttachmentWrite);
    beginDrawing(list, target, kDrawnEdge, solid, "test.empty");
    list.endRenderPass();
    betweenPasses(list, target);
    beginDrawing(list, target, kDrawnEdge, solid, "test.drawn");
    list.draw(3, kInstances);
    list.endRenderPass();
    submit(device, std::array{ list }, std::array{ QueueType::Graphics });
    retireOpenFrame(device);
    // Chapter 14, `ScopeTiming`: a pass's duration is the GPU wall time between its two timestamps, which enclose its work,
    // so a pass that draws the target whole many times over takes longer than one that only clears and stores it.
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 2);
    CHECK(report[0].label == "test.empty");
    CHECK(report[1].label == "test.drawn");
    CHECK(finiteAndNonNegative(report[0]));
    CHECK(std::isfinite(report[1].gpuMilliseconds));
    CHECK(report[1].gpuMilliseconds > report[0].gpuMilliseconds);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a render pass of counted draws only reports a positive duration, more than an empty pass", "[conformance]")
{
    test::requireGpu();
    test::requireScopeTimings();
    test::requireIndirectDrawCount();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "shader library");
    const Pipeline solid = solidPipeline(device, library);
    const Texture target = square(device, Format::RGBA16Float, kDrawnEdge, TextureUsage::RenderTarget, "test.target");
    const uint32_t drawCount = test::withinIndirectLimit(device, 4);
    const Buffer records = drawRecords(device, drawCount, kInstances / drawCount);
    const Buffer count = test::requireCreated(
        device.createBuffer(
            BufferDesc{ .size = sizeof(drawCount), .usage = BufferUsage::IndirectArgs, .label = "test.count" }, std::as_bytes(std::span(&drawCount, 1))
        ),
        "buffer"
    );
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    transition(list, target, Layout::Undefined, Layout::ColorAttachment, Stage::None, Access::None, Stage::ColorAttachment, Access::ColorAttachmentWrite);
    beginDrawing(list, target, kDrawnEdge, solid, "test.empty");
    list.endRenderPass();
    betweenPasses(list, target);
    beginDrawing(list, target, kDrawnEdge, solid, "test.counted");
    list.drawIndirect(device.address(records), drawCount, device.address(count));
    list.endRenderPass();
    submit(device, std::array{ list }, std::array{ QueueType::Graphics });
    retireOpenFrame(device);
    // Chapter 14, `ScopeTiming`: the pass's timestamps enclose all its work, its counted draws included, however the backend
    // lowers them.
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 2);
    CHECK(report[0].label == "test.empty");
    CHECK(report[1].label == "test.counted");
    CHECK(finiteAndNonNegative(report[0]));
    CHECK(std::isfinite(report[1].gpuMilliseconds));
    CHECK(report[1].gpuMilliseconds > 0.0);
    CHECK(report[1].gpuMilliseconds > report[0].gpuMilliseconds);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a scope inside a render pass reports a time within its pass or none", "[conformance]")
{
    test::requireGpu();
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "shader library");
    const Pipeline solid = solidPipeline(device, library);
    const Texture target = square(device, Format::RGBA16Float, kDrawnEdge, TextureUsage::RenderTarget, "test.target");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    transition(list, target, Layout::Undefined, Layout::ColorAttachment, Stage::None, Access::None, Stage::ColorAttachment, Access::ColorAttachmentWrite);
    beginDrawing(list, target, kDrawnEdge, solid, "test.pass");
    list.draw(3, kInstances);
    list.beginScope("test.inner");
    list.draw(3, kInstances);
    list.endScope();
    list.draw(3, kInstances);
    list.endRenderPass();
    submit(device, std::array{ list }, std::array{ QueueType::Graphics });
    retireOpenFrame(device);
    // Chapter 14, `ScopeTiming`: a scope inside a pass is nested in the pass's, and a nested scope begins no earlier and ends
    // no later than its parent. A backend may leave a scope inside a pass untimed, which reports zero in both fields.
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 2);
    CHECK(report[0].label == "test.pass");
    CHECK(report[1].label == "test.inner");
    CHECK(report[1].depth == 1);
    CHECK(report[0].gpuMilliseconds > 0.0);
    test::checkPassTimed(report[0]);
    test::checkScopeInPass(report[1], report[0]);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a render pass with a later counted draw reports one duration, and each scope inside it a time within it or none", "[conformance]")
{
    test::requireGpu();
    test::requireScopeTimings();
    test::requireIndirectDrawCount();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "shader library");
    const Pipeline solid = solidPipeline(device, library);
    const Texture target = square(device, Format::RGBA16Float, kDrawnEdge, TextureUsage::RenderTarget, "test.target");
    const Buffer records = drawRecords(device, 1, 1);
    const uint32_t one = 1;
    const Buffer count = test::requireCreated(
        device.createBuffer(BufferDesc{ .size = sizeof(one), .usage = BufferUsage::IndirectArgs, .label = "test.count" }, std::as_bytes(std::span(&one, 1))),
        "buffer"
    );
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    transition(list, target, Layout::Undefined, Layout::ColorAttachment, Stage::None, Access::None, Stage::ColorAttachment, Access::ColorAttachmentWrite);
    // A counted draw after a direct one runs inside the pass on Metal 4 (chapter 08), one with a count since a lone
    // record with none is drawn natively. One scope holds the direct draw before it; the other holds the counted draw
    // and a direct draw that draws the target twice as often after it.
    beginDrawing(list, target, kDrawnEdge, solid, "test.inPass");
    list.beginScope("test.before");
    list.draw(3, kInstances);
    list.endScope();
    list.beginScope("test.after");
    list.drawIndirect(device.address(records), 1, device.address(count));
    list.draw(3, 2 * kInstances);
    list.endScope();
    list.endRenderPass();
    submit(device, std::array{ list }, std::array{ QueueType::Graphics });
    retireOpenFrame(device);
    // Chapter 14, `ScopeTiming`: every render pass forms its own scope, one record whatever its lowering, reported before the
    // scopes inside it; a nested scope begins no earlier and ends no later than its parent. A pass that draws reports a
    // positive duration. A backend may leave a scope inside a pass untimed, which reports zero in both fields. The intervals
    // are those of one command list, so GPU work of another process that lengthens a scope lengthens the pass with it.
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 3);
    const std::array<std::string_view, 3> labels{ "test.inPass", "test.before", "test.after" };
    const std::array<uint32_t, 3> depths{ 0, 1, 1 };
    for (size_t i = 0; i < report.size(); ++i)
    {
        CAPTURE(i);
        CHECK(report[i].label == labels[i]);
        CHECK(report[i].depth == depths[i]);
    }
    CHECK(report[0].gpuMilliseconds > 0.0);
    test::checkPassTimed(report[0]);
    test::checkScopeInPass(report[1], report[0]);
    test::checkScopeInPass(report[2], report[0]);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a render pass with several scopes reports its own time and every scope in order", "[conformance]")
{
    test::requireGpu();
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "shader library");
    const Pipeline solid = solidPipeline(device, library);
    const Texture target = square(device, Format::RGBA16Float, kDrawnEdge, TextureUsage::RenderTarget, "test.target");
    constexpr uint32_t kScopes = 12;
    std::vector<std::string> labels;
    labels.reserve(kScopes);
    for (uint32_t i = 0; i < kScopes; ++i)
    {
        labels.push_back("test.scope." + std::to_string(i));
    }
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    transition(list, target, Layout::Undefined, Layout::ColorAttachment, Stage::None, Access::None, Stage::ColorAttachment, Access::ColorAttachmentWrite);
    beginDrawing(list, target, kDrawnEdge, solid, "test.pass");
    for (const std::string& label : labels)
    {
        list.beginScope(label);
        list.draw(3);
        list.endScope();
    }
    list.endRenderPass();
    submit(device, std::array{ list }, std::array{ QueueType::Graphics });
    retireOpenFrame(device);
    // Chapter 14: a render pass reports its own time however many scopes it holds, and every scope appears in begin order,
    // the pass before its children. A scope inside the pass reports a time within the pass's or, left untimed, zero in both
    // fields.
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 1 + kScopes);
    CHECK(report[0].label == "test.pass");
    CHECK(report[0].frame == 1);
    CHECK(report[0].queue == QueueType::Graphics);
    CHECK(report[0].depth == 0);
    CHECK(std::isfinite(report[0].gpuBeginMilliseconds));
    CHECK(report[0].gpuBeginMilliseconds > 0.0);
    CHECK(finiteAndNonNegative(report[0]));
    CHECK(report[0].gpuMilliseconds > 0.0);
    for (uint32_t i = 0; i < kScopes; ++i)
    {
        const ScopeTiming& scope = report[1 + i];
        CAPTURE(i);
        CHECK(scope.label == labels[i]);
        CHECK(scope.frame == 1);
        CHECK(scope.queue == QueueType::Graphics);
        CHECK(scope.depth == 1);
        test::checkScopeInPass(scope, report[0]);
    }
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a device created without scopeTimings reports no scope of a frame that ran scopes and passes", "[conformance]")
{
    test::requireGpu();
    Device device = test::requireCreated(createDevice({ .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "shader library");
    const Pipeline solid = solidPipeline(device, library);
    const Texture target = square(device, Format::RGBA16Float, kDrawnEdge, TextureUsage::RenderTarget, "test.target");
    const Buffer filled =
        test::requireCreated(device.createBuffer({ .size = kBig, .usage = BufferUsage::ShaderWrite, .label = "test.filled" }), "filled buffer");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    list.beginScope("test.fill");
    list.fillBuffer(filled, 0, kBig, kUnequal);
    list.endScope();
    transition(list, target, Layout::Undefined, Layout::ColorAttachment, Stage::None, Access::None, Stage::ColorAttachment, Access::ColorAttachmentWrite);
    beginDrawing(list, target, kDrawnEdge, solid, "test.pass");
    list.beginScope("test.inner");
    list.draw(3, kInstances);
    list.endScope();
    list.endRenderPass();
    submit(device, std::array{ list }, std::array{ QueueType::Graphics });
    retireOpenFrame(device);
    // Chapter 14, `Device::scopeTimings`: a device created without `DeviceDesc::scopeTimings` writes no timestamp, so the
    // frame its beginFrame waited for reports no scope although it ran GPU work in scopes and a pass.
    CHECK(device.scopeTimings().empty());
    device.endFrame();
    destroyDevice(device);
}

namespace {
    // A scope's interval and nesting, copied out of the report before the next `beginFrame` invalidates it.
    struct Interval
    {
        std::string label;
        uint64_t frame = 0;
        uint32_t depth = 0;
        double begin = 0.0;
        double end = 0.0;
        // Chapter 14's serial attribution, filled by `attribute`.
        double share = 0.0;
    };

    // The scopes of the frame the last `beginFrame` waited for, on the graphics queue.
    void collect(Device device, std::vector<Interval>& into)
    {
        for (const ScopeTiming& timing : device.scopeTimings())
        {
            if (timing.queue == QueueType::Graphics)
            {
                into.push_back(
                    Interval{ .label = std::string(timing.label),
                              .frame = timing.frame,
                              .depth = timing.depth,
                              .begin = timing.gpuBeginMilliseconds,
                              .end = timing.gpuBeginMilliseconds + timing.gpuMilliseconds }
                );
            }
        }
    }

    // Chapter 14, `ScopeTiming`: in the span's order, a scope's share is its end less the later of its begin and the latest end
    // of any earlier scope on the queue that is not its ancestor, carried from frame to frame and never below zero. The
    // scopes are one queue's, frames in order, and within a frame a parent comes before its children.
    void attribute(std::vector<Interval>& scopes)
    {
        // The open ancestors' ends wait on a stack, joining the latest end once their scope is no longer an ancestor.
        double latest = 0.0;
        std::vector<const Interval*> ancestors;
        uint64_t frame = 0;
        for (Interval& scope : scopes)
        {
            if (scope.frame != frame)
            {
                for (const Interval* open : ancestors)
                {
                    latest = std::max(latest, open->end);
                }
                ancestors.clear();
                frame = scope.frame;
            }
            while (ancestors.size() > scope.depth)
            {
                latest = std::max(latest, ancestors.back()->end);
                ancestors.pop_back();
            }
            scope.share = std::max(0.0, scope.end - std::max(scope.begin, latest));
            ancestors.push_back(&scope);
        }
    }

    const Interval& scopeNamed(const std::vector<Interval>& scopes, std::string_view label, uint64_t frame)
    {
        for (const Interval& scope : scopes)
        {
            if (scope.label == label && scope.frame == frame)
            {
                return scope;
            }
        }
        FAIL_CHECK("no scope " << label << " in frame " << frame);
        return scopes.front();
    }

    // The fills the pass waits for: long enough that the wait dwarfs the clock's jitter.
    constexpr uint32_t kProducerFills = 8;

    // The fill frame 2 times first: small, since only its begin matters.
    constexpr uint64_t kMarkerSize = 64 * 1024;

    // Instances of each of the pass's two draws: enough that the pass's own time dwarfs the clock's jitter.
    constexpr uint32_t kPassInstances = 8 * kInstances;
} // namespace

TEST_CASE("a pass that waits for earlier work at its barrier has a serial share that leaves the wait out", "[conformance]")
{
    test::requireGpu();
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "shader library");
    const Pipeline solid = solidPipeline(device, library);
    // A target for each frame, so neither pass writes what the other did.
    const std::array<Texture, 2> targets{ square(device, Format::RGBA16Float, kDrawnEdge, TextureUsage::RenderTarget, "test.waited"),
                                          square(device, Format::RGBA16Float, kDrawnEdge, TextureUsage::RenderTarget, "test.alone") };
    const Buffer produced =
        test::requireCreated(device.createBuffer({ .size = kBig, .usage = BufferUsage::ShaderWrite, .label = "test.produced" }), "produced buffer");
    const Buffer marker =
        test::requireCreated(device.createBuffer({ .size = kMarkerSize, .usage = BufferUsage::ShaderWrite, .label = "test.marker" }), "marker buffer");
    const std::array<BufferBarrier, 1> fillAfterFill{ BufferBarrier{
        .buffer = produced, .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyWrite } };
    // Frame 1 fills a buffer for a while and then draws a pass whose fragment stage waits for the fill at its barrier, as
    // Luminex's display pass does. Frame 2 first waits for all of frame 1 at a barrier, which orders every command
    // earlier on the queue (chapter 09), then times a small fill, then draws the same pass with nothing to wait for and
    // nothing of frame 1 to overlap.
    const auto record = [&](bool produce) {
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        const Texture target = targets[produce ? 0 : 1];
        if (produce)
        {
            list.beginScope("test.producer");
            for (uint32_t fill = 0; fill < kProducerFills; ++fill)
            {
                if (fill != 0)
                {
                    list.barrier({}, fillAfterFill);
                }
                list.beginScope("test.fill");
                list.fillBuffer(produced, 0, kBig, kUnequal + fill);
                list.endScope();
            }
            list.endScope();
            const std::array<BufferBarrier, 1> wait{ BufferBarrier{ .buffer = produced,
                                                                    .srcStage = Stage::Copy,
                                                                    .srcAccess = Access::CopyWrite,
                                                                    .dstStage = Stage::FragmentShader,
                                                                    .dstAccess = Access::ShaderRead } };
            list.barrier({}, wait);
        }
        else
        {
            const std::array<GlobalBarrier, 1> afterFrame1{ GlobalBarrier{ .srcStage = Stage::Copy | Stage::AllGraphics,
                                                                           .srcAccess = Access::CopyWrite | Access::ColorAttachmentWrite,
                                                                           .dstStage = Stage::Copy | Stage::AllGraphics,
                                                                           .dstAccess = Access::CopyWrite | Access::ColorAttachmentWrite } };
            list.barrier(afterFrame1);
            list.beginScope("test.after");
            list.fillBuffer(marker, 0, kMarkerSize, kUnequal);
            list.endScope();
        }
        transition(list, target, Layout::Undefined, Layout::ColorAttachment, Stage::None, Access::None, Stage::ColorAttachment, Access::ColorAttachmentWrite);
        beginDrawing(list, target, kDrawnEdge, solid, "test.pass");
        list.draw(3, kPassInstances);
        list.beginScope("test.inner");
        list.draw(3, kPassInstances);
        list.endScope();
        list.endRenderPass();
        list.end();
        // No host wait between the frames: the GPU runs the second frame's pass right after the first frame's, at the same
        // clock, so the two passes' times compare.
        device.queue(QueueType::Graphics).submit(std::array{ list });
    };
    std::vector<Interval> scopes;
    device.beginFrame();
    record(true);
    device.endFrame();
    device.beginFrame();
    record(false);
    device.endFrame();
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        device.beginFrame();
        collect(device, scopes);
        device.endFrame();
    }
    REQUIRE(scopes.size() == 1 + kProducerFills + 2 + 1 + 2);
    for (const Interval& scope : scopes)
    {
        CAPTURE(scope.label, scope.frame);
        // Chapter 14: a scope that reports a time begins above zero on its queue's clock. A scope inside a pass is checked
        // against its pass below, since a backend may leave it untimed.
        if (scope.label == "test.inner")
        {
            continue;
        }
        CHECK(std::isfinite(scope.begin));
        CHECK(scope.begin > 0.0);
        CHECK(scope.end >= scope.begin);
    }
    attribute(scopes);
    const Interval& producer = scopeNamed(scopes, "test.producer", 1);
    const Interval& waited = scopeNamed(scopes, "test.pass", 1);
    const Interval& after = scopeNamed(scopes, "test.after", 2);
    const Interval& alone = scopeNamed(scopes, "test.pass", 2);
    INFO(
        "producer " << producer.begin << " to " << producer.end << "; waited pass " << waited.begin << " to " << waited.end << ", share " << waited.share
                    << "; pass alone " << alone.begin << " to " << alone.end << ", share " << alone.share
    );

    // A child lies inside its parent, by the begin times and durations both report: every scope at depth 1 inside the
    // scope at depth 0 before it. A scope inside the pass is untimed or inside it.
    uint32_t children = 0;
    const Interval* outer = nullptr;
    for (const Interval& scope : scopes)
    {
        if (scope.depth == 0)
        {
            outer = &scope;
            continue;
        }
        REQUIRE(outer != nullptr);
        CAPTURE(outer->label, scope.label, scope.frame);
        CHECK(scope.frame == outer->frame);
        if (scope.label == "test.inner")
        {
            test::checkScopeInPass(test::ScopeSpan{ scope.begin, scope.end }, test::ScopeSpan{ outer->begin, outer->end });
        }
        else
        {
            CHECK(scope.begin >= outer->begin - test::kScopeRounding);
            CHECK(scope.end <= outer->end + test::kScopeRounding);
        }
        ++children;
    }
    CHECK(children == kProducerFills + 2);
    // The queue's clock holds across frames and counter heaps: frame 2's first scope begins no earlier than the latest begin
    // of frame 1, so a clock that restarted for the frame would fail. Chapter 14 promises the order of begins, not that a
    // scope begins after the one ahead of it ends: on Metal 4 frame 2's first begin is written before the encoder that
    // carries its barrier, and Apple orders it only after earlier work in its own command buffer. The ends are reported.
    double latestBegin = 0.0;
    for (const Interval& scope : scopes)
    {
        latestBegin = scope.frame == 1 ? std::max(latestBegin, scope.begin) : latestBegin;
    }
    INFO(
        "frame 2 begins at " << after.begin << "; frame 1's latest begin is " << latestBegin << ", its producer ends at " << producer.end << " and its pass at "
                             << waited.end
    );
    CHECK(after.begin >= latestBegin);

    // Required on every backend: each pass takes a share above zero; the waited pass does not end before the producer its
    // barrier makes it wait for; its share is no more than its wall time; and its share is no more than the time from the
    // producer's end to its own. The last three follow from the first by how `attribute` derives a share, so on a GPU they
    // add no requirement. None of them fails if the producer's end is written too early, which counts the wait as the
    // pass's own time; the second observation below is then false.
    // The comparisons with the pass alone, and on Metal 4 whether the pass began before the producer ended, are
    // observations, printed only under `-s` when false: chapter 14 promises neither that two frames cost the same nor that
    // two scopes overlap. The waited share was 0.39 to 1.29 of the pass alone on an Apple M4 Pro (twelve runs), and on an
    // Apple M3 Max 0.44 to 1.20 (ten runs of this case alone, 2026-12-23) and 1.74 once in a full conformance run.
    CHECK(waited.share > 0.0);
    CHECK(alone.share > 0.0);
    CHECK(waited.end >= producer.end - test::kScopeRounding);
    CHECK(waited.end - waited.begin >= waited.share - test::kScopeRounding);
    CHECK(waited.share <= waited.end - producer.end + test::kScopeRounding);
    CHECK_NOFAIL(waited.share >= alone.share / 4.0);
    CHECK_NOFAIL(waited.share <= alone.share * 2.0 + 0.1);
#if defined(ROJORHI_TEST_BACKEND_METAL4)
    CHECK_NOFAIL(waited.begin < producer.end);
#endif
    destroyDevice(device);
}

namespace {
    // How long the host leaves the GPU idle between the two frames of the idle-gap case.
    constexpr std::chrono::milliseconds kIdleGap{ 50 };
    // Milliseconds allowed for comparing the GPU's clock with the host's over one frame. The host's span contains the GPU's
    // work, so this only has to cover the drift between the two clocks and their rounding.
    constexpr double kClockToleranceMs = 1.0;

    double elapsedMilliseconds(std::chrono::steady_clock::time_point start)
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
} // namespace

TEST_CASE("a frame after the GPU idled begins on the queue's clock no earlier than the frame before it ended", "[conformance]")
{
    test::requireGpu();
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    const std::array<Buffer, 3> buffers{
        test::requireCreated(device.createBuffer({ .size = kBig, .usage = BufferUsage::ShaderWrite, .label = "test.before" }), "before buffer"),
        test::requireCreated(device.createBuffer({ .size = kBig, .usage = BufferUsage::ShaderWrite, .label = "test.after" }), "after buffer"),
        test::requireCreated(device.createBuffer({ .size = kBig, .usage = BufferUsage::ShaderWrite, .label = "test.twin" }), "twin buffer")
    };
    const Fence done = test::requireCreated(device.createFence(0, "test.done"), "done fence");
    // Each frame times a fill of the same size into its own buffer, and signals the fence when its list completes. The
    // frame after the idle times a second, identical fill in its own scope right after the first, a twin with no idle
    // between them.
    const auto record = [&](uint32_t frame) {
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        list.beginScope(frame == 0 ? "test.before" : "test.after");
        list.fillBuffer(buffers[frame], 0, kBig, kUnequal + frame);
        list.endScope();
        if (frame == 1)
        {
            // Order the twin's fill after the first, so each scope times its own fill.
            const std::array<GlobalBarrier, 1> serial{ GlobalBarrier{
                .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyWrite } };
            list.barrier(serial);
            list.beginScope("test.twin");
            list.fillBuffer(buffers[2], 0, kBig, kUnequal + 2);
            list.endScope();
        }
        list.end();
        const std::array<FenceValue, 1> signal{ FenceValue{ .fence = done, .value = frame + 1 } };
        const auto start = std::chrono::steady_clock::now();
        device.queue(QueueType::Graphics).submit(std::array{ list }, {}, signal);
        return start;
    };
    const auto waitForFrame = [&](uint64_t value, std::chrono::steady_clock::time_point start) {
        const bool completed = device.wait(FenceValue{ .fence = done, .value = value }, 10'000'000'000);
        const double span = elapsedMilliseconds(start);
        REQUIRE(completed);
        return span;
    };
    // Frame 1 completes, then the host waits with nothing submitted, so the GPU idles before frame 2: without a
    // stable power state, D3D12 promises no comparison of timestamps across such a gap.
    device.beginFrame();
    const auto frame1Start = record(0);
    device.endFrame();
    const double frame1Span = waitForFrame(1, frame1Start);
    const auto idle = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(kIdleGap);
    device.beginFrame();
    const double hostGap = elapsedMilliseconds(idle);
    const auto frame2Start = record(1);
    device.endFrame();
    const double frame2Span = waitForFrame(2, frame2Start);
    std::vector<Interval> scopes;
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        device.beginFrame();
        collect(device, scopes);
        device.endFrame();
    }
    REQUIRE(scopes.size() == 3);
    const Interval& before = scopeNamed(scopes, "test.before", 1);
    const Interval& after = scopeNamed(scopes, "test.after", 2);
    const Interval& twin = scopeNamed(scopes, "test.twin", 2);
    const double beforeTime = before.end - before.begin;
    const double afterTime = after.end - after.begin;
    const double twinTime = twin.end - twin.begin;
    INFO(
        "before " << before.begin << " to " << before.end << "; after " << after.begin << " to " << after.end << "; twin " << twin.begin << " to " << twin.end
                  << "; host spans " << frame1Span << " and " << frame2Span << " ms"
    );
    CHECK(before.begin > 0.0);
    // The queue's clock holds across the idle gap: the later frame begins no earlier than the earlier one ended.
    CHECK(after.begin >= before.end);
    // A duration is read within one list, so the idle gap is part of no duration: each is positive and no longer than its
    // frame's host submit-to-wait span plus the clock tolerance, while the GPU's clock may drop across the idle, so the
    // durations across it need not be alike.
    CHECK(beforeTime > 0.0);
    CHECK(afterTime > 0.0);
    CHECK(twinTime > 0.0);
    CHECK(beforeTime <= frame1Span + kClockToleranceMs);
    CHECK(afterTime <= frame2Span + kClockToleranceMs);
    CHECK(twinTime <= frame2Span + kClockToleranceMs);
    // Where the frame itself fits in half the host's gap, no duration may reach it. The host's span is usually the
    // tighter bound; a slower device, whose work alone may pass half the gap, is held to that span only.
    const double halfGap = hostGap / 2.0;
    if (frame1Span < halfGap)
    {
        CHECK(beforeTime < halfGap);
    }
    if (frame2Span < halfGap)
    {
        CHECK(afterTime < halfGap);
        CHECK(twinTime < halfGap);
    }
    // Wall time from the first begin to the last end (not the sum, since a scope may begin before the one ahead of it
    // ends). Both run between frame 2's submit and wait, so `frame2Span` bounds it. A scope that took in part of the
    // idle fails once that part exceeds the tolerance and the host's own overhead in the span, so a host that wakes late
    // hides more.
    const double frame2Wall = std::max(after.end, twin.end) - std::min(after.begin, twin.begin);
    CHECK(frame2Wall <= frame2Span + kClockToleranceMs);
    // Reported on every backend: how much of the host's gap the queue's clock saw, the before, after and twin durations,
    // the after/twin ratio, and the wall time across frame 2's scopes. A counter that stopped while the GPU idled reads
    // less than the host waited.
    WARN(
        "idle gap: the queue's clock saw " << (after.begin - before.end) << " ms between the frames, the host waited " << hostGap
                                           << " ms from the first frame's completion to the second frame's beginFrame"
                                           << "; the fill took " << beforeTime << " ms before the gap and " << afterTime << " ms after it, a ratio of "
                                           << (afterTime / beforeTime) << "; its twin in the same list took " << twinTime << " ms, after/twin "
                                           << (afterTime / twinTime) << "; frame 2's scopes spanned " << frame2Wall << " ms"
    );
    device.destroy(done);
    destroyDevice(device);
}
