//----------------------------------------------------------------------------------------------------------------------
/// @file ShaderLibraryFormatCoreTests.cpp
/// @brief Tests the shared reader of the packaged library form, in a test form: what each backend's form sets.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Pipelines.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    std::vector<std::byte> bytesOf(std::string_view text)
    {
        const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
        return { bytes, bytes + text.size() };
    }

    // A slice the test form accepts starts with `ok`.
    std::optional<std::string> checkTest(const core::LibraryEntry& entry)
    {
        if (entry.code.size() >= 2 && static_cast<char>(entry.code[0]) == 'o' && static_cast<char>(entry.code[1]) == 'k')
        {
            return std::nullopt;
        }
        return std::format("gives \"{}\" bytes that are not ok", entry.name);
    }

    constexpr core::LibraryFormat kOptional{ .magic = "rojorhi.test.shaderlibrary", .backend = "Test", .payload = "code", .checkEntry = checkTest };
    constexpr core::LibraryFormat kRequired{
        .magic = "rojorhi.test.shaderlibrary", .backend = "Test", .payload = "code", .requiresDrawId = true, .checkEntry = checkTest
    };
    constexpr core::LibraryFormat kWrites{
        .magic = "rojorhi.test.shaderlibrary", .backend = "Test", .payload = "code", .requiresDrawId = true, .takesVertexWrites = true, .checkEntry = checkTest
    };
    constexpr core::LibraryFormat kRequiresWrites{ .magic = "rojorhi.test.shaderlibrary",
                                                   .backend = "Test",
                                                   .payload = "code",
                                                   .requiresDrawId = true,
                                                   .takesVertexWrites = true,
                                                   .requiresVertexWrites = true,
                                                   .checkEntry = checkTest };

    constexpr core::LibraryFormat kSizes{ .magic = "rojorhi.test.shaderlibrary",
                                          .backend = "Test",
                                          .payload = "code",
                                          .requiresDrawId = true,
                                          .takesVertexWrites = true,
                                          .requiresPointSize = true,
                                          .checkEntry = checkTest };

    constexpr core::LibraryFormat kHalves{
        .magic = "rojorhi.test.shaderlibrary", .backend = "Test", .payload = "code", .requiresDrawId = true, .takesFloat16 = true, .checkEntry = checkTest
    };

    constexpr core::LibraryFormat kWaves{
        .magic = "rojorhi.test.shaderlibrary", .backend = "Test", .payload = "code", .requiresDrawId = true, .takesWaves = true, .checkEntry = checkTest
    };

    // Two entries of 4 bytes each: `okv1` for a vertex entry and `okc1` for a compute one, then `tail`, then the payload.
    std::vector<std::byte> blobOf(std::string_view tail, std::string_view payload = "okv1okc1")
    {
        return bytesOf(
            std::format(
                "rojorhi.test.shaderlibrary\nabi {}\nentry vsMain vertex 0 0 0 4\nentry csMain compute 8 1 1 4\n{}code {}\n{}",
                core::kShaderAbiVersion,
                tail,
                payload.size(),
                payload
            )
        );
    }

    void checkRefused(const std::vector<std::byte>& blob, const core::LibraryFormat& format, ErrorCategory category, std::string_view text)
    {
        const Result<core::LibraryHeader> result = core::parseShaderLibrary(blob, format);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().category == category);
        CHECK_THAT(result.error().message, Catch::Matchers::ContainsSubstring(std::string(text)));
    }
} // namespace

