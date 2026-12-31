//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4IndirectTests.cpp
/// @brief Tests how Metal 4 records indirect draws: lone records natively, leading ones by kernels, later ones inside the pass.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/Recording.h"
#include "Metal4Device.h"
#include "Metal4Pipelines.h"
#include "Metal4Recording.h"
#include "Support/Backend.h"
#include "Support/GpuKit.h"
#include "Support/Metal4/Metal4Timing.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <Metal/Metal.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <set>
#include <span>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr Viewport kViewport{ .width = 16.0f, .height = 16.0f };
    constexpr Rect2D kScissor{ 0, 0, 16, 16 };

    // What a pass's render encoder calls when it opens with no barrier owed: the factory and the label when `list`'s
    // encoders carry one.
    uint64_t openCalls(CommandList list)
    {
        return 1 + test::encoderLabel(list);
    }

    // The list's table, which a pass's render encoder binds before its first draw that is not an execute.
    constexpr uint64_t kTable = 1;

    // What the compute encoder of a pass's counted draws calls when it opens with no barrier owed: the factory and the
    // label when `list`'s encoders carry one. It runs only kernels, which bind the kernel table, so it binds no list table.
    uint64_t batchOpenCalls(CommandList list)
    {
        return 1 + test::encoderLabel(list);
    }

    // A standard-library pipeline with its counter-clockwise winding, the viewport and the scissor.
    constexpr uint64_t kStateCalls = 4;

    // The begin timestamp a pass's first render encoder writes right after it opens; the kernels' encoder of counted
    // draws ahead of it writes none.
    constexpr uint64_t kPassBegin = 1;

    constexpr uint32_t kRecords = 16;

    using Kind = metal4::PrefixKind;

    const metal4::Encoders& encodersOf(CommandList list)
    {
        return CommandListImpl::of(list).encoders;
    }

    const metal4::DrawState& drawOf(CommandList list)
    {
        return CommandListImpl::of(list).draw;
    }

    // Fails the case when a scope `list` recorded holds no timestamp pair, since the pinned counts include both
    // timestamp writes.
    const core::RecordCounts& countsOf(CommandList list)
    {
        return test::timedCounts(list);
    }

    uint64_t callsOf(CommandList list)
    {
        return countsOf(list).nativeRecordCalls;
    }

    const metal4::Kernels& kernelsOf(Device device)
    {
        return DeviceImpl::of(device).kernels;
    }

    std::vector<Kind> prefixKinds(CommandList list)
    {
        std::vector<Kind> kinds;
        for (const metal4::PrefixCommand& command : drawOf(list).prefix)
        {
            kinds.push_back(command.kind);
        }
        return kinds;
    }

    uint64_t gpuAddressOf(Addr address)
    {
        return uint64_t{ address.lo } | uint64_t{ address.hi } << 32;
    }

    // The oracle's vertex entry reads drawId, so each draw under it binds the record it reads (chapter 05 part 4).
    Pipeline vertexPipeline(Device device, ShaderLibrary library)
    {
        const std::array colors{ ColorTarget{ .format = Format::RGBA8Unorm } };
        return test::requireCreated(
            device.createPipeline(
                GraphicsPipelineDesc{
                    .vertex = { library, "oracleVertexMain" }, .fragment = { library, "oracleFragmentMain" }, .colors = colors, .label = "test.pipeline" }
            ),
            "pipeline"
        );
    }

    Texture makeTarget(Device device)
    {
        return test::requireCreated(
            device.createTexture(
                TextureDesc{ .type = TextureType::Tex2D,
                             .format = Format::RGBA8Unorm,
                             .extent = { 16, 16, 1 },
                             .usage = TextureUsage::RenderTarget,
                             .label = "test.target" }
            ),
            "texture"
        );
    }

    RenderPassDesc passOf(std::span<const ColorAttachment> colors)
    {
        return RenderPassDesc{ .colors = colors, .area = { 0, 0, 16, 16 }, .label = "test.pass" };
    }

    struct Fixture
    {
        explicit Fixture(Device created) : device(created)
        {
            const std::vector<std::byte> blob = test::shaderLibraryFile("DrawOracle");
            library = test::requireCreated(device.loadShaderLibrary(blob, "test.library"), "shader library");
            pipeline = vertexPipeline(device, library);
            other = vertexPipeline(device, library);
            target = makeTarget(device);
            std::vector<DrawIndirectArgs> draws;
            std::vector<DrawIndexedIndirectArgs> indexedDraws;
            for (uint32_t i = 0; i < kRecords; ++i)
            {
                draws.push_back(DrawIndirectArgs{ .drawId = i, .vertexCount = 3, .instanceCount = 1 });
                indexedDraws.push_back(DrawIndexedIndirectArgs{ .drawId = i, .indexCount = 3, .instanceCount = 1 });
            }
            records = test::requireCreated(
                device.createBuffer(
                    BufferDesc{ .size = sizeof(DrawIndirectArgs) * kRecords, .usage = BufferUsage::IndirectArgs, .label = "test.records" },
                    std::as_bytes(std::span(draws))
                ),
                "buffer"
            );
            indexedRecords = test::requireCreated(
                device.createBuffer(
                    BufferDesc{ .size = sizeof(DrawIndexedIndirectArgs) * kRecords, .usage = BufferUsage::IndirectArgs, .label = "test.indexedRecords" },
                    std::as_bytes(std::span(indexedDraws))
                ),
                "buffer"
            );
            const std::array<uint32_t, 3> values{ 0, 1, 2 };
            indices = test::requireCreated(
                device.createBuffer(
                    BufferDesc{ .size = sizeof(values), .usage = BufferUsage::Index, .label = "test.indices" }, std::as_bytes(std::span(values))
                ),
                "buffer"
            );
            const uint32_t one = 1;
            count = test::requireCreated(
                device.createBuffer(
                    BufferDesc{ .size = sizeof(one), .usage = BufferUsage::IndirectArgs, .label = "test.count" }, std::as_bytes(std::span(&one, 1))
                ),
                "buffer"
            );
        }

        void begin(CommandList list, StoreOp store = StoreOp::Store) const
        {
            if (!targetMoved)
            {
                test::moveNewTexture(list, target, Layout::ColorAttachment);
                targetMoved = true;
            }
            const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = store } };
            list.beginRenderPass(passOf(colors));
            list.setPipeline(pipeline);
            list.setViewport(kViewport);
            list.setScissor(kScissor);
        }

        void drawIndirect(CommandList list, uint32_t maxCount = kRecords) const
        {
            list.drawIndirect(Device(device).address(records), maxCount);
        }

        void drawIndexedIndirect(CommandList list, uint32_t maxCount = kRecords) const
        {
            list.drawIndexedIndirect(indices, IndexType::UInt32, Device(device).address(indexedRecords), maxCount);
        }

        // `maxCount` 1 with a count: the writer kernel's path.
        void drawWritten(CommandList list) const
        {
            list.drawIndirect(Device(device).address(records), 1, Device(device).address(count));
        }

        void drawIndexedWritten(CommandList list) const
        {
            list.drawIndexedIndirect(indices, IndexType::UInt32, Device(device).address(indexedRecords), 1, Device(device).address(count));
        }

        Device device;
        ShaderLibrary library;
        Pipeline pipeline;
        Pipeline other;
        Texture target;
        mutable bool targetMoved = false;
        Buffer records;
        Buffer indexedRecords;
        Buffer indices;
        Buffer count;
    };

    constexpr uint32_t kOracleEdge = 256;

    // `value` is zero or a normal half-precision value held exactly.
    uint16_t halfOf(float value)
    {
        if (value == 0.0f)
        {
            return 0;
        }
        const auto bits = std::bit_cast<uint32_t>(value);
        const uint32_t sign = (bits >> 16) & 0x8000u;
        const auto exponent = static_cast<uint32_t>(static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15);
        return static_cast<uint16_t>(sign | (exponent << 10) | ((bits >> 13) & 0x3FFu));
    }

    struct OracleTarget
    {
        OracleTarget(test::GpuKit& kit, Format targetFormat) : format(targetFormat)
        {
            const std::vector<std::byte> blob = test::shaderLibraryFile("DrawOracle");
            const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(blob, "DrawOracle"), "shader library");
            const std::array colors{ ColorTarget{ .format = format } };
            pipeline = test::requireCreated(
                kit.device.createPipeline(
                    GraphicsPipelineDesc{
                        .vertex = { library, "oracleVertexMain" }, .fragment = { library, "oracleFragmentMain" }, .colors = colors, .label = "test.oracle" }
                ),
                "pipeline"
            );
            target = test::requireCreated(
                kit.device.createTexture(
                    TextureDesc{ .type = TextureType::Tex2D,
                                 .format = format,
                                 .extent = { kOracleEdge, kOracleEdge, 1 },
                                 .usage = TextureUsage::RenderTarget,
                                 .label = "test.oracleTarget" }
                ),
                "texture"
            );
        }

        void begin(CommandList list) const
        {
            test::moveNewTexture(list, target, Layout::ColorAttachment);
            const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
            list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kOracleEdge, kOracleEdge }, .label = "test.pass" });
            list.setPipeline(pipeline);
            list.setViewport(Viewport{ .width = static_cast<float>(kOracleEdge), .height = static_cast<float>(kOracleEdge) });
            list.setScissor(Rect2D{ 0, 0, kOracleEdge, kOracleEdge });
        }

        std::vector<std::byte> read(test::GpuKit& kit) const
        {
            return kit.readTexture(target, TextureRegion{ .extent = { kOracleEdge, kOracleEdge, 1 } }, format);
        }

        Format format;
        Pipeline pipeline;
        Texture target;
    };

    size_t texelsDiffering(const std::vector<std::byte>& actual, const std::vector<std::byte>& expected, size_t size)
    {
        REQUIRE(actual.size() == expected.size());
        size_t differing = 0;
        for (size_t at = 0; at < expected.size(); at += size)
        {
            differing += std::memcmp(&actual[at], &expected[at], size) != 0 ? 1 : 0;
        }
        return differing;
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
} // namespace

