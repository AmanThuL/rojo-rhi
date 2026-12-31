//----------------------------------------------------------------------------------------------------------------------
/// @file AbiGraphicsConformanceTests.cpp
/// @brief Runs the vertex and fragment halves of the shader ABI conformance shaders on a GPU and checks what they observed.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    ShaderLibrary loadLibrary(Device device, std::string_view name)
    {
        const std::vector<std::byte> blob = test::shaderLibraryFile(name);
        return test::requireCreated(device.loadShaderLibrary(blob, name), "shader library");
    }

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

    // The entry stores one `uint4` per vertex; vertex v of instance i lands at i * verticesPerInstance + v - lowestVertex,
    // lowestVertex being the smallest vertexIndex the draw yields. A draw's region starts
    // (drawId - lowestDraw) * verticesPerDraw cells further on, and a draw outside the drawCount regions stores nothing;
    // a verticesPerDraw of 0 puts every draw in one region, unchecked.
    struct alignas(16) VertexRoot
    {
        Addr output;
        uint32_t lowestVertex;
        uint32_t verticesPerInstance;
        uint32_t lowestDraw = 0;
        uint32_t verticesPerDraw = 0;
        uint32_t drawCount = 0;
        uint32_t pad = 0;
    };
    static_assert(sizeof(VertexRoot) == 32);

    struct FragmentRoot
    {
        uint32_t view;
        uint32_t sampler;
        uint32_t pad0;
        uint32_t pad1;
    };
} // namespace

TEST_CASE("AbiVertex stores vertexIndex, a zero-based instanceIndex and drawId 0 for draw and drawIndexed", "[conformance]")
{
    test::requireGpu();
    const bool indexed = GENERATE(false, true);
    CAPTURE(indexed);
    constexpr uint32_t kFirstVertex = 5;
    constexpr uint32_t kVertices = 3;
    constexpr uint32_t kInstances = 2;
    test::GpuKit kit;
    test::requireVertexStageWrites(kit.device);
    const ShaderLibrary library = loadLibrary(kit.device, "AbiVertex");
    // No fragment entry and no depth format: the pipeline does not rasterize, so only the stores are observable.
    const std::array targets{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vertexMain" }, .colors = targets, .label = "test.abiVertex" }), "pipeline"
    );
    const Texture target = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
        ),
        "target texture"
    );
    constexpr uint64_t kOutputBytes = uint64_t{ kVertices } * kInstances * 4 * sizeof(uint32_t);
    const Buffer output = kit.buffer(kOutputBytes, Memory::Gpu, BufferUsage::ShaderWrite);
    // Read from index 1, the indices name the vertices 2, 0 and 1: vertexIndex excludes baseVertex, as it excludes
    // firstVertex from the vertices 0 to 2 of the non-indexed draw.
    const std::array<uint16_t, 4> indices{ 9, 2, 0, 1 };
    const Buffer indexBuffer = kit.buffer(sizeof(indices), Memory::Gpu, BufferUsage::Index, std::as_bytes(std::span(indices)));
    CommandList list = kit.list(QueueType::Graphics, "test.abiVertex");
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, 4, 4 }, .label = "test.pass" });
    list.setPipeline(pipeline);
    list.setViewport(Viewport{ .width = 4.0f, .height = 4.0f });
    list.setScissor(Rect2D{ 0, 0, 4, 4 });
    list.pushRoot(VertexRoot{ kit.device.address(output), 0, kVertices });
    if (indexed)
    {
        list.drawIndexed(indexBuffer, IndexType::UInt16, kVertices, kInstances, 1, static_cast<int32_t>(kFirstVertex), 7);
    }
    else
    {
        list.draw(kVertices, kInstances, kFirstVertex, 7);
    }
    list.endRenderPass();
    kit.run(std::array{ list });
    const std::vector<std::byte> bytes = kit.readBuffer(output);
    REQUIRE(bytes.size() == kOutputBytes);
    std::vector<uint32_t> observed(bytes.size() / sizeof(uint32_t));
    std::memcpy(observed.data(), bytes.data(), bytes.size());
    std::vector<uint32_t> expected;
    for (uint32_t instance = 0; instance < kInstances; ++instance)
    {
        for (uint32_t vertex = 0; vertex < kVertices; ++vertex)
        {
            expected.insert(expected.end(), { vertex, instance, 0u, 0u });
        }
    }
    CHECK(observed == expected);
}

