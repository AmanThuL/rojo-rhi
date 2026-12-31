//----------------------------------------------------------------------------------------------------------------------
/// @file DiagnosticsTests.cpp
/// @brief Tests access declarations, scope timings and capture against chapter 14.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Conformance.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"
#include "Support/ScopeSpan.h"
#include "Support/UpscaleKit.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;
using rojoRHI::test::PassKit;
using rojoRHI::test::UpscaleKit;

namespace {
    // The label is copied, so a row outlives the next beginFrame.
    struct Seen
    {
        std::string label;
        uint64_t frame;
        QueueType queue;
        uint32_t depth;
        double gpuMilliseconds;
        double gpuBeginMilliseconds;
    };

    std::vector<Seen> seenBy(Device device)
    {
        std::vector<Seen> seen;
        for (const ScopeTiming& timing : device.scopeTimings())
        {
            seen.push_back({ std::string(timing.label), timing.frame, timing.queue, timing.depth, timing.gpuMilliseconds, timing.gpuBeginMilliseconds });
        }
        return seen;
    }

    void submit(Device device, CommandList list, QueueType type = QueueType::Graphics)
    {
        list.end();
        const std::array<CommandList, 1> lists{ list };
        device.queue(type).submit(lists);
    }

    void idleFrames(Device device, uint32_t frames)
    {
        for (uint32_t i = 0; i < frames; ++i)
        {
            device.beginFrame();
            device.endFrame();
        }
    }

    constexpr uint32_t kEmptyEdge = 256;

    std::vector<std::string> g_warnings;

    void collectWarning(MessageSeverity severity, std::string_view message, void*)
    {
        if (severity == MessageSeverity::Warning)
        {
            g_warnings.emplace_back(message);
        }
    }

    // Two upscales write the same output, so a barrier lies between them (VU-rojo-sync-0021).
    void orderUpscales(CommandList list)
    {
        list.barrier(std::array<GlobalBarrier, 1>{ GlobalBarrier{ Stage::ComputeShader, Access::ShaderWrite, Stage::ComputeShader, Access::ShaderWrite } });
    }

    ResourceAccess fragmentRead(Buffer buffer)
    {
        return ResourceAccess{ .buffer = buffer, .stage = Stage::FragmentShader, .access = Access::ShaderRead };
    }
} // namespace

TEST_CASE("declareAccess before a draw is accepted on a device without validation", "[contract]")
{
    PassKit kit;
    const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite);
    kit.readyToDraw();
    const std::array<ResourceAccess, 1> accesses{ fragmentRead(buffer) };
    kit.list.declareAccess(accesses);
    kit.list.draw(3);
    kit.list.endRenderPass();
    kit.finish();
}

TEST_CASE("declareAccess calls accumulate and the next draw consumes them", "[contract]")
{
#ifdef NDEBUG
    SKIP("validation exists only in a Debug build");
#else
    PassKit kit(QueueType::Graphics, true);
    const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite);
    const Texture texture = kit.texture(Format::RGBA8Unorm, TextureUsage::Sampled | TextureUsage::Storage);
    // The declared write is judged at submission against the texture's layout and the barrier before it.
    test::transition(kit.list, texture, Layout::Undefined, Layout::ShaderWrite);
    kit.readyToDraw();
    const std::array<ResourceAccess, 1> first{ fragmentRead(buffer) };
    const std::array<ResourceAccess, 1> second{ ResourceAccess{
        .texture = texture, .stage = Stage::VertexShader, .access = Access::ShaderRead | Access::ShaderWrite } };
    kit.list.declareAccess(first);
    kit.list.declareAccess(second);
    kit.list.draw(3);
    kit.list.draw(3);
    kit.list.endRenderPass();
    kit.finish();
#endif
}

TEST_CASE("declareAccess names a compute stage for a dispatch and an empty span is a no-op", "[contract]")
{
#ifdef NDEBUG
    SKIP("validation exists only in a Debug build");
#else
    PassKit kit(QueueType::Graphics, true);
    const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite);
    kit.list.setPipeline(kit.compute());
    kit.list.declareAccess({});
    const std::array<ResourceAccess, 1> accesses{ ResourceAccess{
        .buffer = buffer, .offset = 256, .size = 512, .stage = Stage::ComputeShader, .access = Access::ShaderWrite } };
    kit.list.declareAccess(accesses);
    kit.list.dispatch(1, 1, 1);
    kit.finish();