TEST_CASE("a counted draw before the pass's first direct draw runs its kernel ahead of the render encoder", "[metal4]")
{
    test::GpuKit kit(2, true);
    const Fixture fixture(kit.device);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    fixture.begin(list);
    fixture.drawIndirect(list);
    // The kernel runs on a compute encoder; the execute waits in the prefix, after the state recorded before it.
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::Compute);
    CHECK(encodersOf(list).kernelPipeline() == kernelsOf(kit.device).encodeDraw);
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.encodersOpened == 1);
    CHECK(prefixKinds(list) == std::vector{ Kind::Pipeline, Kind::Viewport, Kind::Scissor, Kind::Execute });
    // The render encoder owes a barrier from the kernel's dispatch stage to the vertex stage, where the execute reads.
    CHECK((encodersOf(list).barriers().pendingSource & MTL::StageDispatch) != 0);
    CHECK((encodersOf(list).barriers().pendingDestination & MTL::StageVertex) != 0);
    const uint64_t barriers = countsOf(list).nativeBarriers;
    list.draw(3);
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::Render);
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.encodersOpened == 2);
    // The render encoder's opening barrier waits for the kernel's dispatch stage.
    CHECK(counts2.nativeBarriers == barriers + 1);
    CHECK((encodersOf(list).barriers().openSource & MTL::StageDispatch) != 0);
    CHECK((encodersOf(list).barriers().openDestination & MTL::StageVertex) != 0);
    CHECK(encodersOf(list).barriers().pendingDestination == 0);
    CHECK(drawOf(list).prefix.empty());
    list.endRenderPass();
    // The execute ran in the stages its barrier covered, so nothing is owed after the pass.
    CHECK(encodersOf(list).barriers().pendingDestination == 0);
    const core::RecordCounts& counts3 = countsOf(list);
    CHECK(counts3.encodersOpened == 2);
    kit.run(std::array{ list });
}

