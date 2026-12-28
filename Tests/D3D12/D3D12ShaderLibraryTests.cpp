//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12ShaderLibraryTests.cpp
/// @brief Tests parsing RojoRHI shader libraries for the D3D12 backend: the container rules and each entry's DXIL slice.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Pipelines.h"
#include "D3D12Device.h"
#include "D3D12Pipelines.h"
#include "ShaderList.h"
#include "Support/Backend.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    std::vector<std::byte> bytesOf(std::string_view text)
    {
        const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
        return { bytes, bytes + text.size() };
    }

    // `DXBC`, then `fill` repeated.
    std::string fakeDxil(size_t size, char fill)
    {
        return std::string("DXBC").append(size - 4, fill);
    }

    std::string goodAbi()
    {
        return std::to_string(core::kShaderAbiVersion);
    }

    std::vector<std::byte> blobOf(std::string_view abi, std::string_view entries, std::string_view total, std::string_view payload)
    {
        return bytesOf(std::format("rojorhi.d3d12.shaderlibrary\nabi {}\n{}dxil {}\n{}", abi, entries, total, payload));
    }

    void checkRefused(const std::vector<std::byte>& blob, ErrorCategory category, std::string_view text)
    {
        const Result<d3d12::LibraryHeader> result = d3d12::parseShaderLibrary(blob);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().category == category);
        CHECK_THAT(result.error().message, Catch::Matchers::ContainsSubstring(std::string(text)));
    }

    void checkEntries(std::string_view entries, std::string_view payload, std::string_view text)
    {
        checkRefused(blobOf(goodAbi(), entries, std::to_string(payload.size()), payload), ErrorCategory::DriverFailure, text);
    }

    const std::string kDxil = fakeDxil(8, 'a');
} // namespace

TEST_CASE("parseShaderLibrary reads entries, stages, sizes and each entry's DXIL slice", "[d3d12]")
{
    const std::string vertex = fakeDxil(8, 'v');
    const std::string compute = fakeDxil(12, 'c');
    const std::string entries = "entry vsMain vertex 0 0 0 8\nentry csMain compute 8 4 1 12\n";
    const std::vector<std::byte> blob = blobOf(goodAbi(), entries, "20", vertex + compute);
    const Result<d3d12::LibraryHeader> result = d3d12::parseShaderLibrary(blob);
    REQUIRE(result.has_value());
    CHECK(result->abi == core::kShaderAbiVersion);
    REQUIRE(result->entries.size() == 2);
    CHECK(result->entries[0].name == "vsMain");
    CHECK(result->entries[0].stage == core::ShaderStage::Vertex);
    CHECK(result->entries[0].size == std::array<uint32_t, 3>{ 0, 0, 0 });
    CHECK(result->entries[1].name == "csMain");
    CHECK(result->entries[1].stage == core::ShaderStage::Compute);
    CHECK(result->entries[1].size == std::array<uint32_t, 3>{ 8, 4, 1 });
    const auto text = [](std::span<const std::byte> bytes) { return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()); };
    CHECK(text(result->entries[0].code) == vertex);
    CHECK(text(result->entries[1].code) == compute);
    CHECK(result->entries[0].code.data() == blob.data() + blob.size() - 20);
}

TEST_CASE("a library stamped with another ABI is ShaderAbiMismatch before a malformed entry line", "[d3d12]")
{
    const std::string wrongAbi = std::to_string(core::kShaderAbiVersion + 1);
    checkRefused(blobOf(wrongAbi, "entry a vertex 0 0 0 8 extra\n", "8", kDxil), ErrorCategory::ShaderAbiMismatch, "ABI version " + wrongAbi);
}

TEST_CASE("a Metal 4 library, a Null library and a bare DXIL container are DriverFailure, not built for the D3D12 backend", "[d3d12]")
{
    const std::string_view text = "not built for the D3D12 backend";
    checkRefused(bytesOf("rojorhi.metal4.shaderlibrary\nabi 1\n"), ErrorCategory::DriverFailure, text);
    checkRefused(bytesOf("rojorhi.null.shaderlibrary\nabi 1\nentry vsMain vertex\n"), ErrorCategory::DriverFailure, text);
    checkRefused(bytesOf(kDxil), ErrorCategory::DriverFailure, text);
    checkRefused({}, ErrorCategory::DriverFailure, text);
}