#endif
}

TEST_CASE("declareAccess accepts a read of a Storage-only texture after its producer", "[contract]")
{
#ifdef NDEBUG
    SKIP("validation exists only in a Debug build");
#else
    PassKit kit(QueueType::Graphics, true);
    const Texture texture = kit.texture(Format::RGBA8Unorm, TextureUsage::Storage);
    test::transition(kit.list, texture, Layout::Undefined, Layout::CopyDst);
    kit.list.clearTexture(texture, {}, ClearValue{ .color = { 1, 0, 1, 1 } });
    const std::array barriers{ TextureBarrier{ .texture = texture,
                                               .srcStage = Stage::Copy,
                                               .srcAccess = Access::CopyWrite,
                                               .dstStage = Stage::ComputeShader,
                                               .dstAccess = Access::ShaderRead,
                                               .oldLayout = Layout::CopyDst,
                                               .newLayout = Layout::ShaderWrite } };
    kit.list.barrier({}, {}, barriers);
    kit.list.setPipeline(kit.compute());
    const std::array accesses{ ResourceAccess{ .texture = texture, .stage = Stage::ComputeShader, .access = Access::ShaderRead } };
    kit.list.declareAccess(accesses);
    kit.list.dispatch(1, 1, 1);
    kit.finish();
#endif
}