TEST_CASE("the shared library reader reads a form's entries, its drawid line and each entry's code slice", "[core]")
{
    const std::vector<std::byte> blob = blobOf("drawid vsMain\n");
    const Result<core::LibraryHeader> header = core::parseShaderLibrary(blob, kRequired);
    REQUIRE(header.has_value());
    CHECK(header->abi == core::kShaderAbiVersion);
    REQUIRE(header->entries.size() == 2);
    CHECK(header->entries[0].name == "vsMain");
    CHECK(header->entries[0].stage == core::ShaderStage::Vertex);
    CHECK(header->entries[0].readsDrawId);
    CHECK(header->entries[1].size == std::array<uint32_t, 3>{ 8, 1, 1 });
    CHECK_FALSE(header->entries[1].readsDrawId);
    CHECK(header->entries[1].code.size() == 4);
    CHECK(header->entries[1].code.data() == blob.data() + blob.size() - 4);
}

TEST_CASE("the shared library reader names the form's backend and payload word in its errors", "[core]")
{
    checkRefused(bytesOf("rojorhi.d3d12.shaderlibrary\nabi 3\n"), kOptional, ErrorCategory::DriverFailure, "not built for the Test backend");
    checkRefused(blobOf("", "okv1okc"), kOptional, ErrorCategory::DriverFailure, "malformed Test shader library");
    checkRefused(blobOf("", "okv1okc"), kOptional, ErrorCategory::DriverFailure, "declares 7 code bytes");
    checkRefused(
        bytesOf(std::format("rojorhi.test.shaderlibrary\nabi {}\nentry vsMain vertex 0 0 0 4\n", core::kShaderAbiVersion)),
        kOptional,
        ErrorCategory::DriverFailure,
        "no `code <bytes>` line"
    );
}

TEST_CASE("the shared library reader gives each slice to the form's check and names the entry's line", "[core]")
{
    checkRefused(blobOf("", "okv1nope"), kOptional, ErrorCategory::DriverFailure, "line 4: gives \"csMain\" bytes that are not ok");
}

TEST_CASE("a form that requires the drawid line refuses a library without one, and another form takes every entry to read", "[core]")
{
    checkRefused(blobOf(""), kRequired, ErrorCategory::DriverFailure, "no `drawid` line precedes it, which a Test library requires");
    const Result<core::LibraryHeader> header = core::parseShaderLibrary(blobOf(""), kOptional);
    REQUIRE(header.has_value());
    CHECK(header->entries[0].readsDrawId);
}

TEST_CASE("a form that takes the vertexwrites line reads it after the drawid line, and another form refuses it", "[core]")
{
    const std::vector<std::byte> blob = blobOf("drawid\nvertexwrites vsMain\n");
    const Result<core::LibraryHeader> header = core::parseShaderLibrary(blob, kWrites);
    REQUIRE(header.has_value());
    CHECK(header->entries[0].vertexWrites);
    CHECK_FALSE(header->entries[1].vertexWrites);
    CHECK(header->entries[1].code.data() == blob.data() + blob.size() - 4);
    const Result<core::LibraryHeader> none = core::parseShaderLibrary(blobOf("drawid\n"), kWrites);
    REQUIRE(none.has_value());
    CHECK_FALSE(none->entries[0].vertexWrites);
    // The line with no name names no entry.
    const Result<core::LibraryHeader> empty = core::parseShaderLibrary(blobOf("drawid\nvertexwrites\n"), kWrites);
    REQUIRE(empty.has_value());
    CHECK_FALSE(empty->entries[0].vertexWrites);
    checkRefused(blob, kRequired, ErrorCategory::DriverFailure, "line 6: follows the `drawid` line of line 5");
}

TEST_CASE("a form that requires the vertexwrites line refuses a library without one, and takes it without a name", "[core]")
{
    checkRefused(
        blobOf("drawid\n"),
        kRequiresWrites,
        ErrorCategory::DriverFailure,
        "line 6: is the `code` line, but no `vertexwrites` line precedes it, which a library whose first line is `rojorhi.test.shaderlibrary` requires"
    );
    const Result<core::LibraryHeader> bare = core::parseShaderLibrary(blobOf("drawid\nvertexwrites\n"), kRequiresWrites);
    REQUIRE(bare.has_value());
    CHECK_FALSE(bare->entries[0].vertexWrites);
    CHECK_FALSE(bare->entries[1].vertexWrites);
}

