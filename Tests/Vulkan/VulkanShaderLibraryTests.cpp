//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanShaderLibraryTests.cpp
/// @brief Tests parsing RojoRHI shader libraries for the Vulkan backend: the container rules and each entry's SPIR-V.
//----------------------------------------------------------------------------------------------------------------------

#include <rojoRHI/RHI.h>

#include "Core/Pipelines.h"
#include "Support/Backend.h"
#include "VulkanPipelines.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    // The execution models of SPIR-V 1.6.
    constexpr uint32_t kVertex = 0;
    constexpr uint32_t kGLCompute = 5;
    constexpr uint32_t kMeshEXT = 5365;
    constexpr uint32_t kOpExecutionMode = 16;
    constexpr uint32_t kOpExecutionModeId = 331;
    constexpr uint32_t kModeLocalSize = 17;
    constexpr uint32_t kModeLocalSizeId = 38;

    void appendWord(std::string& bytes, uint32_t word)
    {
        char raw[4];
        std::memcpy(raw, &word, sizeof(raw));
        bytes.append(raw, sizeof(raw));
    }

    // An `OpExecutionMode` (or `OpExecutionModeId`) instruction holding `words` after its opcode word.
    std::string executionMode(std::initializer_list<uint32_t> words, uint32_t opcode = kOpExecutionMode)
    {
        std::string bytes;
        appendWord(bytes, static_cast<uint32_t>(words.size() + 1) << 16 | opcode);
        for (const uint32_t word : words)
        {
            appendWord(bytes, word);
        }
        return bytes;
    }

    std::string localSize(uint32_t entryId, uint32_t x, uint32_t y, uint32_t z)
    {
        return executionMode({ entryId, kModeLocalSize, x, y, z });
    }

    // A SPIR-V header, then one `OpEntryPoint` of `model` and `name` (id 1) for each pair, then `extra`.
    std::string spirv(std::initializer_list<std::pair<uint32_t, std::string_view>> entryPoints, std::string_view extra = {}, uint32_t version = 0x00010600u)
    {
        std::string bytes;
        for (const uint32_t word : { 0x07230203u, version, 0u, 16u, 0u })
        {
            appendWord(bytes, word);
        }
        for (const auto& [model, name] : entryPoints)
        {
            // The name and its NUL, padded to whole words.
            std::string literal(name);
            literal.resize((name.size() / 4 + 1) * 4, '\0');
            const uint32_t count = 3 + static_cast<uint32_t>(literal.size() / 4);
            appendWord(bytes, count << 16 | 15);
            appendWord(bytes, model);
            appendWord(bytes, 1);
            bytes += literal;
        }
        bytes += extra;
        return bytes;
    }

    std::vector<std::byte> bytesOf(std::string_view text)
    {
        const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
        return { bytes, bytes + text.size() };
    }

    // The lines after the entry lines that a library of this build's form must have.
#if defined(ROJORHI_VULKAN_SETS)
    constexpr std::string_view kFactLines = "drawid vsMain\nvertexwrites\npointsize\n";
#else
    constexpr std::string_view kFactLines = "drawid vsMain\n";
#endif

    // A vertex entry `vsMain` and a compute entry `csMain` of 8 x 1 x 1, each given `vertex` and `compute` as its SPIR-V.
    std::vector<std::byte> blobOf(std::string_view vertex, std::string_view compute, std::string_view facts = kFactLines)
    {
        return bytesOf(
            std::format(
                "{}\nabi {}\nentry vsMain vertex 0 0 0 {}\nentry csMain compute 8 1 1 {}\n{}spirv {}\n{}{}",
                vulkan::kLibraryMagic,
                core::kShaderAbiVersion,
                vertex.size(),
                compute.size(),
                facts,
                vertex.size() + compute.size(),
                vertex,
                compute
            )
        );
    }

    void checkRefused(const std::vector<std::byte>& blob, ErrorCategory category, std::string_view text)
    {
        const Result<core::LibraryHeader> result = vulkan::parseShaderLibrary(blob);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().category == category);
        CHECK_THAT(result.error().message, Catch::Matchers::ContainsSubstring(std::string(text)));
    }

    std::vector<std::byte> singleBlobOf(std::string_view entry, std::string_view stage, std::array<uint32_t, 3> size, std::string_view code)
    {
#if defined(ROJORHI_VULKAN_SETS)
        constexpr std::string_view facts = "drawid\nvertexwrites\npointsize\n";
#else
        constexpr std::string_view facts = "drawid\n";
#endif
        return bytesOf(
            std::format(
                "{}\nabi {}\nentry {} {} {} {} {} {}\n{}spirv {}\n{}",
                vulkan::kLibraryMagic,
                core::kShaderAbiVersion,
                entry,
                stage,
                size[0],
                size[1],
                size[2],
                code.size(),
                facts,
                code.size(),
                code
            )
        );
    }

    const std::string kVertexModule = spirv({ { kVertex, "vsMain" } });
    const std::string kComputeModule = spirv({ { kGLCompute, "csMain" } }, localSize(1, 8, 1, 1));
} // namespace

