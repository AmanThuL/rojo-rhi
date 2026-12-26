//----------------------------------------------------------------------------------------------------------------------
/// @file NullFloat16Tests.cpp
/// @brief Tests the Null library's `float16` line, and what a device without the bit takes.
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
    // A vertex, a fragment and two compute entries, with `tail` after the entry lines.
    std::vector<std::byte> library(std::string_view tail)
    {
        std::vector<std::byte> blob = test::nullLibrary(
            { { "vsMain", "vertex" }, { "fsMain", "fragment" }, { "halfMain", "compute" }, { "csMain", "compute" } }, core::kShaderAbiVersion
        );
        const auto* bytes = reinterpret_cast<const std::byte*>(tail.data());
        blob.insert(blob.end(), bytes, bytes + tail.size());
        return blob;
    }

    std::vector<bool> halvesOf(Device device, ShaderLibrary library)
    {
        std::vector<bool> halves;
        for (const core::ShaderEntryRecord& entry : core::coreOf(device).pool<ShaderLibrary>().lookup(library).record->entries)
        {
            halves.push_back(entry.usesFloat16);
        }
        return halves;
    }
} // namespace

TEST_CASE("a Null library's float16 line names entries of any stage, and without one none needs float16", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary named =
        test::requireCreated(device.loadShaderLibrary(library("drawid\nfloat16 vsMain fsMain halfMain\n"), "null.named"), "shader library");
    CHECK(halvesOf(device, named) == std::vector<bool>{ true, true, true, false });
    // A library of which no entry does carries no line, as one packaged before the line carries none; a line with no name
    // names none too.
    for (const std::string_view tail : { "drawid\n", "", "drawid\nfloat16\n" })
    {
        const ShaderLibrary none = test::requireCreated(device.loadShaderLibrary(library(tail), "null.none"), "shader library");
        CHECK(halvesOf(device, none) == std::vector<bool>{ false, false, false, false });
    }
    // The rule writes the line for AbiFloat16, whose `storedHalfMain` alone keeps its halves in a uint.
    const ShaderLibrary built = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("AbiFloat16"), "null.built"), "AbiFloat16 library");
    CHECK(halvesOf(device, built) == std::vector<bool>{ true, false, true, true });
    destroyDevice(device);
}

TEST_CASE("a Null library's float16 line stands before, between or after the other two", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const std::string_view tail : { "drawid\nfloat16 vsMain\nvertexwrites vsMain\npointsize vsMain\n",
                                         "drawid\nvertexwrites vsMain\nfloat16 vsMain\npointsize vsMain\n",
                                         "drawid\nvertexwrites vsMain\npointsize vsMain\nfloat16 vsMain\n" })
    {
        INFO(tail);
        const ShaderLibrary loaded = test::requireCreated(device.loadShaderLibrary(library(tail), "null.order"), "shader library");
        const core::ShaderEntryRecord& entry = core::coreOf(device).pool<ShaderLibrary>().lookup(loaded).record->entries[0];
        CHECK(entry.usesFloat16);
        CHECK(entry.vertexWrites);
        CHECK(entry.writesPointSize);
    }
    destroyDevice(device);
}

TEST_CASE("a device without float16 takes a pipeline of the entries the line does not name", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary named = test::requireCreated(device.loadShaderLibrary(library("drawid\nfloat16 fsMain halfMain\n"), "null.named"), "shader library");
    const std::array colors{ ColorTarget{ .format = Format::RGBA8Unorm } };
    CHECK(device.createPipeline(ComputePipelineDesc{ .compute = { named, "halfMain" }, .label = "null.half" }).has_value());
    CHECK(device.createPipeline(GraphicsPipelineDesc{ .vertex = { named, "vsMain" }, .fragment = { named, "fsMain" }, .colors = colors }).has_value());
    core::coreOf(device).capabilities().float16 = false;
    CHECK(device.createPipeline(ComputePipelineDesc{ .compute = { named, "csMain" }, .label = "null.plain" }).has_value());
    CHECK(device.createPipeline(GraphicsPipelineDesc{ .vertex = { named, "vsMain" } }).has_value());
    destroyDevice(device);
}

TEST_CASE("a malformed float16 line is a DriverFailure naming its line", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    // The entry lines are lines 3 to 6, so a drawid line is line 7 and a float16 line line 8.
    const std::vector<std::pair<std::string, std::string>> cases{
        { "float16 vsMain\n", "line 7 is a `float16` line before the `drawid` line" },
        { "drawid\nfloat16 vsMain\nfloat16 vsMain\n", "line 9 is a second `float16` line" },
        { "drawid\nfloat16 vsMain vsMain\n", "line 8, the `float16` line, names \"vsMain\" twice" },
        { "drawid\nfloat16 otherMain\n", "line 8, the `float16` line, names \"otherMain\", which is no entry of the library" },
        { "drawid\nfloat16  vsMain\n", "line 8, the `float16` line, has an empty name" },
        { "drawid\nfloat16 vsMain\nentry lateMain vertex\n", "line 9 follows the `drawid` line" },
        { "drawid\nfloat16 vsMain", "line 8, the `float16` line, ends without a line feed" },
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
