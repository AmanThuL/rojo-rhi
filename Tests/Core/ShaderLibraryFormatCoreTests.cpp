//----------------------------------------------------------------------------------------------------------------------
/// @file ShaderLibraryFormatCoreTests.cpp
/// @brief Tests the shared reader of the packaged library form, in a test form: what each backend's form sets.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Pipelines.h"
#include "Core/ShaderLibraryFormat.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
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

TEST_CASE("the shared library reader reports another ABI stamp as ShaderAbiMismatch before the entry lines", "[core]")
{
    checkRefused(bytesOf("rojorhi.test.shaderlibrary\nabi 99\nentry broken\n"), kRequired, ErrorCategory::ShaderAbiMismatch, "ABI version 99");
}
