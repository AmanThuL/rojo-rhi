//----------------------------------------------------------------------------------------------------------------------
/// @file NullWaveTests.cpp
/// @brief Tests the Null library's `waves` line, and what a device lacking a wave class takes.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Pipelines.h"
#include "Core/Records.h"
#include "Support/Null/NullLibrary.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    // A vertex and four compute entries, with `tail` after the entry lines.
    std::vector<std::byte> library(std::string_view tail)
    {
        std::vector<std::byte> blob = test::nullLibrary(
            { { "vsMain", "vertex" }, { "ballotMain", "compute" }, { "arithMain", "compute" }, { "bothMain", "compute" }, { "plainMain", "compute" } },
            core::kShaderAbiVersion
        );
        const auto* bytes = reinterpret_cast<const std::byte*>(tail.data());
        blob.insert(blob.end(), bytes, bytes + tail.size());
        return blob;
    }

    std::vector<uint32_t> wavesOf(Device device, ShaderLibrary library)
    {
        std::vector<uint32_t> classes;
        for (const core::ShaderEntryRecord& entry : core::coreOf(device).pool<ShaderLibrary>().lookup(library).record->entries)
        {
            classes.push_back(entry.waveClasses);
        }
        return classes;
    }
} // namespace

TEST_CASE("a Null library's waves line records each compute entry's classes, and without one none needs wave operations", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary named = test::requireCreated(
        device.loadShaderLibrary(library("drawid\nwaves ballotMain:ballot arithMain:arithmetic bothMain:ballot,arithmetic\n"), "null.named"), "shader library"
    );
    CHECK(wavesOf(device, named) == std::vector<uint32_t>{ 0, core::kWaveBallot, core::kWaveArithmetic, core::kAllWaveClasses, 0 });
    // A library of which no entry does carries no line, as one packaged before the line carries none; a line with no item
    // names none too.
    for (const std::string_view tail : { "drawid\n", "", "drawid\nwaves\n" })
    {
        const ShaderLibrary none = test::requireCreated(device.loadShaderLibrary(library(tail), "null.none"), "shader library");
        CHECK(wavesOf(device, none) == std::vector<uint32_t>{ 0, 0, 0, 0, 0 });
    }
    destroyDevice(device);
}

TEST_CASE("a Null library's waves line stands in any order with the other three", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const std::string_view tail : { "drawid\nwaves ballotMain:ballot\nvertexwrites vsMain\npointsize vsMain\nfloat16 ballotMain\n",
                                         "drawid\nvertexwrites vsMain\nwaves ballotMain:ballot\npointsize vsMain\nfloat16 ballotMain\n",
                                         "drawid\nvertexwrites vsMain\npointsize vsMain\nwaves ballotMain:ballot\nfloat16 ballotMain\n",
                                         "drawid\nvertexwrites vsMain\npointsize vsMain\nfloat16 ballotMain\nwaves ballotMain:ballot\n" })
    {
        INFO(tail);
        const ShaderLibrary loaded = test::requireCreated(device.loadShaderLibrary(library(tail), "null.order"), "shader library");
        const std::vector<core::ShaderEntryRecord>& entries = core::coreOf(device).pool<ShaderLibrary>().lookup(loaded).record->entries;
        CHECK(entries[0].vertexWrites);
        CHECK(entries[0].writesPointSize);
        CHECK(entries[0].waveClasses == 0);
        CHECK(entries[1].usesFloat16);
        CHECK(entries[1].waveClasses == core::kWaveBallot);
    }
    destroyDevice(device);
}