TEST_CASE("entry byte counts that do not sum to the dxil line are DriverFailure naming the line", "[d3d12]")
{
    checkRefused(blobOf(goodAbi(), "entry a vertex 0 0 0 8\n", "16", kDxil + kDxil), ErrorCategory::DriverFailure, "line 4");
    checkRefused(blobOf(goodAbi(), "entry a vertex 0 0 0 8\n", "16", kDxil + kDxil), ErrorCategory::DriverFailure, "add up to 8");
}

TEST_CASE("a dxil count past the end of the blob is DriverFailure, and so is one short of it", "[d3d12]")
{
    checkRefused(blobOf(goodAbi(), "entry a vertex 0 0 0 16\n", "16", kDxil), ErrorCategory::DriverFailure, "but 8 follow");
    checkRefused(blobOf(goodAbi(), "entry a vertex 0 0 0 8\n", "8", kDxil + "x"), ErrorCategory::DriverFailure, "but 9 follow");
}

TEST_CASE("an entry whose bytes do not start DXBC is DriverFailure naming the entry", "[d3d12]")
{
    checkEntries("entry good vertex 0 0 0 8\nentry bad fragment 0 0 0 8\n", kDxil + "DXBX....", "\"bad\"");
    checkEntries("entry tiny vertex 0 0 0 3\n", "DXB", "\"tiny\"");
}

TEST_CASE(
    "six-token entry lines, an unknown stage, a repeated name, a non-canonical number, a zero compute size and a nonzero "
    "vertex size are each DriverFailure",
    "[d3d12]"
)
{
    checkEntries("entry a vertex 0 0 0\n", kDxil, "line 3: is not `entry");
    checkEntries("entry a geometry 0 0 0 8\n", kDxil, "unknown stage \"geometry\"");
    checkEntries("entry a vertex 0 0 0 4\nentry a vertex 0 0 0 4\n", "DXBCDXBC", "repeats the entry name \"a\"");
    checkEntries("entry a vertex 0 0 0 08\n", kDxil, "not a canonical number");
    checkEntries("entry a compute 0 1 1 8\n", kDxil, "at least 1 on every axis");
    checkEntries("entry a vertex 1 0 0 8\n", kDxil, "to be 0 0 0");
}

TEST_CASE("no entry line, and no dxil line, are DriverFailure", "[d3d12]")
{
    checkRefused(bytesOf(std::format("rojorhi.d3d12.shaderlibrary\nabi {}\ndxil 0\n", goodAbi())), ErrorCategory::DriverFailure, "no entry line");
    checkRefused(
        bytesOf(std::format("rojorhi.d3d12.shaderlibrary\nabi {}\nentry a vertex 0 0 0 8\n", goodAbi())), ErrorCategory::DriverFailure, "no `dxil <bytes>` line"
    );
}

TEST_CASE("a malformed or missing second line is DriverFailure naming line 2", "[d3d12]")
{
    checkRefused(bytesOf("rojorhi.d3d12.shaderlibrary\nabi 01\n"), ErrorCategory::DriverFailure, "line 2");
    checkRefused(bytesOf("rojorhi.d3d12.shaderlibrary\nabi\n"), ErrorCategory::DriverFailure, "line 2");
    checkRefused(bytesOf("rojorhi.d3d12.shaderlibrary\n"), ErrorCategory::DriverFailure, "line 2");
}

TEST_CASE("the drawid line names the entries that read the draw identifier, and without one every entry does", "[d3d12]")
{
    const std::string entries = "entry vsMain vertex 0 0 0 8\nentry fsMain fragment 0 0 0 8\nentry tsMain task "
                                "1 1 1 8\nentry msMain mesh 1 1 1 8\n";
    const std::string payload = kDxil + kDxil + kDxil + kDxil;
    const auto reads = [&](std::string_view line) {
        const Result<d3d12::LibraryHeader> result = d3d12::parseShaderLibrary(blobOf(goodAbi(), entries + std::string(line), "32", payload));
        REQUIRE(result.has_value());
        std::vector<bool> flags;
        for (const d3d12::LibraryEntry& entry : result->entries)
        {
            flags.push_back(entry.readsDrawId);
        }
        return flags;
    };
    CHECK(reads("drawid vsMain msMain\n") == std::vector<bool>{ true, false, false, true });
    CHECK(reads("drawid\n") == std::vector<bool>{ false, false, false, false });
    // A library packaged before 1.1 carries no line.
    CHECK(reads("") == std::vector<bool>{ true, true, true, true });
}