TEST_CASE("the Vulkan library reader reads entries, stages, sizes, the drawid line and each entry's SPIR-V", "[vulkan]")
{
    const std::vector<std::byte> blob = blobOf(kVertexModule, kComputeModule);
    const Result<core::LibraryHeader> header = vulkan::parseShaderLibrary(blob);
    REQUIRE(header.has_value());
    REQUIRE(header->entries.size() == 2);
    CHECK(header->entries[0].stage == core::ShaderStage::Vertex);
    CHECK(header->entries[0].readsDrawId);
    CHECK(header->entries[1].stage == core::ShaderStage::Compute);
    CHECK(header->entries[1].size == std::array<uint32_t, 3>{ 8, 1, 1 });
    CHECK_FALSE(header->entries[1].readsDrawId);
    CHECK(header->entries[1].code.size() == kComputeModule.size());
    CHECK(header->entries[1].code.data() == blob.data() + blob.size() - kComputeModule.size());
}

TEST_CASE("every packaged .vklib parses, each of its entries a module of its own", "[vulkan]")
{
    const std::vector<std::byte> standard = test::standardLibrary();
    const Result<core::LibraryHeader> header = vulkan::parseShaderLibrary(standard);
    REQUIRE(header.has_value());
    CHECK(header->entries.size() == 7);
    size_t libraries = 0;
    for (const std::filesystem::directory_entry& file : std::filesystem::directory_iterator("Shaders"))
    {
        if (file.path().extension() != ".vklib")
        {
            continue;
        }
#if defined(ROJORHI_VULKAN_SETS)
        // The sets containers are `<name>.sets.vklib`; the heap ones beside them are not this build's.
        if (file.path().stem().extension() != ".sets")
        {
            continue;
        }
        const std::string name = file.path().stem().stem().string();
#else
        const std::string name = file.path().stem().string();
#endif
        INFO(name);
        const std::vector<std::byte> blob = test::shaderLibraryFile(name);
        const Result<core::LibraryHeader> parsed = vulkan::parseShaderLibrary(blob);
        CHECK(parsed.has_value());
        if (!parsed)
        {
            UNSCOPED_INFO(parsed.error().message);
        }
        ++libraries;
    }
    CHECK(libraries > 1);
}

TEST_CASE("a Vulkan library without the drawid line is DriverFailure", "[vulkan]")
{
    checkRefused(blobOf(kVertexModule, kComputeModule, ""), ErrorCategory::DriverFailure, "which a Vulkan library requires");
}

TEST_CASE("a D3D12 library, a Null library and a bare SPIR-V module are DriverFailure, not built for the Vulkan backend", "[vulkan]")
{
    for (const std::string& text : { std::string("rojorhi.d3d12.shaderlibrary\nabi 3\n"), std::string("rojorhi.null.shaderlibrary\nabi 3\n"), kVertexModule })
    {
        checkRefused(bytesOf(text), ErrorCategory::DriverFailure, "not built for the Vulkan backend");
    }
}

TEST_CASE("a Vulkan library stamped with another ABI is ShaderAbiMismatch", "[vulkan]")
{
    checkRefused(bytesOf(std::format("{}\nabi 99\nentry broken\n", vulkan::kLibraryMagic)), ErrorCategory::ShaderAbiMismatch, "ABI version 99");
}