TEST_CASE("AbiFragment samples a view and adds drawId 0 through the oracle vertex", "[conformance]")
{
    test::requireGpu();
    constexpr uint32_t kEdge = 256;
    test::GpuKit kit;
    const ShaderLibrary oracle = loadLibrary(kit.device, "DrawOracle");
    const ShaderLibrary fragment = loadLibrary(kit.device, "AbiFragment");
    const std::array targets{ ColorTarget{ .format = Format::RGBA16Float } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { oracle, "oracleVertexMain" }, .fragment = { fragment, "fragmentMain" }, .colors = targets, .label = "test.abiFragment" }
        ),
        "pipeline"
    );
    const std::array<uint16_t, 4> texel{ halfOf(0.25f), halfOf(0.5f), halfOf(0.75f), halfOf(1.0f) };
    const std::array data{ TextureData{ std::as_bytes(std::span(texel)), sizeof(texel), 0 } };
    const Texture sampled = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::RGBA16Float, .extent = { 1, 1, 1 }, .usage = TextureUsage::Sampled, .label = "test.texel" }, data
        ),
        "sampled texture"
    );
    const ViewIndex view = test::requireCreated(kit.device.createView(sampled, {}), "view");
    const SamplerIndex sampler = test::requireCreated(
        kit.device.createSampler(SamplerDesc{ .filter = SamplerFilter::Nearest, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge }),
        "sampler"
    );
    const Texture target = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::RGBA16Float, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
        ),
        "target texture"
    );
    CommandList list = kit.list(QueueType::Graphics, "test.abiFragment");
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
    list.setPipeline(pipeline);
    list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
    list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
    list.pushRoot(FragmentRoot{ static_cast<uint32_t>(view), static_cast<uint32_t>(sampler), 0, 0 });
    // Two instances: the oracle places them 64 rows apart, both with drawId 0.
    list.draw(3, 2);
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::vector<std::byte> bytes = kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, Format::RGBA16Float);
    std::vector<uint16_t> observed(bytes.size() / sizeof(uint16_t));
    std::memcpy(observed.data(), bytes.data(), bytes.size());
    std::vector<uint16_t> expected(size_t{ kEdge } * kEdge * 4, 0);
    for (const uint32_t row : { 0u, 64u })
    {
        std::memcpy(&expected[size_t{ row } * kEdge * 4], texel.data(), sizeof(texel));
    }
    uint32_t wrong = 0;
    for (size_t i = 0; i < expected.size(); ++i)
    {
        wrong += observed[i] != expected[i] ? 1 : 0;
    }
    CHECK(observed[0] == texel[0]);
    CHECK(observed[size_t{ 64 } * kEdge * 4] == texel[0]);
    CHECK(wrong == 0);
}