TEST_CASE("DrawOracle as built today parses with only its reading vertex entry named", "[d3d12]")
{
    if (!kD3D12LibrariesBuilt)
    {
        SKIP("the build had no DXC");
    }
    const Result<d3d12::LibraryHeader> result = d3d12::parseShaderLibrary(test::shaderLibraryFile("DrawOracle"));
    REQUIRE(result.has_value());
    std::vector<bool> flags;
    for (const d3d12::LibraryEntry& entry : result->entries)
    {
        flags.push_back(entry.readsDrawId);
    }
    CHECK(flags == std::vector<bool>{ true, false, false, false });
}

TEST_CASE("loadShaderLibrary carries each entry's drawid flag into Core's records, the pipeline's included", "[d3d12]")
{
    REQUIRE(kD3D12LibrariesBuilt);
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    core::DeviceCore& core = DeviceImpl::of(*created).core;
    const auto entryReads = [&](ShaderLibrary library) {
        std::vector<bool> flags;
        for (const core::ShaderEntryRecord& entry : core.pool<ShaderLibrary>().lookup(library).record->entries)
        {
            flags.push_back(entry.readsDrawId);
        }
        return flags;
    };
    const auto pipelineReads = [&](ShaderLibrary library, std::string_view vertex, std::string_view fragment) {
        const std::array targets{ ColorTarget{ .format = Format::RGBA16Float } };
        const Result<Pipeline> pipeline = created->createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, vertex }, .fragment = { library, fragment }, .colors = targets, .label = "test.drawIdOracle" }
        );
        REQUIRE(pipeline.has_value());
        return core.pool<Pipeline>().lookup(*pipeline).record->readsDrawId;
    };
    const std::vector<std::byte> today = test::shaderLibraryFile("DrawOracle");
    const Result<ShaderLibrary> current = created->loadShaderLibrary(today, "test.drawOracle");
    REQUIRE(current.has_value());
    CHECK(entryReads(*current) == std::vector<bool>{ true, false, false, false });
    CHECK(pipelineReads(*current, "oracleVertexMain", "oracleFragmentMain"));
    CHECK_FALSE(pipelineReads(*current, "fullscreenVertexMain", "solidFragmentMain"));
    destroyDevice(*created);
}

TEST_CASE("a malformed drawid line is DriverFailure naming its line", "[d3d12]")
{
    const std::string entries = "entry vsMain vertex 0 0 0 8\nentry fsMain fragment 0 0 0 8\nentry csMain compute 1 1 1 8\n";
    const std::string payload = kDxil + kDxil + kDxil;
    const auto refused = [&](std::string_view tail, std::string_view text) {
        checkRefused(blobOf(goodAbi(), entries + std::string(tail), "24", payload), ErrorCategory::DriverFailure, text);
    };
    refused("drawid vsMain\ndrawid\n", "line 7: is a second `drawid` line, after line 6");
    refused("drawid vsMain vsMain\n", "line 6: the `drawid` line names \"vsMain\" twice");
    refused("drawid otherMain\n", "line 6: the `drawid` line names \"otherMain\", which is no entry of the library");
    refused("drawid fsMain\n", "line 6: the `drawid` line names the fragment entry \"fsMain\"");
    refused("drawid csMain\n", "line 6: the `drawid` line names the compute entry \"csMain\"");
    refused("drawid vsMain \n", "line 6: the `drawid` line has an empty name");
    // The line comes after the last entry line, so a library of no entries carries none.
    checkRefused(blobOf(goodAbi(), "drawid\n", "0", ""), ErrorCategory::DriverFailure, "line 3: is a `drawid` line before any `entry` line");
    // An entry line after the drawid line, with the byte counts still adding up.
    checkRefused(
        blobOf(goodAbi(), "entry vsMain vertex 0 0 0 8\ndrawid\nentry fsMain fragment 0 0 0 8\n", "16", kDxil + kDxil),
        ErrorCategory::DriverFailure,
        "line 5: follows the `drawid` line of line 4"
    );
}

