//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4DrawingCounterTests.cpp
/// @brief Pins the native calls per drawing operation of the Metal 4 backend, measured as the overhead note measures them.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Metal4Device.h"
#include "Metal4Recording.h"
#include "Support/Backend.h"
#include "Support/Metal4/Metal4Timing.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <span>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kLow = 100;
    constexpr uint32_t kHigh = 1000;

    constexpr uint32_t kEdge = 256;

    constexpr uint32_t kRecords = 256;

    struct Root
    {
        std::array<uint32_t, 16> words{};
    };

    struct PerOperation
    {
        uint64_t calls = 0;
        uint64_t barriers = 0;
        uint64_t encoders = 0;
    };

    using Record = std::function<void(CommandList)>;

    struct Fixture
    {
        Device device = test::requireCreated(createDevice({ .scopeTimings = true, .debugMarkers = true, .pipelineCacheData = false }), "device");
        uint32_t measures = 0;
        ShaderLibrary library;
        Pipeline pipeline;
        Pipeline culled;
        Pipeline depthPlain;
        Pipeline computeEntry;
        Texture target;
        Texture depth;
        Buffer indices;
        Buffer records;
        Buffer counts;
        Buffer onePerCount;

        Fixture()
        {
            try
            {
                const std::vector<std::byte> blob = test::standardLibrary();
                library = test::requireCreated(device.loadShaderLibrary(blob, "test.library"), "shader library");
                const std::array colors{ ColorTarget{ .format = Format::RGBA8Unorm } };
                const auto make = [&](RasterState raster, DepthStencilState depthStencil, Format depthFormat, const char* label) {
                    return test::requireCreated(
                        device.createPipeline(
                            GraphicsPipelineDesc{ .vertex = { library, "vsMain" },
                                                  .fragment = { library, "fsMain" },
                                                  .raster = raster,
                                                  .depthStencil = depthStencil,
                                                  .colors = colors,
                                                  .depthFormat = depthFormat,
                                                  .label = label }
                        ),
                        "pipeline"
                    );
                };
                pipeline = make({}, {}, Format::Undefined, "test.pipeline");
                depthPlain = make({}, {}, Format::D32Float, "test.plain");
                culled = make({ .cull = CullMode::Back }, { .depthTest = true, .depthWrite = true }, Format::D32Float, "test.culled");
                computeEntry =
                    test::requireCreated(device.createPipeline(ComputePipelineDesc{ .compute = { library, "csMain" }, .label = "test.compute" }), "pipeline");
                target = test::requireCreated(
                    device.createTexture(
                        TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
                    ),
                    "texture"
                );
                depth = test::requireCreated(
                    device.createTexture(
                        TextureDesc{ .format = Format::D32Float, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::DepthStencil, .label = "test.depth" }
                    ),
                    "texture"
                );
                const std::array<uint16_t, 3> values{ 0, 1, 2 };
                indices = test::requireCreated(
                    device.createBuffer(
                        BufferDesc{ .size = sizeof(values), .usage = BufferUsage::Index, .label = "test.indices" }, std::as_bytes(std::span(values))
                    ),
                    "buffer"
                );
                std::vector<DrawIndirectArgs> draws;
                for (uint32_t i = 0; i < kRecords; ++i)
                {
                    draws.push_back(DrawIndirectArgs{ .drawId = i, .vertexCount = 3, .instanceCount = 1 });
                }
                records = test::requireCreated(
                    device.createBuffer(
                        BufferDesc{ .size = sizeof(DrawIndirectArgs) * kRecords, .usage = BufferUsage::IndirectArgs, .label = "test.records" },
                        std::as_bytes(std::span(draws))
                    ),
                    "buffer"
                );
                const std::array<uint32_t, 1> many{ kRecords };
                counts = test::requireCreated(
                    device.createBuffer(
                        BufferDesc{ .size = sizeof(many), .usage = BufferUsage::IndirectArgs, .label = "test.counts" }, std::as_bytes(std::span(many))
                    ),
                    "buffer"
                );
                // The attachments move out of Undefined in a frame of their own, which no measure counts.
                device.beginFrame();
                CommandList list = device.acquireCommandList(QueueType::Graphics, "test.move");
                test::moveNewTexture(list, target, Layout::ColorAttachment);
                test::moveNewTexture(list, depth, Layout::DepthStencilWrite);
                list.end();
                device.queue(QueueType::Graphics).submit(std::array{ list });
                device.endFrame();
            }
            catch (...)
            {
                destroyDevice(device);
                throw;
            }
        }

        ~Fixture()
        {
            destroyDevice(device);
        }

        Fixture(const Fixture&) = delete;

        Fixture& operator=(const Fixture&) = delete;

        void beginPass(CommandList list, bool withDepth = false) const
        {
            const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
            RenderPassDesc desc{ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" };
            if (withDepth)
            {
                desc.depth = DepthAttachment{ .texture = depth, .load = LoadOp::Clear, .clearDepth = 0.0f };
            }
            list.beginRenderPass(desc);
            list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
            list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
        }

        // Returns the counters' growth from before the list is acquired to after the wait.
        Counters measure(uint32_t count, const Record& open, const std::function<void(CommandList, uint32_t)>& each, const Record& close)
        {
            // Made before the frame opens: a failed creation unwinds into ~Fixture, which destroys the device, and no frame may be open.
            const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
            device.beginFrame();
            const Counters before = device.counters();
            // A label new to every measure makes every acquisition set it, so the fixed calls of a low and a high count match.
            CommandList list = device.acquireCommandList(QueueType::Graphics, std::format("test.list.{}", measures++));
            open(list);
            for (uint32_t index = 0; index < count; ++index)
            {
                each(list, index);
            }
            close(list);
            // The pinned counts include the timestamp writes of each pass and scope.
            test::requireTimed(list);
            list.end();
            const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
            device.queue(QueueType::Graphics).submit(std::array{ list }, {}, signal);
            REQUIRE(device.wait({ fence, 1 }, UINT64_MAX));
            const Counters after = device.counters();
            device.endFrame();
            return Counters{ .nativeRecordCalls = after.nativeRecordCalls - before.nativeRecordCalls,
                             .nativeBarriers = after.nativeBarriers - before.nativeBarriers,
                             .encodersOpened = after.encodersOpened - before.encodersOpened };
        }

        // The growth per repetition, from the difference between `kLow` and `kHigh` repetitions of `each`.
        PerOperation perOperation(const Record& open, const std::function<void(CommandList, uint32_t)>& each, const Record& close)
        {
            // A list's table keeps the draw record its last recording left, so each frame slot's list records the operation
            // once first: the low and the high count then start from the same table.
            for (uint32_t slot = 0; slot < DeviceDesc{}.framesInFlight; ++slot)
            {
                measure(1, open, each, close);
            }
            const Counters low = measure(kLow, open, each, close);
            const Counters high = measure(kHigh, open, each, close);
            const auto per = [](uint64_t lowValue, uint64_t highValue) {
                const uint64_t grown = highValue - lowValue;
                REQUIRE(grown % (kHigh - kLow) == 0);
                return grown / (kHigh - kLow);
            };
            return PerOperation{ .calls = per(low.nativeRecordCalls, high.nativeRecordCalls),
                                 .barriers = per(low.nativeBarriers, high.nativeBarriers),
                                 .encoders = per(low.encodersOpened, high.encodersOpened) };
        }
    };

    TextureBarrier betweenPasses(Texture target)
    {
        return TextureBarrier{ .texture = target,
                               .srcStage = Stage::ColorAttachment,
                               .srcAccess = Access::ColorAttachmentWrite,
                               .dstStage = Stage::ColorAttachment,
                               .dstAccess = Access::ColorAttachmentRead | Access::ColorAttachmentWrite,
                               .oldLayout = Layout::ColorAttachment,
                               .newLayout = Layout::ColorAttachment };
    }

    void nothing(CommandList)
    {
    }
} // namespace