TEST_CASE("a malformed vertexwrites line is refused, naming its line", "[core]")
{
    // The entry lines are lines 3 and 4.
    const std::array<std::pair<std::string_view, std::string_view>, 6> cases{ {
        { "vertexwrites vsMain\n", "line 5: is a `vertexwrites` line, but no `drawid` line precedes it" },
        { "drawid\nvertexwrites vsMain\nvertexwrites vsMain\n", "line 7: is a second `vertexwrites` line, after line 6" },
        { "drawid\nvertexwrites csMain\n", "line 6: the `vertexwrites` line names the compute entry \"csMain\", which is no vertex entry" },
        { "drawid\nvertexwrites otherMain\n", "line 6: the `vertexwrites` line names \"otherMain\", which is no entry of the library" },
        { "drawid\nvertexwrites vsMain \n", "line 6: the `vertexwrites` line has an empty name" },
        { "drawid\nvertexwrites vsMain\ndrawid\n", "line 7: is a second `drawid` line, after line 5" },
    } };
    for (const auto& [tail, message] : cases)
    {
        INFO(tail);
        checkRefused(blobOf(tail), kWrites, ErrorCategory::DriverFailure, message);
    }
}

TEST_CASE("a form that requires the pointsize line reads it on either side of the vertexwrites line, and another form refuses it", "[core]")
{
    for (const std::string_view tail : { "drawid\npointsize vsMain\n", "drawid\nvertexwrites\npointsize vsMain\n", "drawid\npointsize vsMain\nvertexwrites\n" })
    {
        INFO(tail);
        const Result<core::LibraryHeader> header = core::parseShaderLibrary(blobOf(tail), kSizes);
        REQUIRE(header.has_value());
        CHECK(header->entries[0].writesPointSize);
        CHECK_FALSE(header->entries[1].writesPointSize);
        CHECK_FALSE(header->entries[0].vertexWrites);
    }
    // Neither line clears what the other set; the line with no name names no entry.
    const Result<core::LibraryHeader> writes = core::parseShaderLibrary(blobOf("drawid\nvertexwrites vsMain\npointsize\n"), kSizes);
    REQUIRE(writes.has_value());
    CHECK(writes->entries[0].vertexWrites);
    CHECK_FALSE(writes->entries[0].writesPointSize);
    checkRefused(
        blobOf("drawid\n"),
        kSizes,
        ErrorCategory::DriverFailure,
        "line 6: is the `code` line, but no `pointsize` line precedes it, which a library whose first line is `rojorhi.test.shaderlibrary` requires"
    );
    checkRefused(blobOf("drawid\npointsize vsMain\n"), kWrites, ErrorCategory::DriverFailure, "line 6: follows the `drawid` line of line 5");
}

TEST_CASE("a malformed pointsize line is refused, naming its line", "[core]")
{
    const std::array<std::pair<std::string_view, std::string_view>, 5> cases{ {
        { "pointsize vsMain\n", "line 5: is a `pointsize` line, but no `drawid` line precedes it" },
        { "drawid\npointsize vsMain\npointsize vsMain\n", "line 7: is a second `pointsize` line, after line 6" },
        { "drawid\npointsize csMain\n", "line 6: the `pointsize` line names the compute entry \"csMain\", which is no vertex entry" },
        { "drawid\npointsize otherMain\n", "line 6: the `pointsize` line names \"otherMain\", which is no entry of the library" },
        { "drawid\npointsize vsMain \n", "line 6: the `pointsize` line has an empty name" },
    } };
    for (const auto& [tail, message] : cases)
    {
        INFO(tail);
        checkRefused(blobOf(tail), kSizes, ErrorCategory::DriverFailure, message);
    }
}

TEST_CASE("the shared library reader reports another ABI stamp as ShaderAbiMismatch before the entry lines", "[core]")
{
    checkRefused(bytesOf("rojorhi.test.shaderlibrary\nabi 99\nentry broken\n"), kRequired, ErrorCategory::ShaderAbiMismatch, "ABI version 99");
}