TEST_CASE("the float16 line names entries of any stage, and without one no entry needs float16", "[d3d12]")
{
    const std::string entries = "entry vsMain vertex 0 0 0 8\nentry fsMain fragment 0 0 0 8\nentry csMain compute 1 1 1 8\n";
    const std::string payload = kDxil + kDxil + kDxil;
    const auto needs = [&](std::string_view tail) {
        const std::vector<std::byte> blob = blobOf(goodAbi(), entries + std::string(tail), "24", payload);
        const Result<d3d12::LibraryHeader> result = d3d12::parseShaderLibrary(blob);
        REQUIRE(result.has_value());
        std::vector<bool> flags;
        for (const d3d12::LibraryEntry& entry : result->entries)
        {
            flags.push_back(entry.usesFloat16);
        }
        CHECK(result->entries[2].code.data() == blob.data() + blob.size() - kDxil.size());
        return flags;
    };
    CHECK(needs("drawid\nfloat16 fsMain csMain\n") == std::vector<bool>{ false, true, true });
    CHECK(needs("drawid vsMain\nfloat16 vsMain\n") == std::vector<bool>{ true, false, false });
    CHECK(needs("drawid\nfloat16\n") == std::vector<bool>{ false, false, false });
    // A library packaged before the line, or of which no entry needs the bit.
    CHECK(needs("drawid\n") == std::vector<bool>{ false, false, false });
    CHECK(needs("") == std::vector<bool>{ false, false, false });
}

TEST_CASE("a malformed float16 line is DriverFailure naming its line", "[d3d12]")
{
    const std::string entries = "entry vsMain vertex 0 0 0 8\nentry csMain compute 1 1 1 8\n";
    const std::string payload = kDxil + kDxil;
    const auto refused = [&](std::string_view tail, std::string_view text) {
        checkRefused(blobOf(goodAbi(), entries + std::string(tail), "16", payload), ErrorCategory::DriverFailure, text);
    };
    refused("float16 vsMain\n", "line 5: is a `float16` line, but no `drawid` line precedes it");
    refused("drawid\nfloat16 vsMain\nfloat16 vsMain\n", "line 7: is a second `float16` line, after line 6");
    refused("drawid\nfloat16 otherMain\n", "line 6: the `float16` line names \"otherMain\", which is no entry of the library");
    refused("drawid\nfloat16 vsMain vsMain\n", "line 6: the `float16` line names \"vsMain\" twice");
    refused("drawid\nfloat16 vsMain \n", "line 6: the `float16` line has an empty name");
}

TEST_CASE("loadShaderLibrary records the entries the float16 line names", "[d3d12]")
{
    REQUIRE(kD3D12LibrariesBuilt);
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    core::DeviceCore& core = DeviceImpl::of(*created).core;
    const Result<ShaderLibrary> library = created->loadShaderLibrary(test::shaderLibraryFile("AbiFloat16"), "test.float16");
    REQUIRE(library.has_value());
    std::vector<bool> flags;
    for (const core::ShaderEntryRecord& entry : core.pool<ShaderLibrary>().lookup(*library).record->entries)
    {
        flags.push_back(entry.usesFloat16);
    }
    CHECK(flags == std::vector<bool>{ true, false, true, false });
    destroyDevice(*created);
}

TEST_CASE("a library stamped with another ABI is ShaderAbiMismatch before a malformed drawid line", "[d3d12]")
{
    const std::string wrongAbi = std::to_string(core::kShaderAbiVersion + 1);
    checkRefused(
        blobOf(wrongAbi, "entry a vertex 0 0 0 8\ndrawid otherMain\ndrawid\n", "8", kDxil), ErrorCategory::ShaderAbiMismatch, "ABI version " + wrongAbi
    );
}