TEST_CASE("C1: pushRoot of 64 bytes then draw of 3 vertices is two native calls", "[metal4]")
{
    Fixture fixture;
    const Root root;
    const PerOperation per = fixture.perOperation(
        [&](CommandList list) {
            fixture.beginPass(list);
            list.setPipeline(fixture.pipeline);
        },
        [&](CommandList list, uint32_t) {
            list.pushRoot(root);
            list.draw(3);
        },
        [](CommandList list) { list.endRenderPass(); }
    );
    // N: setAddress and drawPrimitives; the budget is N's two plus the three calls the operation makes.
    CHECK(per.calls == 2);
    CHECK(per.calls <= 2 + 3);
    CHECK(per.barriers == 0);
    CHECK(per.encoders == 0);
}

TEST_CASE("C2: pushRoot then drawIndexed of 3 UInt16 indices is two native calls", "[metal4]")
{
    Fixture fixture;
    const Root root;
    const PerOperation per = fixture.perOperation(
        [&](CommandList list) {
            fixture.beginPass(list);
            list.setPipeline(fixture.pipeline);
        },
        [&](CommandList list, uint32_t) {
            list.pushRoot(root);
            list.drawIndexed(fixture.indices, IndexType::UInt16, 3);
        },
        [](CommandList list) { list.endRenderPass(); }
    );
    CHECK(per.calls == 2);
    CHECK(per.calls <= 2 + 3);
    CHECK(per.barriers == 0);
    CHECK(per.encoders == 0);
}