TEST_CASE("the kernels of a pass's leading counted draws share one compute encoder", "[metal4]")
{
    test::GpuKit kit(2, true);
    const Fixture fixture(kit.device);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    fixture.begin(list);
    fixture.drawIndirect(list);
    fixture.drawIndexedIndirect(list);
    fixture.drawWritten(list);
    fixture.drawIndexedWritten(list);
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.encodersOpened == 1);
    CHECK(
        prefixKinds(list) ==
        std::vector{ Kind::Pipeline, Kind::Viewport, Kind::Scissor, Kind::Execute, Kind::Execute, Kind::DrawIndirect, Kind::IndexedIndirect }
    );
    // A pass whose only commands are counted draws opens its render encoder at its end, which replays the executes.
    list.endRenderPass();
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.encodersOpened == 2);
    CHECK(drawOf(list).prefix.empty());
    kit.run(std::array{ list });
}

TEST_CASE("a counted draw after a direct draw stays in the render pass and flushes on the next command", "[metal4]")
{
    test::GpuKit kit(2, true);
    const Fixture fixture(kit.device);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    // Store actions are written straight into the descriptor, so ending the pass sends none.
    fixture.begin(list, StoreOp::DontCare);
    list.draw(3);
    REQUIRE(encodersOf(list).kind() == metal4::EncoderKind::Render);
    const uint64_t before = callsOf(list);
    fixture.drawIndirect(list);
    // The later counted draw queues without splitting the pass or opening a compute encoder.
    CHECK(countsOf(list).nativeRecordCalls == before);
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::Render);
    CHECK(encodersOf(list).directRenderEncoder() == nullptr);
    CHECK(drawOf(list).setups.size() == 1);
    CHECK(countsOf(list).encodersOpened == 1);
    list.endRenderPass();
    const core::RecordCounts& counts2 = countsOf(list);
    // Setup root, setup pipeline, setup point draw, encoder barrier, restore pipeline, replay and the pass's end timestamp.
    const uint64_t replayCalls = metal4::kCountedRecords ? 2 * kRecords : 1;
    CHECK(counts2.nativeRecordCalls - before == 5 + replayCalls + 1);
    CHECK(counts2.nativeBarriers == 1);
    CHECK(counts2.encodersOpened == 1);
    kit.run(std::array{ list });
}

TEST_CASE("a leading counted draw and a later counted draw keep one render encoder with one vertex barrier for the later draw", "[metal4]")
{
    test::GpuKit kit(2, true);
    const Fixture fixture(kit.device);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    fixture.begin(list);
    fixture.drawIndirect(list);
    list.draw(3);
    // The render encoder waits for the leading kernel alone.
    CHECK((encodersOf(list).barriers().openSource & MTL::StageFragment) == 0);
    const uint64_t barriers = countsOf(list).nativeBarriers;
    fixture.drawIndirect(list);
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::Render);
    CHECK(encodersOf(list).directRenderEncoder() == nullptr);
    CHECK(countsOf(list).nativeBarriers == barriers);
    list.draw(3);
    // Flushing emits one encoder-level vertex barrier on the same render encoder; no fragment-to-fragment barrier runs.
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.nativeBarriers == barriers + 1);
    CHECK(counts.encodersOpened == 2);
    CHECK((encodersOf(list).barriers().openSource & MTL::StageFragment) == 0);
    CHECK((encodersOf(list).barriers().openDestination & MTL::StageFragment) == 0);
    list.endRenderPass();
    CHECK(encodersOf(list).barriers().pendingDestination == 0);
    kit.run(std::array{ list });
}

