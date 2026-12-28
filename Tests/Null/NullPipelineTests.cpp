//----------------------------------------------------------------------------------------------------------------------
/// @file NullPipelineTests.cpp
/// @brief Tests what only the Null backend promises about shader libraries and the pipeline cache: their blob formats.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Pipelines.h"
#include "ShaderList.h"
#include "Support/Backend.h"
#include "Support/Null/NullLibrary.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    std::vector<std::byte> bytesOf(std::string_view text)
    {
        const auto* data = reinterpret_cast<const std::byte*>(text.data());
        return { data, data + text.size() };
    }

    std::string textOf(const std::vector<std::byte>& blob)
    {
        return { reinterpret_cast<const char*>(blob.data()), blob.size() };
    }
} // namespace

TEST_CASE("a Null library of the magic, the ABI stamp and no entries loads", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const std::string text = std::format("rojorhi.null.shaderlibrary\nabi {}\n", core::kShaderAbiVersion);
    CHECK(device.loadShaderLibrary(bytesOf(text), "null.library").has_value());
    destroyDevice(device);
}

TEST_CASE("a Null library of another magic is a DriverFailure", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Result<ShaderLibrary> library = device.loadShaderLibrary(test::nullLibrary({}, core::kShaderAbiVersion, "metallib"), "null.library");
    REQUIRE_FALSE(library.has_value());
    CHECK(library.error().category == ErrorCategory::DriverFailure);
    destroyDevice(device);
}

TEST_CASE("a Null library with no ABI line is a DriverFailure", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Result<ShaderLibrary> library = device.loadShaderLibrary(bytesOf("rojorhi.null.shaderlibrary\n"), "null.library");
    REQUIRE_FALSE(library.has_value());
    CHECK(library.error().category == ErrorCategory::DriverFailure);
    destroyDevice(device);
}

TEST_CASE("a Null library with an unknown stage is a DriverFailure", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Result<ShaderLibrary> library = device.loadShaderLibrary(test::nullLibrary({ { "main", "geometry" } }), "null.library");
    REQUIRE_FALSE(library.has_value());
    CHECK(library.error().category == ErrorCategory::DriverFailure);
    destroyDevice(device);
}

TEST_CASE("a Null library of ABI version 0 or one above the current is a ShaderAbiMismatch", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (uint32_t abi : { 0u, core::kShaderAbiVersion + 1 })
    {
        const Result<ShaderLibrary> library = device.loadShaderLibrary(test::nullLibrary({ { "main", "compute" } }, abi), "null.library");
        REQUIRE_FALSE(library.has_value());
        CHECK(library.error().category == ErrorCategory::ShaderAbiMismatch);
    }
    destroyDevice(device);
}

TEST_CASE("the Null pipeline cache blob names the Null backend and the pipelines it covers", "[null]")
{
    Device device = test::requireCreated(createDevice(), "device");
    const std::vector<std::byte> empty = test::requireCreated(device.pipelineCacheData(), "pipeline cache data");
    CHECK(textOf(empty) == "rojorhi.null.pipelinecache\nversion 1\npipelines 0\n");
    const std::vector<std::byte> blob = test::standardLibrary();
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "null.library"), "shader library");
    REQUIRE(device.createPipeline(ComputePipelineDesc{ .compute = { library, "csMain" } }).has_value());
    REQUIRE(device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" } }).has_value());
    const std::vector<std::byte> afterPipelines = test::requireCreated(device.pipelineCacheData(), "pipeline cache data");
    CHECK(textOf(afterPipelines) == "rojorhi.null.pipelinecache\nversion 1\npipelines 2\n");
    destroyDevice(device);
}

TEST_CASE("a Null device created with pipelineCacheData cleared returns an empty blob", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const std::vector<std::byte> blob = test::standardLibrary();
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "null.library"), "shader library");
    REQUIRE(device.createPipeline(ComputePipelineDesc{ .compute = { library, "csMain" } }).has_value());
    const Result<std::vector<std::byte>> data = device.pipelineCacheData();
    REQUIRE(data.has_value());
    CHECK(data->empty());
    destroyDevice(device);
}

TEST_CASE("a Null device carries the pipelines of the cache blob it was created with", "[null]")
{
    const std::vector<std::byte> cache = bytesOf("rojorhi.null.pipelinecache\nversion 1\npipelines 7\n");
    Device device = test::requireCreated(createDevice(DeviceDesc{ .pipelineCache = cache }), "device");
    const std::vector<std::byte> carried = test::requireCreated(device.pipelineCacheData(), "pipeline cache data");
    CHECK(textOf(carried) == "rojorhi.null.pipelinecache\nversion 1\npipelines 7\n");
    destroyDevice(device);
}

