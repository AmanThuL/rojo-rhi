//----------------------------------------------------------------------------------------------------------------------
/// @file DrawIdConformanceTests.cpp
/// @brief Observes the drawId each draw of the `drawid` line's sequences reads: its own record's, and 0 when direct.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/DrawIdSequences.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kEdge = 256;
    constexpr Viewport kFull{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) };
    constexpr Rect2D kFullRect{ 0, 0, kEdge, kEdge };
    constexpr Format kFormat = Format::RGBA16Float;

    // `value` is a small whole number, which half precision holds exactly.
    uint16_t halfOf(float value)
    {
        if (value == 0.0f)
        {
            return 0;
        }
        const auto bits = std::bit_cast<uint32_t>(value);
        const auto exponent = static_cast<uint32_t>(static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15);
        return static_cast<uint16_t>((exponent << 10) | ((bits >> 13) & 0x3FFu));
    }

    // The oracle's value for a triangle of `drawId`, instance 0, from vertex 0: each identifier plus one.
    std::array<uint16_t, 4> oracleTexel(uint32_t drawId)
    {
        return { halfOf(static_cast<float>(drawId + 1)), halfOf(1.0f), halfOf(1.0f), halfOf(1.0f) };
    }

    // Every texel that differs from the cleared target with the oracle's triangles of `drawIds`, the first eight named.
    std::string differences(const std::vector<std::byte>& actual, const std::vector<uint32_t>& drawIds)
    {
        std::vector<std::array<uint16_t, 4>> expected(size_t{ kEdge } * kEdge);
        for (const uint32_t drawId : drawIds)
        {
            expected[drawId] = oracleTexel(drawId);
        }
        if (actual.size() != expected.size() * sizeof(expected[0]))
        {
            return std::format("{} bytes read back, expected {}", actual.size(), expected.size() * sizeof(expected[0]));
        }
        std::string text;
        uint32_t found = 0;
        for (size_t texel = 0; texel < expected.size(); ++texel)
        {
            if (std::memcmp(&actual[texel * sizeof(expected[0])], expected[texel].data(), sizeof(expected[0])) == 0)
            {
                continue;
            }
            if (++found <= 8)
            {
                uint64_t got = 0;
                uint64_t wanted = 0;
                std::memcpy(&got, &actual[texel * sizeof(expected[0])], sizeof(got));
                std::memcpy(&wanted, expected[texel].data(), sizeof(wanted));
                text += std::format("({}, {}): {:016x}, expected {:016x}\n", texel % kEdge, texel / kEdge, got, wanted);
            }
        }
        if (found > 0)
        {
            text += std::format("{} texels differ", found);
        }
        return text;
    }

    struct Oracle
    {
        // `blob` is the library DrawOracle compiles to today, or one an earlier release packaged.
        Oracle(test::GpuKit& created, const std::vector<std::byte>& blob) : kit(created)
        {
            library = test::requireCreated(kit.device.loadShaderLibrary(blob, "test.drawOracle"), "shader library");
            // The oracle's vertex entry reads the identifier and the fullscreen one does not; the latter's pipeline writes no
            // color, so its triangle over the whole target hides nothing.
            reading = pipeline("oracleVertexMain", "oracleFragmentMain", ColorWriteMask::All);
            quiet = pipeline("fullscreenVertexMain", "solidFragmentMain", ColorWriteMask::None);
        }

        Pipeline pipeline(std::string_view vertex, std::string_view fragment, ColorWriteMask mask) const
        {
            const std::array targets{ ColorTarget{ .format = kFormat, .writeMask = mask } };
            Result<Pipeline> made = kit.device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { library, vertex }, .fragment = { library, fragment }, .colors = targets, .label = "test.drawIdOracle" }
            );
            if (!made)
            {
                FAIL(made.error().message);
            }
            return *made;
        }

        Texture target() const
        {
            return test::requireCreated(
                kit.device.createTexture(
                    TextureDesc{ .type = TextureType::Tex2D,
                                 .format = kFormat,
                                 .extent = { kEdge, kEdge, 1 },
                                 .usage = TextureUsage::RenderTarget,
                                 .label = "test.target" }
                ),
                "texture"
            );
        }

        // One pass over `texture` drawing `sequence`, each indirect step from its own record at `records`; returns the
        // identifiers the reading draws place triangles for.
        std::vector<uint32_t> record(CommandList list, Texture texture, const test::DrawIdSequence& sequence, Buffer records, uint32_t& nextRecord) const
        {
            test::transition(list, texture, Layout::Undefined, Layout::ColorAttachment);
            const std::array colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear } };
            list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kFullRect, .label = "test.pass" });
            list.setViewport(kFull);
            list.setScissor(kFullRect);
            std::vector<uint32_t> drawn;
            for (const test::DrawIdStep& step : sequence.steps)
            {
                list.setPipeline(step.reading ? reading : quiet);
                if (step.indirect)
                {
                    list.drawIndirect(kit.device.address(records, uint64_t{ nextRecord++ } * sizeof(DrawIndirectArgs)), 1);
                }
                else
                {
                    list.draw(3);
                }
                if (step.reading)
                {
                    drawn.push_back(step.drawId);
                }
            }
            list.endRenderPass();
            test::transition(list, texture, Layout::ColorAttachment, Layout::CopySrc);
            return drawn;
        }

        test::GpuKit& kit;
        ShaderLibrary library;
        Pipeline reading;
        Pipeline quiet;
    };

    // The indirect records of `sequences`, in the order `Oracle::record` takes them.
    std::vector<DrawIndirectArgs> recordsOf(const std::vector<test::DrawIdSequence>& sequences)
    {
        std::vector<DrawIndirectArgs> records;
        for (const test::DrawIdSequence& sequence : sequences)
        {
            for (const test::DrawIdStep& step : sequence.steps)
            {
                if (step.indirect)
                {
                    records.push_back(DrawIndirectArgs{ .drawId = step.drawId, .vertexCount = 3, .instanceCount = 1 });
                }
            }
        }
        return records;
    }
    // The nine sequences one after another in one list, a pass each, then the fresh-list sequence in a list of its own;
    // each reading draw places its triangle at its own identifier's pixel, and nothing else lands.
    void checkSequences(test::GpuKit& kit, const Oracle& oracle)
    {
        const std::vector<test::DrawIdSequence> sequences = test::drawIdSequences();
        const test::DrawIdSequence fresh = test::freshListSequence();
        std::vector<test::DrawIdSequence> all = sequences;
        all.push_back(fresh);
        const std::vector<DrawIndirectArgs> records = recordsOf(all);
        const std::span<const std::byte> recordBytes = std::as_bytes(std::span(records));
        const Buffer args = kit.buffer(recordBytes.size(), Memory::Gpu, BufferUsage::IndirectArgs, recordBytes);
        std::vector<Texture> targets;
        std::vector<std::vector<uint32_t>> drawn;
        uint32_t nextRecord = 0;
        CommandList list = kit.list(QueueType::Graphics, "test.drawIdSequences");
        for (const test::DrawIdSequence& sequence : sequences)
        {
            targets.push_back(oracle.target());
            drawn.push_back(oracle.record(list, targets.back(), sequence, args, nextRecord));
        }
        CommandList freshList = kit.list(QueueType::Graphics, "test.drawIdFresh");
        targets.push_back(oracle.target());
        drawn.push_back(oracle.record(freshList, targets.back(), fresh, args, nextRecord));
        kit.run(std::array{ list, freshList });
        for (size_t i = 0; i < all.size(); ++i)
        {
            INFO(all[i].name);
            const std::string difference = differences(kit.readTexture(targets[i], TextureRegion{ .extent = { kEdge, kEdge, 1 } }, kFormat), drawn[i]);
            INFO(difference);
            CHECK(difference.empty());
        }
    }
} // namespace

TEST_CASE("each reading draw of the drawid sequences reads its own record's drawId, and 0 when direct", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit, test::shaderLibraryFile("DrawOracle"));
    checkSequences(kit, oracle);
}

TEST_CASE("the drawid sequences read the same through a library 1.0.4 packaged, with no drawid line", "[conformance]")
{
    test::requireGpu();
    const std::vector<std::byte> old = test::releasedLibraryFile("v1.0.4", "DrawOracle");
    if (old.empty())
    {
        SKIP("no library of 1.0.4 is kept for this backend");
    }
    test::GpuKit kit;
    const Oracle oracle(kit, old);
    checkSequences(kit, oracle);
}