#if defined(ROJORHI_VULKAN_SETS)
TEST_CASE("a sets library without the vertexwrites line is DriverFailure", "[vulkan]")
{
    checkRefused(
        blobOf(kVertexModule, kComputeModule, "drawid vsMain\n"),
        ErrorCategory::DriverFailure,
        "no `vertexwrites` line precedes it, which a library whose first line is `rojorhi.vulkan.sets.shaderlibrary` requires"
    );
}

TEST_CASE("a sets library without the pointsize line is DriverFailure", "[vulkan]")
{
    checkRefused(
        blobOf(kVertexModule, kComputeModule, "drawid vsMain\nvertexwrites\n"),
        ErrorCategory::DriverFailure,
        "no `pointsize` line precedes it, which a library whose first line is `rojorhi.vulkan.sets.shaderlibrary` requires"
    );
}

TEST_CASE("a sets build refuses a library packaged for the heap binding, naming both bindings", "[vulkan]")
{
    checkRefused(
        bytesOf("rojorhi.vulkan.shaderlibrary\nabi 3\n"),
        ErrorCategory::DriverFailure,
        "packaged for the Vulkan backend's heap binding, and this build has the sets binding"
    );
}
#else
TEST_CASE("a heap library with a pointsize line is DriverFailure", "[vulkan]")
{
    checkRefused(blobOf(kVertexModule, kComputeModule, "drawid vsMain\npointsize\n"), ErrorCategory::DriverFailure, "follows the `drawid` line");
}

TEST_CASE("a heap build refuses a library packaged for the sets binding", "[vulkan]")
{
    checkRefused(bytesOf("rojorhi.vulkan.sets.shaderlibrary\nabi 3\n"), ErrorCategory::DriverFailure, "not built for the Vulkan backend");
}
#endif

TEST_CASE("a Vulkan library's float16 line names entries of any stage, in each order with the other lines, and none needs it", "[vulkan]")
{
    const Result<core::LibraryHeader> without = vulkan::parseShaderLibrary(blobOf(kVertexModule, kComputeModule));
    REQUIRE(without.has_value());
    CHECK_FALSE(without->entries[0].usesFloat16);
    CHECK_FALSE(without->entries[1].usesFloat16);
#if defined(ROJORHI_VULKAN_SETS)
    for (const std::string_view facts : { "drawid vsMain\nfloat16 vsMain csMain\nvertexwrites\npointsize\n",
                                          "drawid vsMain\nvertexwrites\nfloat16 vsMain csMain\npointsize\n",
                                          "drawid vsMain\nvertexwrites\npointsize\nfloat16 vsMain csMain\n" })
#else
    for (const std::string_view facts : { "drawid vsMain\nfloat16 vsMain csMain\n",
                                          "drawid vsMain\nfloat16 vsMain csMain\nvertexwrites\n",
                                          "drawid vsMain\nvertexwrites\nfloat16 vsMain csMain\n" })
#endif
    {
        INFO(facts);
        const std::vector<std::byte> blob = blobOf(kVertexModule, kComputeModule, facts);
        const Result<core::LibraryHeader> header = vulkan::parseShaderLibrary(blob);
        REQUIRE(header.has_value());
        CHECK(header->entries[0].usesFloat16);
        CHECK(header->entries[1].usesFloat16);
        CHECK(header->entries[1].code.data() == blob.data() + blob.size() - kComputeModule.size());
    }
}

