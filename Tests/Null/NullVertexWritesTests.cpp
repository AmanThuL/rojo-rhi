//----------------------------------------------------------------------------------------------------------------------
/// @file NullVertexWritesTests.cpp
/// @brief Tests the Null library's `vertexwrites` line, and what a device without the bits it and a count need takes.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Pipelines.h"
#include "Support/Backend.h"
#include "Support/Null/NullLibrary.h"
#include "Support/PassKit.h"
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
        std::vector<std::byte> blob = test::nullLibrary(
            { { "vsMain", "vertex" }, { "quietMain", "vertex" }, { "fsMain", "fragment" }, { "csMain", "compute" } }, core::kShaderAbiVersion
        );
        const auto* bytes = reinterpret_cast<const std::byte*>(tail.data());
        blob.insert(blob.end(), bytes, bytes + tail.size());
        return blob;
    }

    std::vector<bool> writesOf(Device device, ShaderLibrary library)
    {
        std::vector<bool> writes;
        for (const core::ShaderEntryRecord& entry : core::coreOf(device).pool<ShaderLibrary>().lookup(library).record->entries)
        {
            writes.push_back(entry.vertexWrites);
        }
        return writes;
    }

    bool creates(Device device, ShaderLibrary library, std::string_view vertex)
    {
        return device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, vertex }, .label = "null.writes" }).has_value();
    }
} // namespace

TEST_CASE("a Null library's vertexwrites line names the vertex entries that write, and without one none does", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary named = test::requireCreated(device.loadShaderLibrary(library("drawid\nvertexwrites vsMain\n"), "null.named"), "shader library");
    CHECK(writesOf(device, named) == std::vector<bool>{ true, false, false, false });
    // A library of which no vertex entry writes carries no line, as one packaged before the line carries none; a line
    // with no name names none too.
    for (const std::string_view tail : { "drawid\n", "", "drawid\nvertexwrites\n" })
    {
        const ShaderLibrary none = test::requireCreated(device.loadShaderLibrary(library(tail), "null.none"), "shader library");
        CHECK(writesOf(device, none) == std::vector<bool>{ false, false, false, false });
    }
    // The rule writes the line for AbiVertex, which stores through an address.
    const ShaderLibrary built = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("AbiVertex"), "null.built"), "AbiVertex library");
    CHECK(writesOf(device, built) == std::vector<bool>{ true });
    destroyDevice(device);
}

TEST_CASE("a vertex entry that writes makes a pipeline with vertexStageWrites, and one that does not makes it without", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary named = test::requireCreated(device.loadShaderLibrary(library("drawid\nvertexwrites vsMain\n"), "null.named"), "shader library");
    CHECK(creates(device, named, "vsMain"));
    core::coreOf(device).capabilities().vertexStageWrites = false;
    CHECK(creates(device, named, "quietMain"));
    destroyDevice(device);
}

TEST_CASE("an indirect draw with no count records on a device without indirectDrawCount", "[null]")
{
    test::PassKit kit;
    kit.readyToDraw();
    const Addr args = kit.device.address(kit.buffer(BufferUsage::IndirectArgs), 256);
    core::coreOf(kit.device).capabilities().indirectDrawCount = false;
    kit.list.drawIndirect(args, 2);
    kit.list.drawIndexedIndirect(kit.buffer(BufferUsage::Index), IndexType::UInt16, args, 2);
    kit.list.endRenderPass();
    kit.finish();
}

TEST_CASE("a Null library refuses noposition as an unknown line", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const std::string_view tail : { "noposition vsMain\n", "drawid\nnoposition vsMain\n", "drawid\ncolorreads fsMain 1\nnoposition vsMain\n" })
    {
        INFO(tail);
        const Result<ShaderLibrary> loaded = device.loadShaderLibrary(library(tail), "null.noposition");
        REQUIRE_FALSE(loaded.has_value());
        CHECK(loaded.error().category == ErrorCategory::DriverFailure);
    }
    destroyDevice(device);
}

TEST_CASE("a malformed vertexwrites line is a DriverFailure naming its line", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    // The entry lines are lines 3 to 6, so a drawid line is line 7 and a vertexwrites line line 8.
    const std::vector<std::pair<std::string, std::string>> cases{
        { "vertexwrites vsMain\n", "line 7 is a `vertexwrites` line before the `drawid` line" },
        { "drawid\nvertexwrites vsMain\nvertexwrites vsMain\n", "line 9 is a second `vertexwrites` line" },
        { "drawid\nvertexwrites vsMain vsMain\n", "line 8, the `vertexwrites` line, names \"vsMain\" twice" },
        { "drawid\nvertexwrites otherMain\n", "line 8, the `vertexwrites` line, names \"otherMain\", which is no entry of the library" },
        { "drawid\nvertexwrites fsMain\n", "line 8, the `vertexwrites` line, names the fragment entry \"fsMain\"" },
        { "drawid\nvertexwrites csMain\n", "line 8, the `vertexwrites` line, names the compute entry \"csMain\"" },
        { "drawid\nvertexwrites  vsMain\n", "line 8, the `vertexwrites` line, has an empty name" },
        { "drawid\nvertexwrites vsMain\ndrawid\n", "line 9 is a second `drawid` line" },
        { "drawid\nvertexwrites vsMain\nentry lateMain vertex\n", "line 9 follows the `drawid` line" },
        { "drawid\nvertexwrites vsMain", "line 8, the `vertexwrites` line, ends without a line feed" },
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
