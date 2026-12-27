//----------------------------------------------------------------------------------------------------------------------
/// @file WaveConformanceTests.cpp
/// @brief Observes the lane count and lane index of each compute entry of a file of two on a GPU, through the wave oracle.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kGroupThreads = 64;
    constexpr uint32_t kGroups = 4;
    constexpr uint32_t kThreads = kGroups * kGroupThreads;

    struct WaveRoot
    {
        Addr output;
    };

    // What one thread stored: its wave's lane count, its lane index, the global index of its wave's first lane and
    // whether it is that lane.
    struct Lane
    {
        uint32_t count;
        uint32_t index;
        uint32_t first;
        uint32_t isFirst;
    };
} // namespace

TEST_CASE("each compute entry of a file reads its own lane count and lane index", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireWaveOps(kit.device);
    // The second entry is the one a lowering that declares the lane inputs once leaves without them.
    const std::string_view entry = GENERATE("firstWaveMain", "secondWaveMain");
    CAPTURE(entry);
    const std::vector<std::byte> blob = test::shaderLibraryFile("WaveOracle");
    const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(blob, "WaveOracle"), "shader library");
    const Pipeline pipeline =
        test::requireCreated(kit.device.createPipeline(ComputePipelineDesc{ .compute = { library, entry }, .label = "test.wave" }), "pipeline");
    // No wave has 0 lanes, so a thread that stores nothing fails the case.
    const std::vector<std::byte> zeros(kThreads * sizeof(Lane));
    const Buffer output = kit.buffer(zeros.size(), Memory::Gpu, BufferUsage::ShaderWrite, zeros);
    CommandList list = kit.list(QueueType::Graphics, "test.wave");
    list.setPipeline(pipeline);
    list.pushRoot(WaveRoot{ kit.device.address(output) });
    list.dispatch(kGroups, 1, 1);
    kit.run(std::array{ list });

    const std::vector<std::byte> bytes = kit.readBuffer(output);
    REQUIRE(bytes.size() == zeros.size());
    std::array<Lane, kThreads> lanes{};
    std::memcpy(lanes.data(), bytes.data(), bytes.size());

    // Neither one lane count for the dispatch nor full waves is assumed, nor any relation of a thread's index to its lane.
    std::set<std::pair<uint32_t, uint32_t>> places;
    for (uint32_t thread = 0; thread < kThreads; ++thread)
    {
        const Lane& lane = lanes[thread];
        CAPTURE(thread, lane.count, lane.index, lane.first, lane.isFirst);
        REQUIRE(lane.count > 0);
        REQUIRE(lane.index < lane.count);
        REQUIRE(lane.first < kThreads);
        const Lane& first = lanes[lane.first];
        CHECK(first.first == lane.first);
        CHECK(first.count == lane.count);
        CHECK(first.index <= lane.index);
        CHECK(lane.isFirst == (thread == lane.first ? 1u : 0u));
        // Two threads of one wave never share a lane index.
        CHECK(places.emplace(lane.first, lane.index).second);
    }
}