TEST_CASE("a Null device discards a cache blob of another version and starts empty", "[null]")
{
    const std::vector<std::byte> cache = bytesOf("rojorhi.null.pipelinecache\nversion 2\npipelines 7\n");
    Device device = test::requireCreated(createDevice(DeviceDesc{ .pipelineCache = cache }), "device");
    const std::vector<std::byte> discarded = test::requireCreated(device.pipelineCacheData(), "pipeline cache data");
    CHECK(textOf(discarded) == "rojorhi.null.pipelinecache\nversion 1\npipelines 0\n");
    destroyDevice(device);
}

TEST_CASE("a Null library records a compute entry's threadgroup size", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const std::vector<std::byte> blob = test::nullLibrary({ { "vsMain", "vertex" }, { "csMain", "compute", { 8, 4, 2 } } });
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "null.library"), "shader library");
    const std::vector<core::ShaderEntryRecord>& entries = core::coreOf(device).pool<ShaderLibrary>().lookup(library).record->entries;
    REQUIRE(entries.size() == 2);
    CHECK(entries[0].groupSize == std::array<uint32_t, 3>{ 0, 0, 0 });
    CHECK(entries[1].groupSize == std::array<uint32_t, 3>{ 8, 4, 2 });
    destroyDevice(device);
}

TEST_CASE("a Null library's compute line without a size is refused, naming the line", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const std::string text = std::format("rojorhi.null.shaderlibrary\nabi {}\nentry csMain compute\ndrawid\n", core::kShaderAbiVersion);
    const Result<ShaderLibrary> library = device.loadShaderLibrary(bytesOf(text), "null.library");
    REQUIRE_FALSE(library.has_value());
    CHECK(library.error().category == ErrorCategory::DriverFailure);
    CHECK(library.error().message.find("line 3") != std::string::npos);
    CHECK(library.error().message.find("without a threadgroup size") != std::string::npos);
    destroyDevice(device);
}

// A line states a size only where its last word is no stage, so a line ending `compute 1 2 3` is the entry before the last
// ` compute ` with that size, never an entry named after the whole of it.
TEST_CASE("the last word of a Null entry line says which form it is, whatever its name holds", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    struct Line
    {
        std::string_view line;
        std::string_view name;
        core::ShaderStage stage;
        std::array<uint32_t, 3> size;
    };
    using enum core::ShaderStage;
    for (const Line& expected : std::initializer_list<Line>{
             { "entry compute vertex", "compute", Vertex, { 0, 0, 0 } },
             { "entry compute compute 8 4 2", "compute", Compute, { 8, 4, 2 } },
             { "entry a compute 1 2 3", "a", Compute, { 1, 2, 3 } },
             { "entry a compute 1 2 3 compute 8 4 2", "a compute 1 2 3", Compute, { 8, 4, 2 } },
             { "entry a compute 1 2 3 vertex", "a compute 1 2 3", Vertex, { 0, 0, 0 } },
         })
    {
        CAPTURE(expected.line);
        const std::string text = std::format("rojorhi.null.shaderlibrary\nabi {}\n{}\ndrawid\n", core::kShaderAbiVersion, expected.line);
        const Result<ShaderLibrary> library = device.loadShaderLibrary(bytesOf(text), "null.library");
        REQUIRE(library.has_value());
        const std::vector<core::ShaderEntryRecord>& entries = core::coreOf(device).pool<ShaderLibrary>().lookup(*library).record->entries;
        REQUIRE(entries.size() == 1);
        CHECK(entries[0].name == expected.name);
        CHECK(entries[0].stage == expected.stage);
        CHECK(entries[0].groupSize == expected.size);
    }
    for (const std::string_view line : { "entry compute compute", "entry two words compute", "entry 1 2 3 compute", "entry a compute 1 2 3 compute" })
    {
        CAPTURE(line);
        const std::string text = std::format("rojorhi.null.shaderlibrary\nabi {}\n{}\ndrawid\n", core::kShaderAbiVersion, line);
        const Result<ShaderLibrary> library = device.loadShaderLibrary(bytesOf(text), "null.library");
        REQUIRE_FALSE(library.has_value());
        CHECK(library.error().category == ErrorCategory::DriverFailure);
        CHECK(library.error().message.find("line 3") != std::string::npos);
        CHECK(library.error().message.find("without a threadgroup size") != std::string::npos);
    }
    destroyDevice(device);
}