TEST_CASE("a kernel makes four calls on a new encoder, two once the encoder holds its pipeline, and its execute one", "[metal4]")
{
    test::GpuKit kit(2, true, false, true);
    const Fixture fixture(kit.device);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    fixture.begin(list);
    uint64_t before = callsOf(list);
    // The encoder's open, then the pipeline, the kernel table, the parameters and the dispatch; no timestamp.
    fixture.drawIndirect(list);
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.nativeRecordCalls - before == batchOpenCalls(list) + 4);
    // The encoder holds the pipeline and the kernel table: the parameters and the dispatch, as the native arm's two.
    before = callsOf(list);
    fixture.drawIndirect(list);
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.nativeRecordCalls - before == 2);
    // Another kernel sets its pipeline.
    before = callsOf(list);
    fixture.drawIndexedIndirect(list);
    const core::RecordCounts& counts3 = countsOf(list);
    CHECK(counts3.nativeRecordCalls - before == 3);
    before = callsOf(list);
    fixture.drawIndexedIndirect(list);
    const core::RecordCounts& counts4 = countsOf(list);
    CHECK(counts4.nativeRecordCalls - before == 2);
    // The kernels' encoder ends; the render encoder's open with its barrier, the pass's begin timestamp, the state, one
    // execute per counted draw, whose commands bind their own buffers, so the encoder binds no table, the pass's end
    // timestamp and its group.
    before = callsOf(list);
    list.endRenderPass();
    const core::RecordCounts& counts5 = countsOf(list);
    CHECK(counts5.nativeRecordCalls - before == 1 + openCalls(list) + 1 + kPassBegin + kStateCalls + 4 + 2);
    kit.run(std::array{ list });
}

TEST_CASE("maxCount 1 with a count runs the writer kernel and binds the record for one native indirect draw", "[metal4]")
{
    test::GpuKit kit(2, true, false, true);
    const Fixture fixture(kit.device);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    fixture.begin(list);
    uint64_t before = callsOf(list);
    // The encoder's open; the writer kernel waits for the run it starts to end. No timestamp and no indirect command buffer.
    fixture.drawWritten(list);
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.nativeRecordCalls - before == batchOpenCalls(list));
    CHECK(encodersOf(list).kernelPipeline() == nullptr);
    // Another writer kernel ends the run: its pipeline, the kernel table, the parameters and the dispatch.
    before = callsOf(list);
    fixture.drawIndexedWritten(list);
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.nativeRecordCalls - before == 4);
    CHECK(encodersOf(list).kernelPipeline() == kernelsOf(kit.device).writeDraw);
    CHECK(drawOf(list).icbs.slots(metal4::IcbKind::Draw) == 0);
    CHECK(drawOf(list).icbs.slots(metal4::IcbKind::Indexed) == 0);
    CHECK(prefixKinds(list) == std::vector{ Kind::Pipeline, Kind::Viewport, Kind::Scissor, Kind::DrawIndirect, Kind::IndexedIndirect });
    const metal4::PrefixIndirect& indexed = drawOf(list).prefix.back().indirect;
    CHECK(indexed.drawRecord == gpuAddressOf(kit.device.address(fixture.indexedRecords)));
    CHECK(indexed.primitive == MTL::PrimitiveTypeTriangle);
    CHECK(indexed.indexType == MTL::IndexTypeUInt32);
    CHECK(indexed.indices == gpuAddressOf(kit.device.address(fixture.indices)));
    CHECK(indexed.indexLength == 3 * sizeof(uint32_t));
    // The indexed run's pipeline, parameters and dispatch; the kernels' encoder ends; the render encoder's open with its
    // barrier, the pass's begin timestamp, the state, the table, two native indirect draws each after binding its caller's
    // record, the pass's end timestamp and its group.
    before = callsOf(list);
    list.endRenderPass();
    const core::RecordCounts& counts3 = countsOf(list);
    CHECK(counts3.nativeRecordCalls - before == 3 + 1 + openCalls(list) + 1 + kPassBegin + kStateCalls + kTable + 2 * 2 + 2);
    CHECK(drawOf(list).tableDrawRecord == gpuAddressOf(kit.device.address(fixture.indexedRecords)));
    kit.run(std::array{ list });
}