TEST_CASE("a form that takes the float16 line reads it, naming an entry of any stage, and another form refuses it", "[core]")
{
    const std::vector<std::byte> blob = blobOf("drawid\nfloat16 vsMain csMain\n");
    const Result<core::LibraryHeader> header = core::parseShaderLibrary(blob, kHalves);
    REQUIRE(header.has_value());
    CHECK(header->entries[0].usesFloat16);
    CHECK(header->entries[1].usesFloat16);
    CHECK(header->entries[1].code.data() == blob.data() + blob.size() - 4);
    for (const std::string_view tail : { "drawid\n", "drawid\nfloat16\n" })
    {
        INFO(tail);
        const Result<core::LibraryHeader> none = core::parseShaderLibrary(blobOf(tail), kHalves);
        REQUIRE(none.has_value());
        CHECK_FALSE(none->entries[0].usesFloat16);
        CHECK_FALSE(none->entries[1].usesFloat16);
    }
    checkRefused(blob, kRequired, ErrorCategory::DriverFailure, "line 6: follows the `drawid` line of line 5");
    checkRefused(blob, kWrites, ErrorCategory::DriverFailure, "line 6: follows the `drawid` line of line 5");
}

TEST_CASE("the float16 line stands on either side of the lines a form requires, and satisfies neither", "[core]")
{
    constexpr core::LibraryFormat kAll{ .magic = "rojorhi.test.shaderlibrary",
                                        .backend = "Test",
                                        .payload = "code",
                                        .requiresDrawId = true,
                                        .takesVertexWrites = true,
                                        .requiresVertexWrites = true,
                                        .requiresPointSize = true,
                                        .takesFloat16 = true,
                                        .checkEntry = checkTest };
    for (const std::string_view tail : { "drawid\nfloat16 csMain\nvertexwrites\npointsize\n",
                                         "drawid\nvertexwrites\nfloat16 csMain\npointsize\n",
                                         "drawid\npointsize\nvertexwrites\nfloat16 csMain\n" })
    {
        INFO(tail);
        const Result<core::LibraryHeader> header = core::parseShaderLibrary(blobOf(tail), kAll);
        REQUIRE(header.has_value());
        CHECK(header->entries[1].usesFloat16);
        CHECK_FALSE(header->entries[0].usesFloat16);
        CHECK_FALSE(header->entries[0].vertexWrites);
        CHECK_FALSE(header->entries[0].writesPointSize);
    }
    checkRefused(
        blobOf("drawid\nfloat16\npointsize\n"), kAll, ErrorCategory::DriverFailure, "line 8: is the `code` line, but no `vertexwrites` line precedes it"
    );
}

TEST_CASE("a malformed float16 line is refused, naming its line", "[core]")
{
    const std::array<std::pair<std::string_view, std::string_view>, 5> cases{ {
        { "float16 vsMain\n", "line 5: is a `float16` line, but no `drawid` line precedes it" },
        { "drawid\nfloat16 vsMain\nfloat16 vsMain\n", "line 7: is a second `float16` line, after line 6" },
        { "drawid\nfloat16 otherMain\n", "line 6: the `float16` line names \"otherMain\", which is no entry of the library" },
        { "drawid\nfloat16 vsMain vsMain\n", "line 6: the `float16` line names \"vsMain\" twice" },
        { "drawid\nfloat16 vsMain \n", "line 6: the `float16` line has an empty name" },
    } };
    for (const auto& [tail, message] : cases)
    {
        INFO(tail);
        checkRefused(blobOf(tail), kHalves, ErrorCategory::DriverFailure, message);
    }
}