TEST_CASE("AbiVertex reads the record's drawId through drawIndirect, firstInstance invisible", "[conformance]")
{
    test::requireGpu();
    const bool indexed = GENERATE(false, true);
    // On Metal 4 a maxCount of 1 with a null count is a native indirect draw of the bound record, and with a count the writer
    // kernel's native record; above 1 the indirect command buffer's commands bind their records, with the count of 1 or
    // none.
    const uint32_t wanted = GENERATE(1u, 4u);
    const bool counted = GENERATE(false, true);
    test::GpuKit kit;
    test::requireVertexStageWrites(kit.device);
    if (counted)
    {
        test::requireIndirectDrawCount(kit.device);
    }
    const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
    CAPTURE(indexed, maxCount, counted);
    constexpr uint32_t kFirstVertex = 5;
    constexpr uint32_t kVertices = 3;
    constexpr uint32_t kDrawId = 42;
    // Each record has a drawId and an instance count of its own, and the drawIds descend, so a record that reads another's
    // drawId, or one counted up from the first, does not fill a region as expected.
    const auto drawIdOf = [maxCount](uint32_t record) { return kDrawId + maxCount - 1 - record; };
    const auto instancesOf = [](uint32_t record) { return 2 + record; };
    const ShaderLibrary library = loadLibrary(kit.device, "AbiVertex");
    const std::array targets{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vertexMain" }, .colors = targets, .label = "test.abiVertex" }), "pipeline"
    );
    const Texture target = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
        ),
        "target texture"
    );
    // A region for each drawId, sized for the most instances, since two draws' stores to one cell are unordered within a pass.
    // Cells no draw stores to keep the sentinel the buffer starts with.
    using Cell = std::array<uint32_t, 4>;
    constexpr uint32_t kSentinel = 0xDEADBEEFu;
    const uint32_t drawCells = kVertices * instancesOf(maxCount - 1);
    const std::vector<Cell> untouched(size_t{ maxCount } * drawCells, Cell{ kSentinel, kSentinel, kSentinel, kSentinel });
    const uint64_t outputBytes = untouched.size() * sizeof(Cell);
    const Buffer output = kit.buffer(outputBytes, Memory::Gpu, BufferUsage::ShaderWrite, std::as_bytes(std::span(untouched)));
    // Read from index 1 with baseVertex -5, which vertexIndex excludes, the indices name the vertices 12, 10 and 11; the
    // non-indexed draw names 0 to 2 whatever its firstVertex.
    const std::array<uint16_t, 4> indices{ 0, 12, 10, 11 };
    const Buffer indexBuffer = kit.buffer(sizeof(indices), Memory::Gpu, BufferUsage::Index, std::as_bytes(std::span(indices)));
    // The count stops after the first record.
    std::vector<std::byte> records;
    for (uint32_t i = 0; i < maxCount; ++i)
    {
        if (indexed)
        {
            const DrawIndexedIndirectArgs record{
                .drawId = drawIdOf(i), .indexCount = kVertices, .instanceCount = instancesOf(i), .firstIndex = 1, .baseVertex = -5, .firstInstance = 7
            };
            const auto* first = reinterpret_cast<const std::byte*>(&record);
            records.insert(records.end(), first, first + sizeof(record));
        }
        else
        {
            const DrawIndirectArgs record{
                .drawId = drawIdOf(i), .vertexCount = kVertices, .instanceCount = instancesOf(i), .firstVertex = kFirstVertex, .firstInstance = 7
            };
            const auto* first = reinterpret_cast<const std::byte*>(&record);
            records.insert(records.end(), first, first + sizeof(record));
        }
    }
    const Buffer args = kit.buffer(records.size(), Memory::Gpu, BufferUsage::IndirectArgs, records);
    const uint32_t one = 1;
    const Buffer count = kit.buffer(sizeof(one), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&one, 1)));
    const Addr countAddress = counted ? kit.device.address(count) : Addr{};
    CommandList list = kit.list(QueueType::Graphics, "test.abiVertex");
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, 4, 4 }, .label = "test.pass" });
    list.setPipeline(pipeline);
    list.setViewport(Viewport{ .width = 4.0f, .height = 4.0f });
    list.setScissor(Rect2D{ 0, 0, 4, 4 });
    const uint32_t lowestVertex = indexed ? 10u : 0u;
    list.pushRoot(VertexRoot{ kit.device.address(output), lowestVertex, kVertices, kDrawId, drawCells, maxCount });
    if (indexed)
    {
        list.drawIndexedIndirect(indexBuffer, IndexType::UInt16, kit.device.address(args), maxCount, countAddress);
    }
    else
    {
        list.drawIndirect(kit.device.address(args), maxCount, countAddress);
    }
    list.endRenderPass();
    kit.run(std::array{ list });
    const std::vector<std::byte> bytes = kit.readBuffer(output);
    REQUIRE(bytes.size() == outputBytes);
    std::vector<Cell> observed(untouched.size());
    std::memcpy(observed.data(), bytes.data(), bytes.size());
    std::vector<Cell> expected = untouched;
    const uint32_t drawn = counted ? 1 : maxCount;
    for (uint32_t record = 0; record < drawn; ++record)
    {
        const size_t region = size_t{ drawIdOf(record) - kDrawId } * drawCells;
        for (uint32_t instance = 0; instance < instancesOf(record); ++instance)
        {
            for (uint32_t vertex = 0; vertex < kVertices; ++vertex)
            {
                expected[region + size_t{ instance } * kVertices + vertex] = { lowestVertex + vertex, instance, drawIdOf(record), 0u };
            }
        }
    }
    CHECK(observed == expected);
}