TEST_CASE("a lone record with no count is drawn natively on the render encoder with its record bound, and no kernel", "[metal4]")
{
    test::GpuKit kit(2, true);
    const Fixture fixture(kit.device);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    fixture.begin(list);
    fixture.drawIndirect(list, 1);
    // The render encoder opens for the draw: no compute encoder, no kernel, no indirect command buffer, nothing in the prefix.
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::Render);
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.encodersOpened == 1);
    CHECK(encodersOf(list).kernelPipeline() == nullptr);
    CHECK(drawOf(list).prefix.empty());
    CHECK(drawOf(list).icbs.slots(metal4::IcbKind::Draw) == 0);
    CHECK(drawOf(list).tableDrawRecord == gpuAddressOf(kit.device.address(fixture.records)));
    // The same record again is the native draw alone; another record binds it first.
    uint64_t before = callsOf(list);
    fixture.drawIndirect(list, 1);
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.nativeRecordCalls - before == 1);
    before = callsOf(list);
    fixture.drawIndexedIndirect(list, 1);
    const core::RecordCounts& counts3 = countsOf(list);
    CHECK(counts3.nativeRecordCalls - before == 2);
    CHECK(drawOf(list).tableDrawRecord == gpuAddressOf(kit.device.address(fixture.indexedRecords)));
    // A direct draw binds the zero record back, once.
    before = callsOf(list);
    list.draw(3);
    list.draw(3);
    const core::RecordCounts& counts4 = countsOf(list);
    CHECK(counts4.nativeRecordCalls - before == 1 + 2);
    CHECK(drawOf(list).tableDrawRecord == drawOf(list).zeroRecord);
    list.endRenderPass();
    const core::RecordCounts& counts5 = countsOf(list);
    CHECK(counts5.encodersOpened == 1);
    CHECK(encodersOf(list).barriers().pendingDestination == 0);
    kit.run(std::array{ list });
}

TEST_CASE("a lone record with no count after a direct draw does not split the pass", "[metal4]")
{
    test::GpuKit kit(2, true);
    const Fixture fixture(kit.device);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    fixture.begin(list, StoreOp::DontCare);
    list.draw(3);
    REQUIRE(encodersOf(list).kind() == metal4::EncoderKind::Render);
    // The record's bind and the native draw on the open render encoder: no split stores the attachment.
    const uint64_t before = callsOf(list);
    fixture.drawIndirect(list, 1);
    fixture.drawIndexedIndirect(list, 1);
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.nativeRecordCalls - before == 2 * 2);
    list.draw(3);
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::Render);
    list.endRenderPass();
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.encodersOpened == 1);
    kit.run(std::array{ list });
}

TEST_CASE("a list acquired again keeps the record its last recording left bound until its first direct draw", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const uint32_t slots = core::coreOf(device).framesInFlight();
    const Fixture fixture(device);
    // What the pass's first direct draw costs on a new list, whose table holds the zero record, and on one acquired again.
    std::optional<uint64_t> freshCalls;
    std::optional<uint64_t> againCalls;
    for (uint32_t frame = 0; frame < 2 * slots; ++frame)
    {
        CAPTURE(frame);
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.indirect");
        REQUIRE(drawOf(list).zeroRecord != 0);
        // Acquisition writes no record back, so a list acquired again holds the indirect draw's record its last recording
        // left.
        const bool fresh = drawOf(list).tableDrawRecord == drawOf(list).zeroRecord;
        fixture.begin(list);
        const uint64_t before = callsOf(list);
        list.draw(3);
        (fresh ? freshCalls : againCalls) = callsOf(list) - before;
        CHECK(drawOf(list).tableDrawRecord == drawOf(list).zeroRecord);
        fixture.drawIndirect(list, 1);
        list.endRenderPass();
        CHECK(drawOf(list).tableDrawRecord != drawOf(list).zeroRecord);
        finish(device, list);
    }
    // The direct draw binds the zero record only where the table holds another: one `setAddress` more on a list acquired
    // again.
    REQUIRE(freshCalls.has_value());
    REQUIRE(againCalls.has_value());
    CHECK(*againCalls == *freshCalls + 1);
    destroyDevice(device);
}

TEST_CASE("consecutive writer kernels of one kind run as one dispatch, and an encode kernel ends the run", "[metal4]")
{
    test::GpuKit kit(2, true, false, true);
    const Fixture fixture(kit.device);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    fixture.begin(list);
    uint64_t before = callsOf(list);
    // Each draw's parameters follow the last in the list's page, so the run grows by a thread and makes no call.
    fixture.drawWritten(list);
    fixture.drawWritten(list);
    fixture.drawWritten(list);
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.nativeRecordCalls - before == batchOpenCalls(list));
    // The encode kernel first dispatches the run (pipeline, kernel table, parameters, dispatch), then itself (pipeline,
    // parameters, dispatch).
    before = callsOf(list);
    fixture.drawIndirect(list);
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.nativeRecordCalls - before == 4 + 3);
    CHECK(encodersOf(list).kernelPipeline() == kernelsOf(kit.device).encodeDraw);
    // A writer after it starts a new run, dispatched when the kernels' encoder ends: its pipeline, parameters and dispatch.
    // The render encoder then binds the table and the writers' one caller record once, before the first of its five draws.
    fixture.drawWritten(list);
    before = callsOf(list);
    list.endRenderPass();
    const core::RecordCounts& counts3 = countsOf(list);
    CHECK(counts3.nativeRecordCalls - before == 3 + 1 + openCalls(list) + 1 + kPassBegin + kStateCalls + kTable + 1 + 5 + 2);
    CHECK(counts3.encodersOpened == 2);
    kit.run(std::array{ list });
}