TEST_CASE("a form that takes the waves line reads each class form, and another form refuses it", "[core]")
{
    const std::array<std::pair<std::string_view, uint32_t>, 3> forms{ {
        { "ballot", core::kWaveBallot },
        { "arithmetic", core::kWaveArithmetic },
        { "ballot,arithmetic", core::kAllWaveClasses },
    } };
    for (const auto& [classes, expected] : forms)
    {
        INFO(classes);
        const std::vector<std::byte> blob = blobOf(std::format("drawid\nwaves csMain:{}\n", classes));
        const Result<core::LibraryHeader> header = core::parseShaderLibrary(blob, kWaves);
        REQUIRE(header.has_value());
        CHECK(header->entries[0].waveClasses == 0);
        CHECK(header->entries[1].waveClasses == expected);
        CHECK(header->entries[1].code.data() == blob.data() + blob.size() - 4);
    }
    for (const std::string_view tail : { "drawid\n", "drawid\nwaves\n" })
    {
        INFO(tail);
        const Result<core::LibraryHeader> none = core::parseShaderLibrary(blobOf(tail), kWaves);
        REQUIRE(none.has_value());
        CHECK(none->entries[0].waveClasses == 0);
        CHECK(none->entries[1].waveClasses == 0);
    }
    const std::vector<std::byte> blob = blobOf("drawid\nwaves csMain:ballot\n");
    checkRefused(blob, kRequired, ErrorCategory::DriverFailure, "line 6: follows the `drawid` line of line 5");
    checkRefused(blob, kHalves, ErrorCategory::DriverFailure, "line 6: follows the `drawid` line of line 5");
}

TEST_CASE("the waves line stands in any order with the other lines, and satisfies none a form requires", "[core]")
{
    constexpr core::LibraryFormat kAll{ .magic = "rojorhi.test.shaderlibrary",
                                        .backend = "Test",
                                        .payload = "code",
                                        .requiresDrawId = true,
                                        .takesVertexWrites = true,
                                        .requiresVertexWrites = true,
                                        .requiresPointSize = true,
                                        .takesFloat16 = true,
                                        .takesWaves = true,
                                        .checkEntry = checkTest };
    for (const std::string_view tail : { "drawid\nwaves csMain:ballot\nvertexwrites vsMain\npointsize vsMain\nfloat16 csMain\n",
                                         "drawid\nvertexwrites vsMain\nwaves csMain:ballot\npointsize vsMain\nfloat16 csMain\n",
                                         "drawid\nvertexwrites vsMain\npointsize vsMain\nwaves csMain:ballot\nfloat16 csMain\n",
                                         "drawid\nvertexwrites vsMain\npointsize vsMain\nfloat16 csMain\nwaves csMain:ballot\n" })
    {
        INFO(tail);
        const Result<core::LibraryHeader> header = core::parseShaderLibrary(blobOf(tail), kAll);
        REQUIRE(header.has_value());
        CHECK(header->entries[0].vertexWrites);
        CHECK(header->entries[0].writesPointSize);
        CHECK_FALSE(header->entries[0].usesFloat16);
        CHECK(header->entries[0].waveClasses == 0);
        CHECK(header->entries[1].usesFloat16);
        CHECK(header->entries[1].waveClasses == core::kWaveBallot);
    }
    checkRefused(
        blobOf("drawid\nwaves\npointsize\n"), kAll, ErrorCategory::DriverFailure, "line 8: is the `code` line, but no `vertexwrites` line precedes it"
    );
}