TEST_CASE("C3: setPipeline alternating between two pipelines then draw is four native calls", "[metal4]")
{
    Fixture fixture;
    const PerOperation per = fixture.perOperation(
        [&](CommandList list) { fixture.beginPass(list, true); },
        [&](CommandList list, uint32_t index) {
            list.setPipeline(index % 2 == 0 ? fixture.depthPlain : fixture.culled);
            list.draw(3);
        },
        [](CommandList list) { list.endRenderPass(); }
    );
    // N: setRenderPipelineState, setCullMode, setDepthStencilState and drawPrimitives; the budget adds the two calls.
    CHECK(per.calls == 4);
    CHECK(per.calls <= 4 + 2);
    CHECK(per.barriers == 0);
    CHECK(per.encoders == 0);
}

TEST_CASE("C4: pushRoot then dispatch of one group is two native calls", "[metal4]")
{
    Fixture fixture;
    const Root root;
    const PerOperation per = fixture.perOperation(
        [&](CommandList list) { list.setPipeline(fixture.computeEntry); },
        [&](CommandList list, uint32_t) {
            list.pushRoot(root);
            list.dispatch(1, 1, 1);
        },
        nothing
    );
    CHECK(per.calls == 2);
    CHECK(per.calls <= 2 + 3);
    CHECK(per.barriers == 0);
    CHECK(per.encoders == 0);
}

TEST_CASE("C8: a pass from barrier to endRenderPass costs the registered native calls", "[metal4]")
{
    Fixture fixture;
    const uint64_t label = test::encoderLabel(fixture.device);
    const PerOperation per = fixture.perOperation(
        nothing,
        [&](CommandList list, uint32_t index) {
            if (index > 0)
            {
                list.barrier({}, {}, std::array{ betweenPasses(fixture.target) });
            }
            fixture.beginPass(list);
            list.setPipeline(fixture.pipeline);
            list.draw(3);
            list.endRenderPass();
        },
        nothing
    );
    // The registered 13: the pass's debug group pushed and popped on the command buffer and its two timestamps on the
    // encoder, the encoder's open, label, table and consumer barrier, the pipeline, viewport, scissor, the draw and
    // endEncoding. C8's pipeline uses no reserved buffer, so R binds no table, as N's 12 binds none (chapter 07 part 2),
    // and the pipeline's winding adds one call per encoder: the pin is 13. The budget is N's 12 plus c (7), 19, a margin of 6.
    CHECK(per.calls == 12 + label);
    CHECK(per.calls <= 12 + 7);
    CHECK(per.encoders == 1);
    CHECK(per.barriers == 1);
}

TEST_CASE("C10: a counted drawIndirect of 256 records is three native calls per draw and eighteen per pass", "[metal4]")
{
    Fixture fixture;
    const uint64_t label = test::encoderLabel(fixture.device);
    const Addr records = fixture.device.address(fixture.records);
    const Addr counts = fixture.device.address(fixture.counts);
    const Record open = [&](CommandList list) {
        fixture.beginPass(list);
        list.setPipeline(fixture.pipeline);
    };
    const auto each = [&](CommandList list, uint32_t) { list.drawIndirect(records, kRecords, counts); };
    const Record close = [](CommandList list) { list.endRenderPass(); };
    const PerOperation slope = fixture.perOperation(open, each, close);
    // The setAddress of the kernel's record, its dispatch and the execute: arm E's three. The kernel table and the pipeline
    // come once per encoder.
    CHECK(slope.calls == 3);
    CHECK(slope.barriers == 0);
    CHECK(slope.encoders == 0);
    // The per-pass constant: one counted draw in each of `K` passes costs the slope plus the constant.
    const PerOperation pass = fixture.perOperation(
        nothing,
        [&](CommandList list, uint32_t index) {
            if (index > 0)
            {
                list.barrier({}, {}, std::array{ betweenPasses(fixture.target) });
            }
            open(list);
            each(list, 0);
            close(list);
        },
        nothing
    );
    INFO("the per-pass total with one draw: calls " << pass.calls << ", barriers " << pass.barriers << ", encoders " << pass.encoders);
    // Fifteen beyond the draw's three, and an encoder label each where encoders carry one: both encoders' opens and
    // ends, the pass's debug group and its two timestamps, the kernels' pipeline and table, the barrier that orders
    // the kernels before the vertex stage and the render encoder's state. The render encoder only executes, so it binds no
    // table.
    CHECK(pass.calls == slope.calls + 15 + 2 * label);
    CHECK(pass.barriers == 1);
    CHECK(pass.encoders == 2);
}

