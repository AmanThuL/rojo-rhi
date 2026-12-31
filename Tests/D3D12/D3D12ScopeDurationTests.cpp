//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12ScopeDurationTests.cpp
/// @brief Tests through the public entries the durations, order and queues of D3D12 scope timings, and the scopes inside a pass.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"
#include "Support/ScopeSpan.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kFramesInFlight = 2;

    // Long enough to take measurable GPU time.
    constexpr uint64_t kBig = uint64_t{ 64 } << 20;

    constexpr uint32_t kUnequal = 0x01020304u;

    // Joins the compute lists into the frame's graphics queue through a fence and waits on the host for all of them.
    void submit(Device device, std::span<const CommandList> lists, std::span<const QueueType> types)
    {
        const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "done fence");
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
        device.destroy(fence);
    }

    // Begins frames until the one `beginFrame` waits for is the frame that was open, so `Device::scopeTimings` reports
    // its scopes; a frame is open on return.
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

    bool finiteAndNonNegative(const ScopeTiming& timing)
    {
        return std::isfinite(timing.gpuMilliseconds) && timing.gpuMilliseconds >= 0.0;
    }
} // namespace

TEST_CASE("a scope around fills reports a positive duration", "[d3d12]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight }), "device");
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
    device.destroy(target);
    destroyDevice(device);
}

TEST_CASE("nested scopes around fills report parents before children with finite non-negative durations", "[d3d12]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight }), "device");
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
    // Chapter 14, `ScopeTiming`: nested scopes overlap their parent, so on one list a parent's timestamps enclose its
    // children's: no child outlasts it.
    CHECK(report[0].gpuMilliseconds > 0.0);
    CHECK(report[0].gpuMilliseconds >= report[1].gpuMilliseconds);
    CHECK(report[0].gpuMilliseconds >= report[2].gpuMilliseconds);
    CHECK(report[2].gpuMilliseconds >= report[3].gpuMilliseconds);
    device.endFrame();
    device.destroy(target);
    destroyDevice(device);
}

TEST_CASE("scopes around fills on the Compute queue are timed and reported with their queue", "[d3d12]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight }), "device");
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
    // Chapter 14: `queue` is the queue type of the list that recorded the scope.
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
    device.destroy(target);
    destroyDevice(device);
}

TEST_CASE("an empty scope reports a finite duration of at least zero on D3D12", "[d3d12]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = kFramesInFlight }), "device");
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

TEST_CASE("every scope inside a render pass is timed within the pass on D3D12, before, between and after its draws and around a later counted draw", "[d3d12]")
{
    test::requireGpu();
    test::requireScopeTimings();
    test::requireIndirectDrawCount();
    test::GpuKit kit(kFramesInFlight, true);
    constexpr uint32_t kEdge = 256;
    const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "shader library");
    const std::array targets{ ColorTarget{ .format = Format::RGBA16Float } };
    const Pipeline solid = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { library, "fullscreenVertexMain" }, .fragment = { library, "solidFragmentMain" }, .colors = targets, .label = "test.solid" }
        ),
        "pipeline"
    );
    const Texture target = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::RGBA16Float, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
        ),
        "target texture"
    );
    const std::array<DrawIndirectArgs, 1> record{ DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 } };
    const Buffer records = kit.buffer(sizeof(record), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(record)));
    const uint32_t one = 1;
    const Buffer count = kit.buffer(sizeof(one), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&one, 1)));
    CommandList list = kit.list(QueueType::Graphics, "test.list");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
    list.setPipeline(solid);
    list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
    list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
    // A scope before the first draw, one around a counted draw that follows a direct one, one between draws and one after the
    // last.
    list.beginScope("test.before");
    list.endScope();
    list.draw(3);
    list.beginScope("test.around");
    list.drawIndirect(kit.device.address(records), 1, kit.device.address(count));
    list.draw(3);
    list.endScope();
    list.beginScope("test.between");
    list.endScope();
    list.draw(3);
    list.beginScope("test.after");
    list.endScope();
    list.endRenderPass();
    kit.run(std::array{ list });
    kit.nextFrame();
    kit.nextFrame();
    // Chapter 14: D3D12 times a scope inside a pass, so each begins above zero and lies within the pass's interval, and
    // none is reported untimed, as a backend may report one.
    const std::span<const ScopeTiming> report = kit.device.scopeTimings();
    REQUIRE(report.size() == 5);
    CHECK(report[0].label == "test.pass");
    test::checkPassTimed(report[0]);
    const std::array<std::string_view, 4> labels{ "test.before", "test.around", "test.between", "test.after" };
    for (size_t i = 0; i < labels.size(); ++i)
    {
        const ScopeTiming& scope = report[1 + i];
        CAPTURE(i);
        CHECK(scope.label == labels[i]);
        CHECK(scope.depth == 1);
        CHECK(scope.gpuBeginMilliseconds > 0.0);
        CHECK(test::scopeWithin(test::spanOf(scope), test::spanOf(report[0])));
    }
}