TEST_CASE("a malformed waves line is refused, naming its line, and leaves entries unchanged", "[core]")
{
    const std::array<std::pair<std::string_view, std::string_view>, 12> cases{ {
        { "waves csMain:ballot\n", "line 5: is a `waves` line, but no `drawid` line precedes it" },
        { "drawid\nwaves csMain:ballot\nwaves csMain:ballot\n", "line 7: is a second `waves` line, after line 6" },
        { "drawid\nwaves csMain:ballot\nentry lateMain compute 1 1 1 4\n", "line 7: follows the `drawid` line of line 5" },
        { "drawid\nwaves csMain:ballot \n", "line 6: the `waves` line has an empty name" },
        { "drawid\nwaves :ballot\n", "line 6: the `waves` line has an empty name" },
        { "drawid\nwaves csMain\n", "line 6: the `waves` line names \"csMain\" without its classes" },
        { "drawid\nwaves csMain:\n",
          "line 6: the `waves` line gives \"csMain\" the classes \"\", which are not `ballot`, `arithmetic` or `ballot,arithmetic`" },
        { "drawid\nwaves csMain:arithmetic,ballot\n",
          "line 6: the `waves` line gives \"csMain\" the classes \"arithmetic,ballot\", which are not `ballot`, `arithmetic` or `ballot,arithmetic`" },
        { "drawid\nwaves csMain:vote\n",
          "line 6: the `waves` line gives \"csMain\" the classes \"vote\", which are not `ballot`, `arithmetic` or `ballot,arithmetic`" },
        { "drawid\nwaves otherMain:ballot\n", "line 6: the `waves` line names \"otherMain\", which is no entry of the library" },
        { "drawid\nwaves csMain:ballot csMain:arithmetic\n", "line 6: the `waves` line names \"csMain\" twice" },
        { "drawid\nwaves vsMain:ballot\n", "line 6: the `waves` line names the vertex entry \"vsMain\", which is no compute entry" },
    } };
    for (const auto& [tail, message] : cases)
    {
        INFO(tail);
        checkRefused(blobOf(tail), kWaves, ErrorCategory::DriverFailure, message);
    }
    std::array<core::ShaderEntryRecord, 2> records{ {
        { .name = "vsMain", .stage = core::ShaderStage::Vertex, .waveClasses = 0 },
        { .name = "csMain", .stage = core::ShaderStage::Compute, .waveClasses = core::kWaveArithmetic },
    } };
    CHECK(core::applyWavesLine(" csMain:ballot vsMain:ballot", records).has_value());
    CHECK(records[0].waveClasses == 0);
    CHECK(records[1].waveClasses == core::kWaveArithmetic);
}