TEST_CASE("C10 at maxCount 1 with a null count is one native indirect draw per draw, with no kernel", "[metal4]")
{
    Fixture fixture;
    const uint64_t label = test::encoderLabel(fixture.device);
    const Addr records = fixture.device.address(fixture.records);
    const PerOperation slope = fixture.perOperation(
        [&](CommandList list) {
            fixture.beginPass(list);
            list.setPipeline(fixture.pipeline);
        },
        [&](CommandList list, uint32_t) { list.drawIndirect(records, 1); },
        [](CommandList list) { list.endRenderPass(); }
    );
    // The native indirect draw, as N's one: the record is bound once, at the first draw.
    CHECK(slope.calls == 1);
    CHECK(slope.barriers == 0);
    CHECK(slope.encoders == 0);
    const PerOperation pass = fixture.perOperation(
        nothing,
        [&](CommandList list, uint32_t index) {
            if (index > 0)
            {
                list.barrier({}, {}, std::array{ betweenPasses(fixture.target) });
            }
            fixture.beginPass(list);
            list.setPipeline(fixture.pipeline);
            list.drawIndirect(records, 1);
            list.endRenderPass();
        },
        nothing
    );
    INFO("the per-pass total with one draw: calls " << pass.calls << ", barriers " << pass.barriers << ", encoders " << pass.encoders);
    // A direct draw's pass: the pass's debug group and its two timestamps, the render encoder's open, label and consumer
    // barrier, the pipeline with its winding, the viewport, the scissor and endEncoding. The pipeline uses no reserved
    // buffer, so the encoder takes no table, and the table keeps the record from one pass to the next.
    CHECK(pass.calls == slope.calls + 11 + label);
    CHECK(pass.barriers == 1);
    CHECK(pass.encoders == 1);
}

TEST_CASE("a pass with later counted draws keeps one render encoder and makes the expected flush calls", "[metal4]")
{
    Fixture fixture;
    const Addr records = fixture.device.address(fixture.records);
    const Addr counts = fixture.device.address(fixture.counts);
    const auto measureFlush = [&](uint32_t maxCount, uint32_t runLength) {
        const Fence fence = test::requireCreated(fixture.device.createFence(0, "test.done"), "fence");
        fixture.device.beginFrame();
        CommandList list = fixture.device.acquireCommandList(QueueType::Graphics, "test.laterCounted");
        // The list's own counts: the device's totals take them in only once the list is submitted.
        const core::RecordCounts& recorded = CommandListImpl::of(list).core.counts;
        const core::RecordCounts passStart = recorded;
        fixture.beginPass(list);
        list.setPipeline(fixture.pipeline);
        list.draw(3);
        const core::RecordCounts before = recorded;
        for (uint32_t i = 0; i < runLength; ++i)
        {
            list.drawIndirect(records, maxCount, counts);
        }
        list.endRenderPass();
        test::requireTimed(list);
        const core::RecordCounts after = recorded;
        CHECK(after.encodersOpened - passStart.encodersOpened == 1);
        list.end();
        fixture.device.queue(QueueType::Graphics).submit(std::array{ list }, {}, std::array{ FenceValue{ fence, 1 } });
        REQUIRE(fixture.device.wait({ fence, 1 }, UINT64_MAX));
        fixture.device.endFrame();
        return PerOperation{ .calls = after.nativeRecordCalls - before.nativeRecordCalls,
                             .barriers = after.nativeBarriers - before.nativeBarriers,
                             .encoders = after.encodersOpened - before.encodersOpened };
    };
    const PerOperation single1 = measureFlush(1, 1);
    const PerOperation single64 = measureFlush(64, 1);
    const PerOperation run1 = measureFlush(1, 8);
    const PerOperation run64 = measureFlush(64, 8);
    // Flush + endRenderPass: bind table (1), setup root (1), setup pipeline (1), setup draw(s), vertex barrier (1),
    // restore pipeline (1), replayed draws, pass end timestamp (1) and popDebugGroup (1). No extra encoder opens.
    CHECK(single1.encoders == 0);
    CHECK(single1.barriers == 1);
    CHECK(single1.calls == 9);
    CHECK(run1.encoders == 0);
    CHECK(run1.barriers == 1);
    CHECK(run1.calls == 16);
    CHECK(single64.encoders == 0);
    CHECK(single64.barriers == 1);
    CHECK(single64.calls == (metal4::kCountedRecords ? 72 : 9));
    CHECK(run64.encoders == 0);
    CHECK(run64.barriers == 1);
    CHECK(run64.calls == (metal4::kCountedRecords ? 534 : 30));
}