TEST_CASE("AbiFragment adds the record's drawId", "[conformance]")
{
    test::requireGpu();
    const uint32_t wanted = GENERATE(1u, 4u);
    constexpr uint32_t kEdge = 256;
    constexpr uint32_t kDrawId = 3;
    test::GpuKit kit;
    const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
    CAPTURE(maxCount);
    const ShaderLibrary oracle = loadLibrary(kit.device, "DrawOracle");
    const ShaderLibrary fragment = loadLibrary(kit.device, "AbiFragment");
    const std::array targets{ ColorTarget{ .format = Format::RGBA16Float } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { oracle, "oracleVertexMain" }, .fragment = { fragment, "fragmentMain" }, .colors = targets, .label = "test.abiFragment" }
        ),
        "pipeline"
    );
    const std::array<uint16_t, 4> texel{ halfOf(0.25f), halfOf(0.5f), halfOf(0.75f), halfOf(1.0f) };
    const std::array data{ TextureData{ std::as_bytes(std::span(texel)), sizeof(texel), 0 } };
    const Texture sampled = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::RGBA16Float, .extent = { 1, 1, 1 }, .usage = TextureUsage::Sampled, .label = "test.texel" }, data
        ),
        "sampled texture"
    );
    const ViewIndex view = test::requireCreated(kit.device.createView(sampled, {}), "view");
    const SamplerIndex sampler = test::requireCreated(
        kit.device.createSampler(SamplerDesc{ .filter = SamplerFilter::Nearest, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge }),
        "sampler"
    );
    const Texture target = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::RGBA16Float, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
        ),
        "target texture"
    );
    // Two instances of one record: the oracle places them 64 rows apart in the drawId's column.
    const std::vector<DrawIndirectArgs> records(maxCount, DrawIndirectArgs{ .drawId = kDrawId, .vertexCount = 3, .instanceCount = 2, .firstInstance = 9 });
    const Buffer args = kit.buffer(records.size() * sizeof(DrawIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(records)));
    const uint32_t one = 1;
    const Buffer count = kit.buffer(sizeof(one), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&one, 1)));
    CommandList list = kit.list(QueueType::Graphics, "test.abiFragment");
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
    list.setPipeline(pipeline);
    list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
    list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
    list.pushRoot(FragmentRoot{ static_cast<uint32_t>(view), static_cast<uint32_t>(sampler), 0, 0 });
    // With a count above 1 where the device takes one; the records are alike, so the image is the same without.
    const Addr counted = maxCount == 1 ? Addr{} : test::countWhereSupported(kit.device, kit.device.address(count));
    list.drawIndirect(kit.device.address(args), maxCount, counted);
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::vector<std::byte> bytes = kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, Format::RGBA16Float);
    std::vector<uint16_t> observed(bytes.size() / sizeof(uint16_t));
    std::memcpy(observed.data(), bytes.data(), bytes.size());
    std::vector<uint16_t> expected(size_t{ kEdge } * kEdge * 4, 0);
    const std::array<uint16_t, 4> drawn{ halfOf(0.25f + static_cast<float>(kDrawId)), texel[1], texel[2], texel[3] };
    for (const uint32_t row : { 0u, 64u })
    {
        std::memcpy(&expected[(size_t{ row } * kEdge + kDrawId) * 4], drawn.data(), sizeof(drawn));
    }
    uint32_t wrong = 0;
    for (size_t i = 0; i < expected.size(); ++i)
    {
        wrong += observed[i] != expected[i] ? 1 : 0;
    }
    CHECK(observed[size_t{ kDrawId } * 4] == drawn[0]);
    CHECK(observed[(size_t{ 64 } * kEdge + kDrawId) * 4] == drawn[0]);
    CHECK(wrong == 0);
}