TEST_CASE("every form reads colorreads lines after every other header line", "[core]")
{
    constexpr core::LibraryFormat kAll{ .magic = "rojorhi.test.shaderlibrary",
                                        .backend = "Test",
                                        .payload = "code",
                                        .requiresDrawId = true,
                                        .takesVertexWrites = true,
                                        .requiresVertexWrites = true,
                                        .requiresPointSize = true,
                                        .takesFloat16 = true,
                                        .takesWaves = true,
                                        .checkEntry = checkTest };
    const auto colorBlobOf = [](std::string_view tail, std::string_view payload = "okv1okf1okf2okc1") {
        return bytesOf(
            std::format(
                "rojorhi.test.shaderlibrary\nabi {}\nentry vsMain vertex 0 0 0 4\nentry fsOne fragment 0 0 0 4\nentry fsTwo fragment 0 0 0 4\n"
                "entry csMain compute 8 1 1 4\n{}code {}\n{}",
                core::kShaderAbiVersion,
                tail,
                payload.size(),
                payload
            )
        );
    };
    const auto masksOf = [](const core::LibraryHeader& header) {
        std::vector<uint32_t> masks;
        for (const core::LibraryEntry& entry : header.entries)
        {
            masks.push_back(entry.colorReads);
        }
        return masks;
    };

    const Result<core::LibraryHeader> none = core::parseShaderLibrary(colorBlobOf("drawid\n"), kRequired);
    REQUIRE(none.has_value());
    CHECK(masksOf(*none) == std::vector<uint32_t>{ 0, 0, 0, 0 });

    const Result<core::LibraryHeader> optional = core::parseShaderLibrary(colorBlobOf("colorreads fsOne 1\n"), kOptional);
    REQUIRE(optional.has_value());
    CHECK(masksOf(*optional) == std::vector<uint32_t>{ 0, 1, 0, 0 });

    const std::vector<std::byte> oneBlob = colorBlobOf("drawid\ncolorreads fsOne 1\n");
    const Result<core::LibraryHeader> one = core::parseShaderLibrary(oneBlob, kRequired);
    REQUIRE(one.has_value());
    CHECK(masksOf(*one) == std::vector<uint32_t>{ 0, 1, 0, 0 });
    CHECK(one->entries[3].code.data() == oneBlob.data() + oneBlob.size() - 4);

    const std::vector<std::byte> twoBlob =
        colorBlobOf("drawid\nvertexwrites vsMain\npointsize vsMain\nfloat16 csMain\nwaves csMain:ballot\ncolorreads fsOne 1\ncolorreads fsTwo 15\n");
    const Result<core::LibraryHeader> two = core::parseShaderLibrary(twoBlob, kAll);
    REQUIRE(two.has_value());
    CHECK(two->entries[0].vertexWrites);
    CHECK(two->entries[0].writesPointSize);
    CHECK(two->entries[3].usesFloat16);
    CHECK(two->entries[3].waveClasses == core::kWaveBallot);
    CHECK(masksOf(*two) == std::vector<uint32_t>{ 0, 1, 15, 0 });
    CHECK(two->entries[3].code.data() == twoBlob.data() + twoBlob.size() - 4);

    for (const core::LibraryFormat* format : { &kOptional, &kRequired, &kWrites, &kSizes, &kHalves, &kWaves })
    {
        const std::string_view tail =
            format == &kSizes ? "drawid\npointsize\ncolorreads fsOne 1\ncolorreads fsTwo 15\n" : "drawid\ncolorreads fsOne 1\ncolorreads fsTwo 15\n";
        const Result<core::LibraryHeader> parsed = core::parseShaderLibrary(colorBlobOf(tail), *format);
        REQUIRE(parsed.has_value());
        CHECK(masksOf(*parsed) == std::vector<uint32_t>{ 0, 1, 15, 0 });
    }
}