TEST_CASE("a Null library whose compute line states a malformed or zero size is refused, naming the line", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const std::string_view size : { " ", " 0 1 1", " 1 0 1", " 1 1 0", " 01 1 1", " 1 1", " 1 1 1 1", " 1 1 x", " 4294967296 1 1" })
    {
        CAPTURE(size);
        const std::string text = std::format("rojorhi.null.shaderlibrary\nabi {}\nentry csMain compute{}\ndrawid\n", core::kShaderAbiVersion, size);
        const Result<ShaderLibrary> library = device.loadShaderLibrary(bytesOf(text), "null.library");
        REQUIRE_FALSE(library.has_value());
        CHECK(library.error().category == ErrorCategory::DriverFailure);
        CHECK(library.error().message.find("line 3") != std::string::npos);
        CHECK(library.error().message.find("threadgroup size") != std::string::npos);
    }
    destroyDevice(device);
}

TEST_CASE("a compute entry above the limits loads and leaves the library's other entries usable", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const uint32_t above = device.capabilities().limits.maxGroupSize[0] + 1;
    const std::vector<std::byte> blob = test::nullLibrary({ { "big", "compute", { above, 1, 1 } }, { "small", "compute" } });
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "null.library"), "shader library");
    CHECK(device.createPipeline(ComputePipelineDesc{ .compute = { library, "small" } }).has_value());
    destroyDevice(device);
}

TEST_CASE("createPipeline accepts a compute threadgroup at the Null device's own limits", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Limits limits = device.capabilities().limits;
    const uint32_t depth = limits.maxGroupSize[2];
    const std::array<std::array<uint32_t, 3>, 3> sizes{ {
        { limits.maxGroupSize[0], 1, 1 },
        { 1, limits.maxGroupSize[1], 1 },
        { limits.maxThreadsPerGroup / depth, 1, depth },
    } };
    for (const std::array<uint32_t, 3>& size : sizes)
    {
        CAPTURE(size[0], size[1], size[2]);
        const std::vector<std::byte> blob = test::nullLibrary({ { "csMain", "compute", size } });
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "null.library"), "shader library");
        CHECK(device.createPipeline(ComputePipelineDesc{ .compute = { library, "csMain" } }).has_value());
    }
    destroyDevice(device);
}

TEST_CASE("a Null library that repeats an entry name is a DriverFailure", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const auto& entries : { std::vector<test::LibraryEntry>{ { "main", "vertex" }, { "main", "vertex" } },
                                 std::vector<test::LibraryEntry>{ { "main", "vertex" }, { "main", "fragment" } } })
    {
        const Result<ShaderLibrary> library = device.loadShaderLibrary(test::nullLibrary(entries), "null.library");
        REQUIRE_FALSE(library.has_value());
        CHECK(library.error().category == ErrorCategory::DriverFailure);
    }
    destroyDevice(device);
}

TEST_CASE("a malformed Null library is an error and never a crash", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const std::string magic = "rojorhi.null.shaderlibrary";
    const std::vector<std::string> blobs{
        magic,
        magic + "\nabi \n",
        magic + "\nabi 1x\n",
        magic + "\nabi 99999999999999999999999999\n",
        std::format("{}\nabi {}\nentry  vertex\n", magic, core::kShaderAbiVersion),
        std::format("{}\nabi {}\nmain vertex\n", magic, core::kShaderAbiVersion),
        std::string(1 << 20, '\n'),
        std::string(1 << 20, '\xFF'),
    };
    for (const std::string& text : blobs)
    {
        const Result<ShaderLibrary> library = device.loadShaderLibrary(bytesOf(text), "null.library");
        CHECK_FALSE(library.has_value());
    }
    destroyDevice(device);
}

TEST_CASE("every rule-built Null library loads", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const std::string_view name : kConformanceShaders)
    {
        INFO(name);
        const std::vector<std::byte> blob = test::shaderLibraryFile(name);
        const Result<ShaderLibrary> library = device.loadShaderLibrary(blob, "null.library");
        CHECK(library.has_value());
        if (!library.has_value())
        {
            continue;
        }
        if (name == "DispatchOracle")
        {
            const Result<Pipeline> pipeline = device.createPipeline(ComputePipelineDesc{ .compute = { *library, "gridMain" } });
            CHECK(pipeline.has_value());
            if (pipeline.has_value())
            {
                device.destroy(*pipeline);
            }
        }
        device.destroy(*library);
    }
    destroyDevice(device);
}
