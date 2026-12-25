//----------------------------------------------------------------------------------------------------------------------
/// @file NullPointSizeTests.cpp
/// @brief Tests the Null library's `pointsize` line and the pipelines the rule of a point size accepts.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Pipelines.h"
#include "Support/Backend.h"
#include "Support/Null/NullLibrary.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    // Two vertex entries, a fragment and a compute entry, with `tail` after the entry lines.
    std::vector<std::byte> library(std::string_view tail)
    {
        std::vector<std::byte> blob =
            test::nullLibrary({ { "vsMain", "vertex" }, { "flatMain", "vertex" }, { "fsMain", "fragment" }, { "csMain", "compute" } }, core::kShaderAbiVersion);
        const auto* bytes = reinterpret_cast<const std::byte*>(tail.data());
        blob.insert(blob.end(), bytes, bytes + tail.size());
        return blob;
    }

    std::vector<bool> sizesOf(Device device, ShaderLibrary library)
    {
        std::vector<bool> sizes;
        for (const core::ShaderEntryRecord& entry : core::coreOf(device).pool<ShaderLibrary>().lookup(library).record->entries)
        {
            sizes.push_back(entry.writesPointSize);
        }
        return sizes;
    }
} // namespace

TEST_CASE("a Null library's pointsize line names the vertex entries that store a point size, and without one none does", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const std::string_view tail : { "drawid\npointsize vsMain\n", "drawid\nvertexwrites flatMain\npointsize vsMain\n" })
    {
        const ShaderLibrary named = test::requireCreated(device.loadShaderLibrary(library(tail), "null.named"), "shader library");
        CHECK(sizesOf(device, named) == std::vector<bool>{ true, false, false, false });
    }
    // A library of which no vertex entry stores one carries no line, as one packaged before the line carries none; a line
    // with no name names none too.
    for (const std::string_view tail : { "drawid\n", "", "drawid\npointsize\n" })
    {
        const ShaderLibrary none = test::requireCreated(device.loadShaderLibrary(library(tail), "null.none"), "shader library");
        CHECK(sizesOf(device, none) == std::vector<bool>{ false, false, false, false });
    }
    // The rule writes the line for the one entry of the standard library that stores a point size.
    const ShaderLibrary built = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "null.built"), "standard library");
    for (const core::ShaderEntryRecord& entry : core::coreOf(device).pool<ShaderLibrary>().lookup(built).record->entries)
    {
        INFO(entry.name);
        CHECK(entry.writesPointSize == (entry.name == "vsPointsMain"));
    }
    destroyDevice(device);
}

TEST_CASE("a Point pipeline needs its vertex entry's point size only where the backend requires it, and no other class does", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary loaded = test::requireCreated(device.loadShaderLibrary(library("drawid\npointsize vsMain\n"), "null.sizes"), "shader library");
    const auto accepted = [&](std::string_view vertex, PrimitiveClass primitive) {
        const Result<Pipeline> pipeline = device.createPipeline(GraphicsPipelineDesc{ .vertex = { loaded, vertex }, .primitive = primitive });
        if (pipeline)
        {
            device.destroy(*pipeline);
        }
        return pipeline.has_value();
    };
    // Null requires none, so a point pipeline of an entry that writes no size is accepted.
    CHECK_FALSE(core::coreOf(device).requiresPointSizeWrite());
    CHECK(accepted("flatMain", PrimitiveClass::Point));

    core::coreOf(device).requirePointSizeWrite();
    CHECK(accepted("vsMain", PrimitiveClass::Point));
    CHECK(accepted("flatMain", PrimitiveClass::Line));
    CHECK(accepted("flatMain", PrimitiveClass::Triangle));
    destroyDevice(device);
}

TEST_CASE("a malformed pointsize line is a DriverFailure naming its line", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    // The entry lines are lines 3 to 6, so a drawid line is line 7 and a pointsize line line 8.
    const std::vector<std::pair<std::string, std::string>> cases{
        { "pointsize vsMain\n", "line 7 is a `pointsize` line before the `drawid` line" },
        { "drawid\npointsize vsMain\npointsize vsMain\n", "line 9 is a second `pointsize` line" },
        { "drawid\npointsize vsMain vsMain\n", "line 8, the `pointsize` line, names \"vsMain\" twice" },
        { "drawid\npointsize otherMain\n", "line 8, the `pointsize` line, names \"otherMain\", which is no entry of the library" },
        { "drawid\npointsize fsMain\n", "line 8, the `pointsize` line, names the fragment entry \"fsMain\"" },
        { "drawid\npointsize  vsMain\n", "line 8, the `pointsize` line, has an empty name" },
        { "drawid\npointsize vsMain\nentry lateMain vertex\n", "line 9 follows the `drawid` line" },
        { "drawid\npointsize vsMain", "line 8, the `pointsize` line, ends without a line feed" },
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