TEST_CASE("AbiMesh's portable mesh entry covers exactly the pixels of the draws' identifiers", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireMeshShading(kit.device);
    // The direct draw runs on every such device; the indirect forms only where the device reports meshTasksIndirect.
    const bool indirect = kit.device.capabilities().meshTasksIndirect;
    constexpr uint32_t kEdge = 16;
    const ShaderLibrary library = loadLibrary(kit.device, "AbiMesh");
    const std::array targets{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .task = { library, "taskMain" },
                                  .mesh = { library, "meshPortableMain" },
                                  .fragment = { library, "fragmentMain" },
                                  .colors = targets,
                                  .label = "test.abiMeshPortable" }
        ),
        "pipeline"
    );
    // Groups beyond the first carry the same identifier, so they cover the same pixel: a draw shows as one pixel. The
    // fifth record, alone, is pixel (5, 2), so a decode that kept only the row would show.
    const std::array<DrawMeshTasksIndirectArgs, 5> records{
        DrawMeshTasksIndirectArgs{ .drawId = 3, .x = 1, .y = 1, .z = 1 },  DrawMeshTasksIndirectArgs{ .drawId = 5, .x = 2, .y = 1, .z = 1 },
        DrawMeshTasksIndirectArgs{ .drawId = 7, .x = 1, .y = 2, .z = 1 },  DrawMeshTasksIndirectArgs{ .drawId = 9, .x = 1, .y = 1, .z = 2 },
        DrawMeshTasksIndirectArgs{ .drawId = 37, .x = 1, .y = 1, .z = 1 },
    };
    const Buffer args = kit.buffer(sizeof(records), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(records)));
    const uint32_t three = 3;
    const Buffer count = kit.buffer(sizeof(three), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&three, 1)));
    enum class Form : uint8_t
    {
        Direct,
        Indirect,
        Counted,
        LoneIndirect,
        LoneCounted,
    };
    struct Case
    {
        Form form;
        std::string_view name;
        std::vector<uint32_t> covered;
    };
    std::vector<Case> cases{ Case{ Form::Direct, "direct", { 0 } } };
    if (indirect)
    {
        cases.push_back(Case{ Form::Indirect, "indirect", { 3, 5, 7, 9 } });
        cases.push_back(Case{ Form::Counted, "counted", { 3, 5, 7 } });
        cases.push_back(Case{ Form::LoneIndirect, "a lone record", { 37 } });
        cases.push_back(Case{ Form::LoneCounted, "a lone counted record", { 37 } });
    }
    const Addr lone = kit.device.address(args, 4 * sizeof(DrawMeshTasksIndirectArgs));
    std::vector<Texture> drawn;
    CommandList list = kit.list(QueueType::Graphics, "test.abiMeshPortable");
    for (const Case& form : cases)
    {
        const Texture target = test::requireCreated(
            kit.device.createTexture(
                TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
            ),
            "target texture"
        );
        drawn.push_back(target);
        const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
        test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
        list.setPipeline(pipeline);
        list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
        list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
        switch (form.form)
        {
        case Form::Direct: list.drawMeshTasks(2, 1, 1); break;
        case Form::Indirect: list.drawMeshTasksIndirect(kit.device.address(args), 4); break;
        case Form::Counted: list.drawMeshTasksIndirect(kit.device.address(args), 4, kit.device.address(count)); break;
        case Form::LoneIndirect: list.drawMeshTasksIndirect(lone, 1); break;
        case Form::LoneCounted: list.drawMeshTasksIndirect(lone, 1, kit.device.address(count)); break;
        }
        list.endRenderPass();
        test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    }
    kit.run(std::array{ list });
    for (size_t i = 0; i < cases.size(); ++i)
    {
        const Case& form = cases[i];
        INFO(form.name);
        const std::vector<std::byte> bytes = kit.readTexture(drawn[i], TextureRegion{ .extent = { kEdge, kEdge, 1 } }, Format::RGBA8Unorm);
        REQUIRE(bytes.size() == size_t{ kEdge } * kEdge * 4);
        std::vector<uint32_t> covered;
        uint32_t partial = 0;
        for (uint32_t pixel = 0; pixel < kEdge * kEdge; ++pixel)
        {
            uint32_t value = 0;
            std::memcpy(&value, &bytes[size_t{ pixel } * 4], sizeof(value));
            if (value == 0xFFFFFFFFu)
            {
                covered.push_back(pixel);
            }
            else if (value != 0)
            {
                ++partial;
            }
        }
        CHECK(covered == form.covered);
        CHECK(partial == 0);
    }
}

