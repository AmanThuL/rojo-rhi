//----------------------------------------------------------------------------------------------------------------------
/// @file DrawIdTests.cpp
/// @brief Records the `drawid` line's draw sequences on every backend, with reading and non-reading pipelines, direct and indirect.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/DrawIdSequences.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

using namespace rojoRHI;
using test::PassKit;

namespace {
    constexpr Format kFormat = Format::RGBA16Float;

    Pipeline oraclePipeline(Device device, ShaderLibrary library, std::string_view vertex, std::string_view fragment)
    {
        const std::array targets{ ColorTarget{ .format = kFormat } };
        Result<Pipeline> made = device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, vertex }, .fragment = { library, fragment }, .colors = targets, .label = "test.drawIdOracle" }
        );
        if (!made)
        {
            FAIL(made.error().message);
        }
        return *made;
    }

    // Records `sequence` in one pass of `list`, each indirect step from a record of one triangle, uploaded to `list`.
    void recordSequence(PassKit& kit, CommandList list, const test::DrawIdSequence& sequence, Pipeline reading, Pipeline quiet)
    {
        std::vector<DrawIndirectArgs> draws;
        for (const test::DrawIdStep& step : sequence.steps)
        {
            if (step.indirect)
            {
                draws.push_back(DrawIndirectArgs{ .drawId = step.drawId, .vertexCount = 3, .instanceCount = 1 });
            }
        }
        const Addr records = draws.empty() ? Addr{} : list.uploadFrameData(std::as_bytes(std::span(draws)), 4);
        uint32_t next = 0;
        // Made here rather than by `kit.target`, which moves its texture inside `kit.list`: the fresh list is submitted
        // before that one, so the list that renders records the move, in every build.
        const Texture target = test::requireCreated(
            kit.device.createTexture(
                TextureDesc{
                    .format = kFormat, .extent = { PassKit::kSize, PassKit::kSize, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.drawIdTarget" }
            ),
            "target texture"
        );
        test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
        const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
        list.beginRenderPass(test::fullPass(colors));
        list.setViewport({ .width = static_cast<float>(PassKit::kSize), .height = static_cast<float>(PassKit::kSize) });
        list.setScissor({ 0, 0, PassKit::kSize, PassKit::kSize });
        for (const test::DrawIdStep& step : sequence.steps)
        {
            list.setPipeline(step.reading ? reading : quiet);
            if (step.indirect)
            {
                list.drawIndirect(records + uint64_t{ next++ } * sizeof(DrawIndirectArgs), 1);
            }
            else
            {
                list.draw(3);
            }
        }
        list.endRenderPass();
    }
} // namespace

TEST_CASE("the drawid sequences record with reading and non-reading pipelines, direct and indirect, and a fresh list", "[contract]")
{
#ifdef NDEBUG
    PassKit kit;
#else
    PassKit kit(QueueType::Graphics, true);
#endif
    const std::vector<std::byte> blob = test::shaderLibraryFile("DrawOracle");
    const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(blob, "test.drawOracle"), "library");
    const Pipeline reading = oraclePipeline(kit.device, library, "oracleVertexMain", "oracleFragmentMain");
    const Pipeline quiet = oraclePipeline(kit.device, library, "fullscreenVertexMain", "solidFragmentMain");
    for (const test::DrawIdSequence& sequence : test::drawIdSequences())
    {
        recordSequence(kit, kit.list, sequence, reading, quiet);
    }
    // The fresh-list sequence in a list of its own, which has drawn nothing before it.
    CommandList fresh = kit.device.acquireCommandList(QueueType::Graphics, "test.drawIdFresh");
    recordSequence(kit, fresh, test::freshListSequence(), reading, quiet);
    fresh.end();
    const std::array<CommandList, 1> first{ fresh };
    kit.device.queue(QueueType::Graphics).submit(first);
    kit.finish();
}

TEST_CASE("pipelines from a library 1.0.4 packaged, with no drawid line, record direct and indirect draws", "[contract]")
{
    const std::vector<std::byte> old = test::releasedLibraryFile("v1.0.4", "DrawOracle");
    if (old.empty())
    {
        SKIP("no library of 1.0.4 is kept for this backend");
    }
#ifdef NDEBUG
    PassKit kit;
#else
    PassKit kit(QueueType::Graphics, true);
#endif
    const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(old, "test.drawOracle104"), "library");
    const Pipeline reading = oraclePipeline(kit.device, library, "oracleVertexMain", "oracleFragmentMain");
    const Pipeline quiet = oraclePipeline(kit.device, library, "fullscreenVertexMain", "solidFragmentMain");
    for (const test::DrawIdSequence& sequence : test::drawIdSequences())
    {
        recordSequence(kit, kit.list, sequence, reading, quiet);
    }
    kit.finish();
}