TEST_CASE("scopeTimings is empty until a frame has retired", "[contract]")
{
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice(DeviceDesc{ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    CHECK(device.scopeTimings().empty());
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    list.beginScope("scope");
    list.endScope();
    submit(device, list);
    device.endFrame();
    device.beginFrame();
    CHECK(device.scopeTimings().empty());
    device.endFrame();
    device.beginFrame();
    CHECK(device.scopeTimings().size() == 1);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("scopeTimings reports the scopes of the frame beginFrame waited for, parents first", "[contract]")
{
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice(DeviceDesc{ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    list.beginScope("outer");
    list.beginScope("inner");
    list.endScope();
    list.endScope();
    list.beginScope("second");
    list.endScope();
    submit(device, list);
    device.endFrame();
    idleFrames(device, 1);
    device.beginFrame();
    const std::vector<Seen> seen = seenBy(device);
    REQUIRE(seen.size() == 3);
    CHECK(seen[0].label == "outer");
    CHECK(seen[0].depth == 0);
    CHECK(seen[1].label == "inner");
    CHECK(seen[1].depth == 1);
    CHECK(seen[2].label == "second");
    CHECK(seen[2].depth == 0);
    for (const Seen& scope : seen)
    {
        CHECK(scope.frame == 1);
        CHECK(scope.queue == QueueType::Graphics);
        CHECK(scope.gpuMilliseconds >= 0.0);
    }
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("scopeTimings is empty again for the next retired frame when it had no scopes", "[contract]")
{
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice(DeviceDesc{ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    list.beginScope("scope");
    list.endScope();
    submit(device, list);
    device.endFrame();
    idleFrames(device, 1);
    device.beginFrame();
    CHECK(device.scopeTimings().size() == 1);
    device.endFrame();
    device.beginFrame();
    CHECK(device.scopeTimings().empty());
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a device that neither times nor marks scopes records nested scopes in two recordings of a pooled list, with no warning", "[contract]")
{
    Device device = test::requireCreated(createDevice(DeviceDesc{ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    // Only the recordings' warnings are collected: whatever creation logs is not this case's.
    g_warnings.clear();
    setMessageCallback(collectWarning, nullptr);
    // The slot's next frame hands the list out again, so the second recording is the same pooled list's.
    const auto record = [&] {
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        list.beginScope("outer");
        list.beginScope("inner");
        list.endScope();
        list.beginScope("");
        list.endScope();
        list.endScope();
        submit(device, list);
    };
    device.beginFrame();
    record();
    device.endFrame();
    idleFrames(device, 1);
    device.beginFrame();
    CHECK(device.scopeTimings().empty());
    record();
    device.endFrame();
    // Two frames in flight: the second recording's frame is reported by the beginFrame two frames after it.
    idleFrames(device, 1);
    device.beginFrame();
    CHECK(device.scopeTimings().empty());
    device.endFrame();
    destroyDevice(device);
    setMessageCallback(nullptr, nullptr);
    CHECK(g_warnings.empty());
}

TEST_CASE("every render pass forms a scope labeled with the pass label, defaulted when empty", "[contract]")
{
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice(DeviceDesc{ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    const Texture target = test::requireCreated(
        device.createTexture(TextureDesc{ .format = Format::RGBA8Unorm, .extent = { 8, 8, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }),
        "texture"
    );
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    // A new texture is Undefined, which a pass cannot render to where layouts are native (chapter 09).
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = target } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, 8, 8 }, .label = "named.pass" });
    list.beginScope("inside");
    list.endScope();
    list.endRenderPass();
    // The second pass loads and stores what the first stored.
    list.barrier(
        std::array<GlobalBarrier, 1>{ GlobalBarrier{
            Stage::ColorAttachment, Access::ColorAttachmentWrite, Stage::ColorAttachment, Access::ColorAttachmentRead | Access::ColorAttachmentWrite } }
    );
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, 8, 8 } });
    list.endRenderPass();
    submit(device, list);
    device.endFrame();
    idleFrames(device, 1);
    device.beginFrame();
    const std::vector<Seen> seen = seenBy(device);
    REQUIRE(seen.size() == 3);
    CHECK(seen[0].label == "named.pass");
    CHECK(seen[0].depth == 0);
    CHECK(seen[1].label == "inside");
    CHECK(seen[1].depth == 1);
    CHECK(seen[2].label == "rojorhi.pass.unnamed");
    CHECK(seen[2].depth == 0);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("an empty render pass and an empty scope outside a pass report a time, one inside a pass a time within it or none, and no warning", "[contract]")
{
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice(DeviceDesc{ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    // A cleared target of many tiles: Metal 4 left unwritten a fragment-stage timestamp on an encoder that draws nothing
    // for such a target.
    const Texture target = test::requireCreated(
        device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kEmptyEdge, kEmptyEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
        ),
        "target texture"
    );
    g_warnings.clear();
    setMessageCallback(collectWarning, nullptr);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEmptyEdge, kEmptyEdge }, .label = "empty.pass" });
    list.endRenderPass();
    list.barrier(
        std::array<GlobalBarrier, 1>{
            GlobalBarrier{ Stage::ColorAttachment, Access::ColorAttachmentWrite, Stage::ColorAttachment, Access::ColorAttachmentWrite } }
    );
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEmptyEdge, kEmptyEdge }, .label = "holding.pass" });
    list.beginScope("empty.inside");
    list.endScope();
    list.endRenderPass();
    list.beginScope("empty.outside");
    list.endScope();
    submit(device, list);
    device.endFrame();
    idleFrames(device, 1);
    device.beginFrame();
    // Chapter 14, `ScopeTiming`: a scope that records nothing is still a row, with a duration of about zero. The scope
    // inside the pass may be left untimed, which reports zero in both fields.
    const std::vector<Seen> seen = seenBy(device);
    device.endFrame();
    device.destroy(target);
    destroyDevice(device);
    setMessageCallback(nullptr, nullptr);
    REQUIRE(seen.size() == 4);
    CHECK(seen[0].label == "empty.pass");
    CHECK(seen[1].label == "holding.pass");
    CHECK(seen[2].label == "empty.inside");
    CHECK(seen[3].label == "empty.outside");
    for (const Seen& scope : seen)
    {
        CAPTURE(scope.label);
        CHECK(scope.frame == 1);
        CHECK(scope.gpuMilliseconds >= 0.0);
        // Chapter 14, `ScopeTiming`: a scope that reports a time begins above zero, and one whose timestamps were never
        // written reports zero in both fields. A backend that runs no GPU writes none.
        if (test::runsOnGpu() && scope.label != "empty.inside")
        {
            CHECK(scope.gpuBeginMilliseconds > 0.0);
        }
    }
    if (test::runsOnGpu())
    {
        const auto spanOf = [](const Seen& scope) { return test::ScopeSpan{ scope.gpuBeginMilliseconds, scope.gpuBeginMilliseconds + scope.gpuMilliseconds }; };
        test::checkScopeInPass(spanOf(seen[2]), spanOf(seen[1]));
    }
    // A non-negative duration proves nothing about an unwritten pair: the begin time above and the frame's warning, which
    // names claimed pairs the GPU never wrote, do.
    CHECK(g_warnings.empty());
}

TEST_CASE("an empty scope label is replaced by the scope default", "[contract]")
{
    test::requireScopeTimings();
    Device device = test::requireCreated(createDevice(DeviceDesc{ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    list.beginScope("");
    list.endScope();
    submit(device, list);
    device.endFrame();
    idleFrames(device, 1);
    device.beginFrame();
    const std::vector<Seen> seen = seenBy(device);
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].label == "rojorhi.scope.unnamed");
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("an upscale forms a scope named params.label, defaulted to rojorhi.upscale.unnamed", "[contract]")
{
    test::requireUpscaleCompletion();
    test::requireScopeTimings();
    UpscaleKit kit(QueueType::Graphics, UpscaleKit::defaultDesc(), false, true);
    Device device = kit.kit.device;
    kit.params.label = "named.upscale";
    kit.upscale();
    kit.nextFrame();
    kit.params.label = {};
    orderUpscales(kit.kit.list);
    kit.upscale();
    kit.nextFrame();
    kit.nextFrame();
    // Frame 4 is open: its beginFrame waited for frame 1.
    std::vector<Seen> seen = seenBy(device);
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].label == "named.upscale");
    CHECK(seen[0].frame == 1);
    CHECK(seen[0].depth == 0);
    kit.nextFrame();
    seen = seenBy(device);
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].label == "rojorhi.upscale.unnamed");
    CHECK(seen[0].frame == 2);
    // The kit's device is destroyed only by finish, and a device left alive keeps NGX's hold for the process.
    kit.kit.finish();
}

TEST_CASE("a device created without scopeTimings reports no scope after frames with scopes, passes and upscales", "[contract]")
{
    test::requireUpscaleCompletion();
    UpscaleKit kit;
    Device device = kit.kit.device;
    for (uint32_t frame = 0; frame < 4; ++frame)
    {
        kit.kit.list.beginScope("outer");
        kit.kit.list.beginScope("inner");
        kit.kit.list.endScope();
        kit.kit.list.endScope();
        kit.kit.beginSimplePass();
        kit.kit.list.beginScope("inside");
        kit.kit.list.endScope();
        kit.kit.list.endRenderPass();
        // No upscale precedes the first.
        if (frame != 0)
        {
            orderUpscales(kit.kit.list);
        }
        kit.upscale();
        kit.nextFrame();
        // From the third iteration on, this beginFrame waited for a frame that recorded scopes, passes and an upscale.
        CHECK(device.scopeTimings().empty());
    }
    kit.kit.finish();
}

TEST_CASE("beginCapture with a path either starts a capture or returns an error, and endCapture ends one", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Result<void> started = device.beginCapture("capture.trace");
    if (started.has_value())
    {
        device.endCapture();
    }
    destroyDevice(device);
}

TEST_CASE("a device that reports no capture refuses beginCapture and starts nothing", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    if (device.capabilities().capture)
    {
        destroyDevice(device);
        SKIP("this device reports capture");
    }
    const Result<void> first = device.beginCapture("rojorhi-no-capture.trace");
    REQUIRE_FALSE(first.has_value());
    CHECK(first.error().category == ErrorCategory::Unsupported);
    // Nothing started, so a second call reaches the same refusal and not VU-rojo-diag-0008.
    const Result<void> second = device.beginCapture("rojorhi-no-capture.trace");
    REQUIRE_FALSE(second.has_value());
    CHECK(second.error().category == ErrorCategory::Unsupported);
    destroyDevice(device);
}