TEST_CASE("loadShaderLibrary keeps each entry's DXIL from Standard.d3d12lib and the library retires with its frame", "[d3d12]")
{
    REQUIRE(kD3D12LibrariesBuilt);
    DeviceDesc desc;
    desc.framesInFlight = 2;
    Result<Device> created = createDevice(desc);
    REQUIRE(created.has_value());
    core::DeviceCore& core = DeviceImpl::of(*created).core;
    const size_t before = core.pool<ShaderLibrary>().liveCount();
    const std::vector<std::byte> blob = test::standardLibrary();
    const Result<d3d12::LibraryHeader> header = d3d12::parseShaderLibrary(blob);
    REQUIRE(header.has_value());
    const Result<ShaderLibrary> library = created->loadShaderLibrary(blob, "test.library");
    REQUIRE(library.has_value());
    CHECK(core.pool<ShaderLibrary>().liveCount() == before + 1);
    const core::ShaderLibraryRecord* record = core.pool<ShaderLibrary>().lookup(*library).record;
    REQUIRE(record != nullptr);
    REQUIRE(record->entries.size() == header->entries.size());
    const auto* payload = static_cast<const d3d12::LibraryPayload*>(core.pool<ShaderLibrary>().native(*library));
    REQUIRE(payload != nullptr);
    REQUIRE(payload->ranges.size() == header->entries.size());
    for (size_t i = 0; i < header->entries.size(); ++i)
    {
        CHECK(record->entries[i].name == header->entries[i].name);
        CHECK(record->entries[i].stage == header->entries[i].stage);
        const std::span<const std::byte> bytecode = payload->bytecode(i);
        REQUIRE(bytecode.size() == header->entries[i].code.size());
        CHECK(std::equal(bytecode.begin(), bytecode.end(), header->entries[i].code.begin()));
        // The payload is its own copy: the blob the caller passes is not referenced after the call.
        CHECK(bytecode.data() != header->entries[i].code.data());
    }
    const uint64_t retired = created->counters().deferredDestructionsRetired;
    created->destroy(*library);
    for (int frame = 0; frame < 3; ++frame)
    {
        created->beginFrame();
        created->endFrame();
    }
    CHECK(core.pool<ShaderLibrary>().liveCount() == before);
    // Other deferred work may retire in the same frames, so the library is at least one of them.
    CHECK(created->counters().deferredDestructionsRetired >= retired + 1);
    destroyDevice(*created);
}

TEST_CASE("the colorreads lines record each fragment entry's mask after every other header line", "[d3d12]")
{
    const std::string entries = "entry vsMain vertex 0 0 0 8\nentry fsOne fragment 0 0 0 8\nentry fsTwo fragment 0 0 0 8\nentry csMain compute 1 1 1 8\n";
    const std::string payload = kDxil + kDxil + kDxil + kDxil;
    const auto masksOf = [&](std::string_view tail) {
        const std::vector<std::byte> blob = blobOf(goodAbi(), entries + std::string(tail), "32", payload);
        const Result<d3d12::LibraryHeader> result = d3d12::parseShaderLibrary(blob);
        REQUIRE(result.has_value());
        std::vector<uint32_t> masks;
        for (const d3d12::LibraryEntry& entry : result->entries)
        {
            masks.push_back(entry.colorReads);
        }
        CHECK(result->entries[3].code.data() == blob.data() + blob.size() - kDxil.size());
        return masks;
    };
    CHECK(masksOf("") == std::vector<uint32_t>{ 0, 0, 0, 0 });
    CHECK(masksOf("drawid\n") == std::vector<uint32_t>{ 0, 0, 0, 0 });
    CHECK(masksOf("colorreads fsOne 1\n") == std::vector<uint32_t>{ 0, 1, 0, 0 });
    CHECK(masksOf("drawid\ncolorreads fsOne 1\n") == std::vector<uint32_t>{ 0, 1, 0, 0 });
    CHECK(masksOf("drawid\ncolorreads fsOne 1\ncolorreads fsTwo 15\n") == std::vector<uint32_t>{ 0, 1, 15, 0 });
    CHECK(masksOf("drawid vsMain\nfloat16 csMain\ncolorreads fsOne 1\ncolorreads fsTwo 15\n") == std::vector<uint32_t>{ 0, 1, 15, 0 });
}