TEST_CASE("a Vulkan library's waves line names compute entries, in each order with the other lines, and none needs it", "[vulkan]")
{
    const std::string compute = spirv({ { kGLCompute, "csMain" } }, localSize(1, 8, 1, 1), 0x00010500u);
    const Result<core::LibraryHeader> without = vulkan::parseShaderLibrary(blobOf(kVertexModule, compute));
    REQUIRE(without.has_value());
    CHECK(without->entries[0].waveClasses == 0);
    CHECK(without->entries[1].waveClasses == 0);
#if defined(ROJORHI_VULKAN_SETS)
    for (const std::string_view facts : { "drawid vsMain\nwaves csMain:ballot,arithmetic\nvertexwrites\npointsize\nfloat16 csMain\n",
                                          "drawid vsMain\nvertexwrites\nwaves csMain:ballot,arithmetic\npointsize\nfloat16 csMain\n",
                                          "drawid vsMain\nvertexwrites\npointsize\nwaves csMain:ballot,arithmetic\nfloat16 csMain\n",
                                          "drawid vsMain\nvertexwrites\npointsize\nfloat16 csMain\nwaves csMain:ballot,arithmetic\n" })
#else
    for (const std::string_view facts : { "drawid vsMain\nwaves csMain:ballot,arithmetic\n",
                                          "drawid vsMain\nwaves csMain:ballot,arithmetic\nvertexwrites\nfloat16 csMain\n",
                                          "drawid vsMain\nvertexwrites\nwaves csMain:ballot,arithmetic\nfloat16 csMain\n",
                                          "drawid vsMain\nvertexwrites\nfloat16 csMain\nwaves csMain:ballot,arithmetic\n" })
#endif
    {
        INFO(facts);
        const std::vector<std::byte> blob = blobOf(kVertexModule, compute, facts);
        const Result<core::LibraryHeader> header = vulkan::parseShaderLibrary(blob);
        REQUIRE(header.has_value());
        CHECK(header->entries[0].waveClasses == 0);
        CHECK(header->entries[1].waveClasses == core::kAllWaveClasses);
        CHECK(header->entries[1].code.data() == blob.data() + blob.size() - compute.size());
    }
}

TEST_CASE("a Vulkan library entry with wave operations needs SPIR-V below 1.6, and an entry off the waves line takes 1.6", "[vulkan]")
{
    const std::string compute15 = spirv({ { kGLCompute, "csMain" } }, localSize(1, 8, 1, 1), 0x00010500u);
    const std::string compute16 = spirv({ { kGLCompute, "csMain" } }, localSize(1, 8, 1, 1), 0x00010600u);
    const std::string compute20 = spirv({ { kGLCompute, "csMain" } }, localSize(1, 8, 1, 1), 0x00020000u);
    for (const std::string_view classes : { "ballot", "arithmetic", "ballot,arithmetic" })
    {
        INFO(classes);
        const std::string facts = std::format("{}waves csMain:{}\n", kFactLines, classes);
        checkRefused(
            blobOf(kVertexModule, compute16, facts),
            ErrorCategory::DriverFailure,
            "line 4: gives \"csMain\" a SPIR-V 1.6 module, but an entry with wave operations needs a version below 1.6"
        );
        checkRefused(
            blobOf(kVertexModule, compute20, facts),
            ErrorCategory::DriverFailure,
            "line 4: gives \"csMain\" a SPIR-V 2.0 module, but an entry with wave operations needs a version below 1.6"
        );
        CHECK(vulkan::parseShaderLibrary(blobOf(kVertexModule, compute15, facts)).has_value());
    }
    CHECK(vulkan::parseShaderLibrary(blobOf(kVertexModule, compute16, std::format("{}waves\n", kFactLines))).has_value());
}

TEST_CASE("an entry whose SPIR-V is not whole words, or does not start with SPIR-V's magic, is DriverFailure naming its line", "[vulkan]")
{
    checkRefused(
        blobOf(kVertexModule, kComputeModule + "ab"),
        ErrorCategory::DriverFailure,
        std::format("line 4: gives \"csMain\" {} bytes, which is not a whole number of SPIR-V words", kComputeModule.size() + 2)
    );
    std::string swapped = kComputeModule;
    swapped[0] = '\x07';
    checkRefused(blobOf(kVertexModule, swapped), ErrorCategory::DriverFailure, "line 4: gives \"csMain\" bytes that do not start with SPIR-V's magic number");
}

TEST_CASE("an entry whose module's entry point has another name or execution model is DriverFailure naming both", "[vulkan]")
{
    checkRefused(
        blobOf(spirv({ { kVertex, "otherMain" } }), kComputeModule),
        ErrorCategory::DriverFailure,
        "line 3: gives \"vsMain\" a SPIR-V module whose entry point is \"otherMain\" of Vertex, not \"vsMain\" of Vertex"
    );
    checkRefused(
        blobOf(kVertexModule, spirv({ { kVertex, "csMain" } })),
        ErrorCategory::DriverFailure,
        "line 4: gives \"csMain\" a SPIR-V module whose entry point is \"csMain\" of Vertex, not \"csMain\" of GLCompute"
    );
}