TEST_CASE("an execute replays after the pipeline and state recorded before it, and a lone draw keeps the root recorded before it", "[metal4]")
{
    test::GpuKit kit(2, true);
    const Fixture fixture(kit.device);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    const std::array<std::byte, 256> zeroes{};
    const Addr first = list.uploadFrameData(zeroes, 256);
    const Addr second = list.uploadFrameData(zeroes, 256);
    const Addr third = list.uploadFrameData(zeroes, 256);
    fixture.begin(list);
    list.setRoot(first);
    fixture.drawIndirect(list);
    list.setPipeline(fixture.other);
    list.setRoot(second);
    list.setViewport(Viewport{ .width = 8.0f, .height = 8.0f });
    fixture.drawWritten(list);
    // A root recorded after the one-record draw does not reach its entry: the direct draw below writes it.
    list.setRoot(third);
    // No entry merges across an execute: each sees the root and the pipeline recorded before it.
    CHECK(prefixKinds(list) == std::vector{ Kind::Pipeline, Kind::Viewport, Kind::Scissor, Kind::Execute, Kind::Pipeline, Kind::Viewport, Kind::DrawIndirect });
    // The root is no prefix entry: the execute's parameters and the one-record draw's entry carry theirs.
    CHECK(drawOf(list).prefix[6].indirect.root == gpuAddressOf(second));
    CHECK(drawOf(list).tableRoot == 0);
    // The execute's commands bind the root recorded before it, the view and sampler tables and their own records.
    const core::ArenaPage& page = core::coreOf(list).page;
    const uint64_t range = drawOf(list).prefix[3].execute.range;
    metal4::DrawParams params{};
    std::memcpy(&params, page.host + (range - (sizeof(metal4::DrawParams) + 16) - page.address), sizeof(params));
    CHECK(params.records == gpuAddressOf(kit.device.address(fixture.records)));
    CHECK(params.root == gpuAddressOf(first));
    CHECK(params.views == DeviceImpl::of(kit.device).viewTable->gpuAddress());
    CHECK(params.samplers == DeviceImpl::of(kit.device).samplerTable->gpuAddress());
    // The execute and the one-record draw run first at the open, the latter under the second root, and the direct draw after
    // them writes the root recorded last.
    list.draw(3);
    // The replay leaves the encoder holding what was recorded last.
    CHECK(drawOf(list).held.pipeline == drawOf(list).pipeline);
    CHECK(drawOf(list).held.viewport.width == 8.0);
    CHECK(drawOf(list).tableRoot == gpuAddressOf(third));
    list.endRenderPass();
    kit.run(std::array{ list });
}

TEST_CASE("a counted draw after a scope opened in the pass stays in the encoder and flushes when the scope ends", "[metal4]")
{
    test::GpuKit kit(2, true, false, true);
    const Fixture fixture(kit.device);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    fixture.begin(list);
    list.beginScope("test.scope");
    REQUIRE(encodersOf(list).kind() == metal4::EncoderKind::Render);
    uint64_t before = callsOf(list);
    fixture.drawIndirect(list);
    // Queued inside the scope without closing the encoder or popping its group.
    CHECK(countsOf(list).nativeRecordCalls == before);
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::Render);
    CHECK(encodersOf(list).directRenderEncoder() == nullptr);
    before = callsOf(list);
    // Ending the scope flushes onto the same encoder (binding the table since no draw ran yet), then pops the group; the
    // scope writes no timestamp.
    list.endScope();
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::Render);
    const core::RecordCounts& counts2 = countsOf(list);
    const uint64_t replayCalls = metal4::kCountedRecords ? 2 * kRecords : 1;
    CHECK(counts2.nativeRecordCalls - before == kTable + 5 + replayCalls + 1);
    CHECK(counts2.nativeBarriers == 1);
    list.endRenderPass();
    const core::RecordCounts& counts3 = countsOf(list);
    CHECK(counts3.encodersOpened == 1);
    kit.run(std::array{ list });
}