TEST_CASE("a malformed colorreads line is DriverFailure naming its line", "[d3d12]")
{
    const std::string entries = "entry vsMain vertex 0 0 0 8\nentry fsOne fragment 0 0 0 8\nentry fsTwo fragment 0 0 0 8\nentry csMain compute 1 1 1 8\n";
    const std::string payload = kDxil + kDxil + kDxil + kDxil;
    const auto refused = [&](std::string_view tail, std::string_view text) {
        checkRefused(blobOf(goodAbi(), entries + std::string(tail), "32", payload), ErrorCategory::DriverFailure, text);
    };
    checkRefused(blobOf(goodAbi(), "colorreads fsOne 1\n", "0", ""), ErrorCategory::DriverFailure, "line 3: is a `colorreads` line before any `entry` line");
    // The entry lines are lines 3 to 6, so `drawid` is line 7 and the first `colorreads` line is line 8.
    refused("drawid\ncolorreads fsOne 1\ncolorreads fsOne 2\n", "line 9: the `colorreads` line names \"fsOne\" twice");
    refused("drawid\ncolorreads otherMain 1\n", "line 8: the `colorreads` line names \"otherMain\", which is no entry of the library");
    refused("drawid\ncolorreads vsMain 1\n", "line 8: the `colorreads` line names the vertex entry \"vsMain\", which is no fragment entry");
    refused("drawid\ncolorreads csMain 1\n", "line 8: the `colorreads` line names the compute entry \"csMain\", which is no fragment entry");
    refused("drawid\ncolorreads\n", "line 8: the `colorreads` line is not `colorreads <name> <mask>`");
    refused("drawid\ncolorreads fsOne\n", "line 8: the `colorreads` line is not `colorreads <name> <mask>`");
    refused("drawid\ncolorreads  fsOne 1\n", "line 8: the `colorreads` line has an empty name");
    refused("drawid\ncolorreads fsOne \n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"\", which is not a canonical number from 1 to 15");
    refused("drawid\ncolorreads fsOne 1 2\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"1 2\", which is not a canonical number from 1 to 15");
    refused("drawid\ncolorreads fsOne 1 \n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"1 \", which is not a canonical number from 1 to 15");
    refused("drawid\ncolorreads fsOne 0\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"0\", which is not a canonical number from 1 to 15");
    refused("drawid\ncolorreads fsOne 01\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"01\", which is not a canonical number from 1 to 15");
    refused("drawid\ncolorreads fsOne 16\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"16\", which is not a canonical number from 1 to 15");
    refused("drawid\ncolorreads fsOne -1\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"-1\", which is not a canonical number from 1 to 15");
    refused("drawid\ncolorreads fsOne +1\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"+1\", which is not a canonical number from 1 to 15");
    refused("drawid\ncolorreads fsOne 1a\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"1a\", which is not a canonical number from 1 to 15");
    refused("colorreads fsOne 1\ndrawid\n", "line 8: follows the `colorreads` line of line 7");
    refused("drawid\ncolorreads fsOne 1\nfloat16\n", "line 9: follows the `colorreads` line of line 8");
    refused("drawid\ncolorreads fsOne 1\nentry lateMain fragment 0 0 0 8\n", "line 9: follows the `colorreads` line of line 8");
    refused("drawid\ncolorreads fsOne 1\nextra\n", "line 9: follows the `colorreads` line of line 8");
}

TEST_CASE("loadShaderLibrary records each entry's colorreads mask from a D3D12 library", "[d3d12]")
{
    REQUIRE(kD3D12LibrariesBuilt);
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    std::vector<std::byte> blob = test::standardLibrary();
    const std::string_view text(reinterpret_cast<const char*>(blob.data()), blob.size());
    const size_t at = text.find("\ndxil ");
    REQUIRE(at != std::string_view::npos);
    constexpr std::string_view kLine = "colorreads fsMain 1\n";
    const auto* bytes = reinterpret_cast<const std::byte*>(kLine.data());
    blob.insert(blob.begin() + static_cast<std::ptrdiff_t>(at + 1), bytes, bytes + kLine.size());

    const Result<ShaderLibrary> library = created->loadShaderLibrary(blob, "test.colorreads");
    REQUIRE(library.has_value());
    core::DeviceCore& core = DeviceImpl::of(*created).core;
    bool sawFragment = false;
    for (const core::ShaderEntryRecord& entry : core.pool<ShaderLibrary>().lookup(*library).record->entries)
    {
        if (entry.stage == core::ShaderStage::Fragment && entry.name == "fsMain")
        {
            sawFragment = true;
            CHECK(entry.colorReads == 1);
        }
        else
        {
            CHECK(entry.colorReads == 0);
        }
    }
    CHECK(sawFragment);
    created->destroy(*library);
    destroyDevice(*created);
}