TEST_CASE("an entry whose module holds no entry point, or two, is DriverFailure", "[vulkan]")
{
    checkRefused(blobOf(spirv({}), kComputeModule), ErrorCategory::DriverFailure, "gives \"vsMain\" a SPIR-V module of 0 entry points, not one");
    checkRefused(
        blobOf(spirv({ { kVertex, "vsMain" }, { kVertex, "other" } }), kComputeModule),
        ErrorCategory::DriverFailure,
        "gives \"vsMain\" a SPIR-V module of 2 entry points, not one"
    );
}

TEST_CASE("a sized entry whose module's LocalSize matches loads, and absent, mismatched or foreign modes are DriverFailure", "[vulkan]")
{
    struct Case
    {
        std::string_view name;
        std::string_view stage;
        uint32_t model;
        std::array<uint32_t, 3> size;
    };
    const std::array<Case, 2> cases = { {
        { "csMain", "compute", kGLCompute, { 8, 1, 1 } },
        { "msMain", "mesh", kMeshEXT, { 3, 2, 1 } },
    } };
    for (const Case& entry : cases)
    {
        INFO(entry.stage);
        const std::string sizeText = std::format("{} {} {}", entry.size[0], entry.size[1], entry.size[2]);
        const std::string absent = std::format("line 3: gives \"{}\" a SPIR-V module with no LocalSize, not {}", entry.name, sizeText);

        const std::string matching = localSize(1, entry.size[0], entry.size[1], entry.size[2]);
        const std::string other = localSize(1, 4, 1, 1);
        const std::string mismatch = std::format("line 3: gives \"{}\" a SPIR-V module whose LocalSize is 4 1 1, not {}", entry.name, sizeText);

        const Result<core::LibraryHeader> ok =
            vulkan::parseShaderLibrary(singleBlobOf(entry.name, entry.stage, entry.size, spirv({ { entry.model, entry.name } }, matching)));
        REQUIRE(ok.has_value());
        CHECK(ok->entries[0].size == entry.size);

        checkRefused(singleBlobOf(entry.name, entry.stage, entry.size, spirv({ { entry.model, entry.name } })), ErrorCategory::DriverFailure, absent);
        checkRefused(singleBlobOf(entry.name, entry.stage, entry.size, spirv({ { entry.model, entry.name } }, other)), ErrorCategory::DriverFailure, mismatch);
        checkRefused(
            singleBlobOf(entry.name, entry.stage, entry.size, spirv({ { entry.model, entry.name } }, other + matching)), ErrorCategory::DriverFailure, mismatch
        );
        checkRefused(
            singleBlobOf(entry.name, entry.stage, entry.size, spirv({ { entry.model, entry.name } }, matching + other)), ErrorCategory::DriverFailure, mismatch
        );
        checkRefused(
            singleBlobOf(
                entry.name, entry.stage, entry.size, spirv({ { entry.model, entry.name } }, localSize(2, entry.size[0], entry.size[1], entry.size[2]))
            ),
            ErrorCategory::DriverFailure,
            absent
        );
        checkRefused(
            singleBlobOf(
                entry.name, entry.stage, entry.size, spirv({ { entry.model, entry.name } }, executionMode({ 1, kModeLocalSizeId, 2, 3, 4 }, kOpExecutionModeId))
            ),
            ErrorCategory::DriverFailure,
            absent
        );
        for (const std::string& shortMode :
             { executionMode({ 1 }), executionMode({ 1, kModeLocalSize }), executionMode({ 1, kModeLocalSize, entry.size[0], entry.size[1] }) })
        {
            checkRefused(
                singleBlobOf(entry.name, entry.stage, entry.size, spirv({ { entry.model, entry.name } }, shortMode)), ErrorCategory::DriverFailure, absent
            );
        }
    }
}

TEST_CASE("an entry whose module's last instruction runs past its end is DriverFailure", "[vulkan]")
{
    std::string truncated = kComputeModule;
    truncated.resize(truncated.size() - 4);
    checkRefused(
        blobOf(kVertexModule, truncated), ErrorCategory::DriverFailure, "gives \"csMain\" a SPIR-V module whose instruction at word 10 runs past its end"
    );
}
