//----------------------------------------------------------------------------------------------------------------------
/// @file NullDrawIdLineTests.cpp
/// @brief Tests the Null library's `drawid` line (chapter 05 part 4): the entries it names and its malformed forms.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Pipelines.h"
#include "Support/Backend.h"
#include "Support/Null/NullLibrary.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    // A vertex, fragment, task, mesh and compute entry, with `tail` after the entry lines.
    std::vector<std::byte> library(std::string_view tail, uint32_t abi = core::kShaderAbiVersion)
    {
        std::vector<std::byte> blob =
            test::nullLibrary({ { "vsMain", "vertex" }, { "fsMain", "fragment" }, { "tsMain", "task" }, { "msMain", "mesh" }, { "csMain", "compute" } }, abi);
        const auto* bytes = reinterpret_cast<const std::byte*>(tail.data());
        blob.insert(blob.end(), bytes, bytes + tail.size());
        return blob;
    }

    std::vector<bool> readsOf(Device device, ShaderLibrary library)
    {
        std::vector<bool> reads;
        for (const core::ShaderEntryRecord& entry : core::coreOf(device).pool<ShaderLibrary>().lookup(library).record->entries)
        {
            reads.push_back(entry.readsDrawId);
        }
        return reads;
    }

    bool pipelineReads(Device device, ShaderLibrary library, std::string_view vertex, std::string_view fragment)
    {
        const std::array targets{ ColorTarget{ .format = Format::RGBA16Float } };
        const Pipeline pipeline = test::requireCreated(
            device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { library, vertex }, .fragment = { library, fragment }, .colors = targets, .label = "null.oracle" }
            ),
            "pipeline"
        );
        return core::coreOf(device).pool<Pipeline>().lookup(pipeline).record->readsDrawId;
    }
} // namespace

TEST_CASE("DrawOracle as 1.0.4 packaged it loads unchanged, and every entry and pipeline of it reads the draw identifier", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const std::vector<std::byte> old = test::releasedLibraryFile("v1.0.4", "DrawOracle");
    REQUIRE_FALSE(old.empty());
    const ShaderLibrary released = test::requireCreated(device.loadShaderLibrary(old, "null.released"), "shader library");
    CHECK(readsOf(device, released) == std::vector<bool>{ true, true, true, true });
    const bool releasedOracleReads = pipelineReads(device, released, "oracleVertexMain", "oracleFragmentMain");
    CHECK(releasedOracleReads);
    const bool releasedFullscreenReads = pipelineReads(device, released, "fullscreenVertexMain", "solidFragmentMain");
    CHECK(releasedFullscreenReads);
    // Today's rule names the one vertex entry that reads it, so the fullscreen pipeline does not.
    const ShaderLibrary built = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "null.built"), "DrawOracle library");
    CHECK(readsOf(device, built) == std::vector<bool>{ true, false, false, false });
    const bool builtOracleReads = pipelineReads(device, built, "oracleVertexMain", "oracleFragmentMain");
    CHECK(builtOracleReads);
    const bool builtFullscreenReads = pipelineReads(device, built, "fullscreenVertexMain", "solidFragmentMain");
    CHECK_FALSE(builtFullscreenReads);
    destroyDevice(device);
}

TEST_CASE("a Null library's drawid line names the entries that read the draw identifier, and without one every entry does", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary named = test::requireCreated(device.loadShaderLibrary(library("drawid vsMain msMain\n"), "null.named"), "shader library");
    CHECK(readsOf(device, named) == std::vector<bool>{ true, false, false, true, false });
    const ShaderLibrary none = test::requireCreated(device.loadShaderLibrary(library("drawid\n"), "null.none"), "shader library");
    CHECK(readsOf(device, none) == std::vector<bool>{ false, false, false, false, false });
    // A library packaged before 1.1 carries no line.
    const ShaderLibrary old = test::requireCreated(device.loadShaderLibrary(library(""), "null.old"), "shader library");
    CHECK(readsOf(device, old) == std::vector<bool>{ true, true, true, true, true });
    destroyDevice(device);
}

TEST_CASE("a malformed drawid line is a DriverFailure naming its line", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    // The entry lines are lines 3 to 7, so the drawid line is line 8.
    const std::vector<std::pair<std::string, std::string>> cases{
        { "drawid vsMain\ndrawid\n", "line 9 is a second `drawid` line" },
        { "drawid vsMain vsMain\n", "line 8, the `drawid` line, names \"vsMain\" twice" },
        { "drawid otherMain\n", "line 8, the `drawid` line, names \"otherMain\", which is no entry of the library" },
        { "drawid fsMain\n", "line 8, the `drawid` line, names the fragment entry \"fsMain\"" },
        { "drawid csMain\n", "line 8, the `drawid` line, names the compute entry \"csMain\"" },
        { "drawid\nentry lateMain vertex\n", "line 9 follows the `drawid` line" },
        { "drawid vsMain \n", "line 8, the `drawid` line, has an empty name" },
        { "drawid  vsMain\n", "line 8, the `drawid` line, has an empty name" },
        // `drawid vsMain\n` cut short after its name would name none and still parse.
        { "drawid", "line 8, the `drawid` line, ends without a line feed" },
        { "drawid vsMain", "line 8, the `drawid` line, ends without a line feed" },
    };
    for (const auto& [tail, message] : cases)
    {
        INFO(tail);
        const Result<ShaderLibrary> loaded = device.loadShaderLibrary(library(tail), "null.malformed");
        REQUIRE_FALSE(loaded.has_value());
        CHECK(loaded.error().category == ErrorCategory::DriverFailure);
        CHECK(loaded.error().message.find(message) != std::string::npos);
    }
    // The line comes after the last entry line, so a library of no entries carries none.
    std::vector<std::byte> bare = test::nullLibrary({});
    const std::string_view line = "drawid\n";
    bare.insert(bare.end(), reinterpret_cast<const std::byte*>(line.data()), reinterpret_cast<const std::byte*>(line.data()) + line.size());
    const Result<ShaderLibrary> loaded = device.loadShaderLibrary(bare, "null.malformed");
    REQUIRE_FALSE(loaded.has_value());
    CHECK(loaded.error().category == ErrorCategory::DriverFailure);
    CHECK(loaded.error().message.find("line 3 is a `drawid` line before any entry line") != std::string::npos);
    destroyDevice(device);
}

TEST_CASE("a Null library of another ABI with a malformed drawid line is a ShaderAbiMismatch", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Result<ShaderLibrary> loaded = device.loadShaderLibrary(library("drawid otherMain\ndrawid\n", core::kShaderAbiVersion + 1), "null.abi");
    REQUIRE_FALSE(loaded.has_value());
    CHECK(loaded.error().category == ErrorCategory::ShaderAbiMismatch);
    destroyDevice(device);
}