TEST_CASE("a malformed colorreads line is refused, naming its line, and leaves entries unchanged", "[core]")
{
    const auto colorBlobOf = [](std::string_view tail, std::string_view payload = "okv1okf1okf2okc1") {
        return bytesOf(
            std::format(
                "rojorhi.test.shaderlibrary\nabi {}\nentry vsMain vertex 0 0 0 4\nentry fsOne fragment 0 0 0 4\nentry fsTwo fragment 0 0 0 4\n"
                "entry csMain compute 8 1 1 4\n{}code {}\n{}",
                core::kShaderAbiVersion,
                tail,
                payload.size(),
                payload
            )
        );
    };
    checkRefused(
        bytesOf(std::format("rojorhi.test.shaderlibrary\nabi {}\ncolorreads fsOne 1\ncode 0\n", core::kShaderAbiVersion)),
        kOptional,
        ErrorCategory::DriverFailure,
        "line 3: is a `colorreads` line before any `entry` line"
    );
    // The entry lines are lines 3 to 6, so `drawid` is line 7 and the first `colorreads` line is line 8.
    const std::array<std::pair<std::string_view, std::string_view>, 19> cases{ {
        { "drawid\ncolorreads fsOne 1\ncolorreads fsOne 2\n", "line 9: the `colorreads` line names \"fsOne\" twice" },
        { "drawid\ncolorreads otherMain 1\n", "line 8: the `colorreads` line names \"otherMain\", which is no entry of the library" },
        { "drawid\ncolorreads vsMain 1\n", "line 8: the `colorreads` line names the vertex entry \"vsMain\", which is no fragment entry" },
        { "drawid\ncolorreads csMain 1\n", "line 8: the `colorreads` line names the compute entry \"csMain\", which is no fragment entry" },
        { "drawid\ncolorreads\n", "line 8: the `colorreads` line is not `colorreads <name> <mask>`" },
        { "drawid\ncolorreads fsOne\n", "line 8: the `colorreads` line is not `colorreads <name> <mask>`" },
        { "drawid\ncolorreads  fsOne 1\n", "line 8: the `colorreads` line has an empty name" },
        { "drawid\ncolorreads fsOne \n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne 1 2\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"1 2\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne 1 \n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"1 \", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne 0\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"0\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne 01\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"01\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne 16\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"16\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne -1\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"-1\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne +1\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"+1\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne 1a\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"1a\", which is not a canonical number from 1 to 15" },
        { "drawid\ncolorreads fsOne 1\nentry lateMain fragment 0 0 0 4\n", "line 9: follows the `colorreads` line of line 8" },
        { "colorreads fsOne 1\ndrawid\n", "line 8: follows the `colorreads` line of line 7" },
        { "drawid\ncolorreads fsOne 1\nextra\n", "line 9: follows the `colorreads` line of line 8" },
    } };
    for (const auto& [tail, message] : cases)
    {
        INFO(tail);
        checkRefused(colorBlobOf(tail), kRequired, ErrorCategory::DriverFailure, message);
    }
    checkRefused(colorBlobOf("colorreads fsOne 1\n"), kRequired, ErrorCategory::DriverFailure, "line 8: is the `code` line, but no `drawid` line precedes it");
    checkRefused(
        colorBlobOf("drawid\ncolorreads fsOne 1\nvertexwrites\n"), kWrites, ErrorCategory::DriverFailure, "line 9: follows the `colorreads` line of line 8"
    );
    checkRefused(
        colorBlobOf("drawid\ncolorreads fsOne 1\npointsize\n"), kSizes, ErrorCategory::DriverFailure, "line 9: follows the `colorreads` line of line 8"
    );
    checkRefused(
        colorBlobOf("drawid\ncolorreads fsOne 1\nfloat16\n"), kHalves, ErrorCategory::DriverFailure, "line 9: follows the `colorreads` line of line 8"
    );
    checkRefused(colorBlobOf("drawid\ncolorreads fsOne 1\nwaves\n"), kWaves, ErrorCategory::DriverFailure, "line 9: follows the `colorreads` line of line 8");

    std::array<core::ShaderEntryRecord, 2> records{ {
        { .name = "vsMain", .stage = core::ShaderStage::Vertex, .colorReads = 0 },
        { .name = "fsOne", .stage = core::ShaderStage::Fragment, .colorReads = 3 },
    } };
    CHECK(core::applyColorReadsLine(" fsOne 1", records).has_value());
    CHECK(core::applyColorReadsLine(" vsMain 1", records).has_value());
    CHECK(records[0].colorReads == 0);
    CHECK(records[1].colorReads == 3);
}

TEST_CASE("the shared library reader refuses noposition as an unknown line", "[core]")
{
    checkRefused(blobOf("noposition vsMain\n"), kOptional, ErrorCategory::DriverFailure, "line 5: is not `entry <name> <stage> <x> <y> <z> <bytes>`");
    checkRefused(blobOf("drawid\nnoposition vsMain\n"), kRequired, ErrorCategory::DriverFailure, "line 6: follows the `drawid` line of line 5");
    checkRefused(blobOf("drawid\ncolorreads\nnoposition vsMain\n"), kRequired, ErrorCategory::DriverFailure, "line 6: the `colorreads` line");
    const std::vector<std::byte> afterColorRead = bytesOf(
        std::format(
            "rojorhi.test.shaderlibrary\nabi {}\nentry vsMain vertex 0 0 0 4\nentry fsOne fragment 0 0 0 4\ndrawid\ncolorreads fsOne 1\nnoposition "
            "vsMain\ncode "
            "8\nokv1okf1",
            core::kShaderAbiVersion
        )
    );
    checkRefused(afterColorRead, kRequired, ErrorCategory::DriverFailure, "line 7: follows the `colorreads` line of line 6");
}