TEST_CASE("ICBs are made once per list and reused when its slot comes round; a larger maxCount replaces one", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const uint32_t slots = core::coreOf(device).framesInFlight();
    const Fixture fixture(device);
    std::vector<const MTL::IndirectCommandBuffer*> first;
    for (uint32_t frame = 0; frame < 2 * slots; ++frame)
    {
        device.beginFrame();
        const Counters before = device.counters();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.indirect");
        fixture.begin(list);
        fixture.drawIndirect(list);
        fixture.drawIndirect(list);
        fixture.drawIndexedIndirect(list);
        list.endRenderPass();
        // The pinned creations include the counter heap the pass's timestamps need.
        test::requireTimed(list);
        const Counters after = device.counters();
        // A new list makes its four objects, its first frame-arena page and three indirect command buffers, and the pass's
        // timestamps the frame slot's first counter heap; a reused list and slot make none.
        CHECK(after.nativeCreateCalls - before.nativeCreateCalls == (frame < slots ? 4 + 1 + 3 + 1 : 0));
        const metal4::IcbPool& icbs = drawOf(list).icbs;
        REQUIRE(icbs.slots(metal4::IcbKind::Draw) == 2);
        REQUIRE(icbs.slots(metal4::IcbKind::Indexed) == 1);
        CHECK(icbs.capacity(metal4::IcbKind::Draw, 0) == metal4::kIcbMinimumCommands);
        if (frame < slots)
        {
            first.push_back(icbs.buffer(metal4::IcbKind::Draw, 0));
        }
        else
        {
            CHECK(icbs.buffer(metal4::IcbKind::Draw, 0) == first[frame - slots]);
        }
        finish(device, list);
    }
    // A counted draw of more records than the slot holds replaces its buffer with one of the next power of two.
    std::vector<DrawIndirectArgs> many(100, DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 });
    const Buffer manyRecords = test::requireCreated(
        device.createBuffer(
            BufferDesc{ .size = sizeof(DrawIndirectArgs) * many.size(), .usage = BufferUsage::IndirectArgs, .label = "test.many" },
            std::as_bytes(std::span(many))
        ),
        "buffer"
    );
    device.beginFrame();
    const Counters before = device.counters();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.indirect");
    fixture.begin(list);
    fixture.drawIndirect(list);
    list.drawIndirect(device.address(manyRecords), static_cast<uint32_t>(many.size()));
    list.endRenderPass();
    const Counters after = device.counters();
    CHECK(after.nativeCreateCalls - before.nativeCreateCalls == 1);
    CHECK(drawOf(list).icbs.capacity(metal4::IcbKind::Draw, 0) == metal4::kIcbMinimumCommands);
    CHECK(drawOf(list).icbs.capacity(metal4::IcbKind::Draw, 1) == 128);
    finish(device, list);
    destroyDevice(device);
}

TEST_CASE("a list's indirect command buffers join the device's residency set at submission, and a replaced one leaves it", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const uint32_t slots = core::coreOf(device).framesInFlight();
    const Fixture fixture(device);
    metal4::Residency& residency = DeviceImpl::of(device).residency;
    std::vector<const MTL::IndirectCommandBuffer*> made;
    for (uint32_t frame = 0; frame < 2 * slots; ++frame)
    {
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.indirect");
        fixture.begin(list);
        fixture.drawIndirect(list);
        // A later counted draw of the recording sends its parameters and its dispatch, and no residency set.
        const uint64_t calls = callsOf(list);
        fixture.drawIndirect(list);
        const core::RecordCounts& counts = countsOf(list);
        CHECK(counts.nativeRecordCalls - calls == 2);
        list.endRenderPass();
        const metal4::IcbPool& icbs = drawOf(list).icbs;
        REQUIRE(icbs.slots(metal4::IcbKind::Draw) == 2);
        const MTL::IndirectCommandBuffer* buffer = icbs.buffer(metal4::IcbKind::Draw, 0);
        // end commits nothing; the submission adds a new list's buffers to the device's set and commits it, once.
        const Counters before = device.counters();
        list.end();
        CHECK(device.counters().nativeHostCalls == before.nativeHostCalls);
        const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
        const Counters submitted = device.counters();
        device.queue(QueueType::Graphics).submit(std::array{ list }, {}, std::array{ FenceValue{ fence, 1 } });
        CHECK(device.counters().nativeHostCalls - submitted.nativeHostCalls == (frame < slots ? 1 : 0));
        CHECK(residency.contains(buffer));
        CHECK(residency.contains(icbs.buffer(metal4::IcbKind::Draw, 1)));
        if (frame < slots)
        {
            made.push_back(buffer);
        }
        CHECK(device.wait({ fence, 1 }, UINT64_MAX));
        device.endFrame();
    }
    // A counted draw of more records than a slot holds replaces its buffer; the replaced one leaves the set at the list's
    // next submission, its last use having retired before the list was acquired again.
    std::vector<DrawIndirectArgs> many(100, DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 });
    const Buffer manyRecords = test::requireCreated(
        device.createBuffer(
            BufferDesc{ .size = sizeof(DrawIndirectArgs) * many.size(), .usage = BufferUsage::IndirectArgs, .label = "test.many" },
            std::as_bytes(std::span(many))
        ),
        "buffer"
    );
    // The frame after the loop reuses the slot, and so the list, of the loop's first frame. The case keeps a reference to
    // the buffer that will be replaced, which the hand-over releases.
    MTL::IndirectCommandBuffer* replaced = const_cast<MTL::IndirectCommandBuffer*>(made.front())->retain();
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.indirect");
    fixture.begin(list);
    list.drawIndirect(device.address(manyRecords), static_cast<uint32_t>(many.size()));
    list.endRenderPass();
    const MTL::IndirectCommandBuffer* grown = drawOf(list).icbs.buffer(metal4::IcbKind::Draw, 0);
    REQUIRE(grown != replaced);
    list.end();
    const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
    device.queue(QueueType::Graphics).submit(std::array{ list }, {}, std::array{ FenceValue{ fence, 1 } });
    CHECK(residency.contains(grown));
    CHECK_FALSE(residency.contains(replaced));
    replaced->release();
    CHECK(device.wait({ fence, 1 }, UINT64_MAX));
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a counted draw that claims a new frame-arena page reads its kernel's parameters from that page", "[metal4]")
{
    test::GpuKit kit(2, true);
    const OracleTarget oracle(kit, Format::R32Float);
    // Each counted draw reserves 128 bytes of the list's 1 MiB page, so these claim a second page part way through. Each draws
    // its own drawId into its own pixel; one that read its parameters at the old page's address would draw another's.
    constexpr uint32_t kDraws = 12000;
    const uint32_t one = 1;
    const Buffer count = kit.buffer(sizeof(one), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&one, 1)));
    std::vector<DrawIndirectArgs> records;
    for (uint32_t i = 0; i < kDraws; ++i)
    {
        records.push_back(DrawIndirectArgs{ .drawId = i, .vertexCount = 3, .instanceCount = 1 });
    }
    const Buffer args = kit.buffer(sizeof(DrawIndirectArgs) * kDraws, Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(records)));
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    oracle.begin(list);
    std::set<uint64_t> pages;
    for (uint32_t i = 0; i < kDraws; ++i)
    {
        list.drawIndirect(kit.device.address(args, uint64_t{ i } * sizeof(DrawIndirectArgs)), 1, kit.device.address(count));
        pages.insert(core::coreOf(list).page.buffer.bits);
    }
    REQUIRE(pages.size() >= 2);
    list.endRenderPass();
    test::transition(list, oracle.target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    std::vector<float> expected(size_t{ kOracleEdge } * kOracleEdge, 0.0f);
    for (uint32_t i = 0; i < kDraws; ++i)
    {
        expected[i] = static_cast<float>(i + 1);
    }
    const std::span<const std::byte> bytes = std::as_bytes(std::span(expected));
    const std::vector<std::byte> actual = oracle.read(kit);
    const size_t differing = texelsDiffering(actual, { bytes.begin(), bytes.end() }, sizeof(float));
    CHECK(differing == 0);
}