TEST_CASE("AbiMesh's deprecated mesh entry runs directly and indirectly under the validation layer", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    if (!kit.device.capabilities().meshTasksIndirect)
    {
        SKIP("the device does not report meshTasksIndirect, so drawMeshTasksIndirect cannot be recorded");
    }
    const ShaderLibrary library = loadLibrary(kit.device, "AbiMesh");
    // `meshMain` calls `rojoRHI::drawId` under a task stage, a deprecated form; portable shaders call it in the task
    // stage and pass it in the payload. On Vulkan the case checks the refusal chapter 05 specifies. Elsewhere the form
    // runs with rasterization off (no fragment entry or depth format), and the case checks that the draws complete
    // without validation errors.
    const std::array targets{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Result<Pipeline> created = kit.device.createPipeline(
        GraphicsPipelineDesc{ .task = { library, "taskMain" }, .mesh = { library, "meshMain" }, .colors = targets, .label = "test.abiMesh" }
    );
#if defined(ROJORHI_TEST_BACKEND_VULKAN)
    REQUIRE(!created.has_value());
    const Error& error = created.error();
    INFO(error.message);
    CHECK(error.category == ErrorCategory::Unsupported);
    CHECK(error.message.contains("rojoRHI::drawId()"));
    CHECK(error.message.contains("call it in the task entry \"taskMain\""));
    return;
#else
    if (!created)
    {
        const Error& error = created.error();
        INFO("pipeline creation failed with error category " << static_cast<int>(error.category) << " and message " << error.message);
        REQUIRE(created.has_value());
    }
    const Pipeline pipeline = *created;
    const Texture target = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
        ),
        "target texture"
    );
    const std::array<DrawMeshTasksIndirectArgs, 4> records{
        DrawMeshTasksIndirectArgs{ .drawId = 3, .x = 1, .y = 1, .z = 1 },
        DrawMeshTasksIndirectArgs{ .drawId = 5, .x = 2, .y = 1, .z = 1 },
        DrawMeshTasksIndirectArgs{ .drawId = 7, .x = 1, .y = 2, .z = 1 },
        DrawMeshTasksIndirectArgs{ .drawId = 9, .x = 1, .y = 1, .z = 2 },
    };
    const Buffer args = kit.buffer(sizeof(records), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(records)));
    const uint32_t three = 3;
    const Buffer count = kit.buffer(sizeof(three), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&three, 1)));
    CommandList list = kit.list(QueueType::Graphics, "test.abiMesh");
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, 4, 4 }, .label = "test.pass" });
    list.setPipeline(pipeline);
    list.setViewport(Viewport{ .width = 4.0f, .height = 4.0f });
    list.setScissor(Rect2D{ 0, 0, 4, 4 });
    // A batch and the writer kernel ahead of the render encoder, then a direct draw, a lone record, and a batch that runs
    // inside the pass.
    list.drawMeshTasksIndirect(kit.device.address(args), 4, kit.device.address(count));
    list.drawMeshTasksIndirect(kit.device.address(args), 1, kit.device.address(count));
    list.drawMeshTasks(2, 1, 1);
    list.drawMeshTasksIndirect(kit.device.address(args, sizeof(DrawMeshTasksIndirectArgs)), 1);
    list.drawMeshTasksIndirect(kit.device.address(args), 4);
    list.endRenderPass();
    list.end();
    const Fence fence = test::requireCreated(kit.device.createFence(0, "test.abiMesh"), "fence");
    kit.device.queue(QueueType::Graphics).submit(std::array{ list }, {}, std::array{ FenceValue{ fence, 1 } });
    CHECK(kit.device.wait({ fence, 1 }, UINT64_MAX));
#endif
}