TEST_CASE("a device lacking one class of wave operation still takes a compute pipeline that needs only the other or neither", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary named = test::requireCreated(
        device.loadShaderLibrary(library("drawid\nwaves ballotMain:ballot arithMain:arithmetic bothMain:ballot,arithmetic\n"), "null.named"), "shader library"
    );
    CHECK(device.createPipeline(ComputePipelineDesc{ .compute = { named, "ballotMain" }, .label = "null.ballot" }).has_value());
    CHECK(device.createPipeline(ComputePipelineDesc{ .compute = { named, "arithMain" }, .label = "null.arith" }).has_value());
    CHECK(device.createPipeline(ComputePipelineDesc{ .compute = { named, "bothMain" }, .label = "null.both" }).has_value());
    // The public bit is false throughout, as on a device that lacks a class: the rule judges each class alone.
    core::coreOf(device).capabilities().waveOps = false;
    core::coreOf(device).waveClasses() = core::kWaveArithmetic;
    CHECK(device.createPipeline(ComputePipelineDesc{ .compute = { named, "arithMain" }, .label = "null.arithOnly" }).has_value());
    CHECK(device.createPipeline(ComputePipelineDesc{ .compute = { named, "plainMain" }, .label = "null.plainA" }).has_value());
    core::coreOf(device).waveClasses() = core::kWaveBallot;
    CHECK(device.createPipeline(ComputePipelineDesc{ .compute = { named, "ballotMain" }, .label = "null.ballotOnly" }).has_value());
    CHECK(device.createPipeline(ComputePipelineDesc{ .compute = { named, "plainMain" }, .label = "null.plainB" }).has_value());
    core::coreOf(device).waveClasses() = 0;
    CHECK(device.createPipeline(ComputePipelineDesc{ .compute = { named, "plainMain" }, .label = "null.plainNone" }).has_value());
    destroyDevice(device);
}

TEST_CASE("a malformed waves line is a DriverFailure naming its line", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    // The entry lines are lines 3 to 7, so a drawid line is line 8 and a waves line line 9.
    const std::vector<std::pair<std::string, std::string>> cases{
        { "waves ballotMain:ballot\n", "line 8 is a `waves` line before the `drawid` line" },
        { "drawid\nwaves ballotMain:ballot\nwaves ballotMain:ballot\n", "line 10 is a second `waves` line" },
        { "drawid\nwaves ballotMain:ballot ballotMain:arithmetic\n", "line 9, the `waves` line, names \"ballotMain\" twice" },
        { "drawid\nwaves otherMain:ballot\n", "line 9, the `waves` line, names \"otherMain\", which is no entry of the library" },
        { "drawid\nwaves vsMain:ballot\n", "line 9, the `waves` line, names the vertex entry \"vsMain\", which is no compute entry" },
        { "drawid\nwaves ballotMain\n", "line 9, the `waves` line, names \"ballotMain\" without its classes" },
        { "drawid\nwaves ballotMain:\n",
          "line 9, the `waves` line, gives \"ballotMain\" the classes \"\", which are not `ballot`, `arithmetic` or `ballot,arithmetic`" },
        { "drawid\nwaves ballotMain:arithmetic,ballot\n",
          "line 9, the `waves` line, gives \"ballotMain\" the classes \"arithmetic,ballot\", which are not `ballot`, `arithmetic` or `ballot,arithmetic`" },
        { "drawid\nwaves ballotMain:vote\n",
          "line 9, the `waves` line, gives \"ballotMain\" the classes \"vote\", which are not `ballot`, `arithmetic` or `ballot,arithmetic`" },
        { "drawid\nwaves  ballotMain:ballot\n", "line 9, the `waves` line, has an empty name" },
        { "drawid\nwaves :ballot\n", "line 9, the `waves` line, has an empty name" },
        { "drawid\nwaves ballotMain:ballot\nentry lateMain compute 1 1 1\n", "line 10 follows the `drawid` line" },
        { "drawid\nwaves ballotMain:ballot", "line 9, the `waves` line, ends without a line feed" },
    };
    for (const auto& [tail, message] : cases)
    {
        INFO(tail);
        const Result<ShaderLibrary> loaded = device.loadShaderLibrary(library(tail), "null.malformed");
        REQUIRE_FALSE(loaded.has_value());
        CHECK(loaded.error().category == ErrorCategory::DriverFailure);
        CHECK(loaded.error().message.find(message) != std::string::npos);
    }
    destroyDevice(device);
}