TEST_CASE("counted indexed draws read the index buffer each names", "[metal4]")
{
    test::GpuKit kit(2, true);
    const OracleTarget oracle(kit, Format::RGBA16Float);
    // From index 0, the first buffer draws vertices 0 to 2; from index 3, the second draws vertices 3 to 5. Either read at the
    // other's address draws a degenerate triangle, or nothing, so a stale address loses its pixels.
    const std::array<uint16_t, 3> first{ 0, 1, 2 };
    const std::array<uint16_t, 6> second{ 9, 9, 9, 3, 4, 5 };
    const Buffer firstIndices = kit.buffer(sizeof(first), Memory::Gpu, BufferUsage::Index, std::as_bytes(std::span(first)));
    const Buffer secondIndices = kit.buffer(sizeof(second), Memory::Gpu, BufferUsage::Index, std::as_bytes(std::span(second)));
    const auto recordsOf = [&kit](uint32_t firstDrawId, uint32_t count, uint32_t firstIndex) {
        std::vector<DrawIndexedIndirectArgs> records;
        for (uint32_t i = 0; i < count; ++i)
        {
            records.push_back(DrawIndexedIndirectArgs{ .drawId = firstDrawId + i, .indexCount = 3, .instanceCount = 1, .firstIndex = firstIndex });
        }
        return kit.buffer(sizeof(DrawIndexedIndirectArgs) * count, Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(records)));
    };
    const Buffer loneFirst = recordsOf(0, 1, 0);
    const Buffer loneSecond = recordsOf(1, 1, 3);
    const Buffer manySecond = recordsOf(6, 4, 3);
    const Buffer manyFirst = recordsOf(2, 4, 0);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    oracle.begin(list);
    // The native path of a lone record, then the indirect command buffer's: each changes the index buffer once and keeps it
    // once.
    list.drawIndexedIndirect(firstIndices, IndexType::UInt16, kit.device.address(loneFirst), 1);
    list.drawIndexedIndirect(secondIndices, IndexType::UInt16, kit.device.address(loneSecond), 1);
    list.drawIndexedIndirect(secondIndices, IndexType::UInt16, kit.device.address(manySecond), 4);
    list.drawIndexedIndirect(firstIndices, IndexType::UInt16, kit.device.address(manyFirst), 4);
    list.endRenderPass();
    test::transition(list, oracle.target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    // The oracle writes drawId + 1, instance + 1 and the triangle's first vertex + 1.
    std::vector<uint16_t> expected(size_t{ kOracleEdge } * kOracleEdge * 4, 0);
    const auto set = [&expected](uint32_t drawId, uint32_t base) {
        const std::array<uint16_t, 4> texel{ halfOf(static_cast<float>(drawId + 1)), halfOf(1.0f), halfOf(static_cast<float>(base + 1)), halfOf(1.0f) };
        std::memcpy(&expected[size_t{ drawId } * 4], texel.data(), sizeof(texel));
    };
    set(0, 0);
    set(1, 3);
    for (uint32_t i = 0; i < 4; ++i)
    {
        set(2 + i, 0);
        set(6 + i, 3);
    }
    const std::span<const std::byte> bytes = std::as_bytes(std::span(expected));
    const std::vector<std::byte> actual = oracle.read(kit);
    const size_t differing = texelsDiffering(actual, { bytes.begin(), bytes.end() }, 4 * sizeof(uint16_t));
    CHECK(differing == 0);
}
