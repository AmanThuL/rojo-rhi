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
    constexpr uint32_t kFragment = 4;
    constexpr uint32_t kGLCompute = 5;
    constexpr uint32_t kMeshEXT = 5365;
    constexpr uint32_t kOpExecutionMode = 16;
    constexpr uint32_t kOpExecutionModeId = 331;
    constexpr uint32_t kOpDecorate = 71;
    constexpr uint32_t kOpMemberDecorate = 72;
    constexpr uint32_t kModeLocalSize = 17;
    constexpr uint32_t kModeLocalSizeId = 38;
    constexpr uint32_t kDecorationInputAttachmentIndex = 43;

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

    std::string decoration(uint32_t opcode, std::initializer_list<uint32_t> words)
    {
        std::string bytes;
        appendWord(bytes, static_cast<uint32_t>(words.size() + 1) << 16 | opcode);
        for (const uint32_t word : words)
        {
            appendWord(bytes, word);
        }
        return bytes;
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

TEST_CASE("a Vulkan library's colorreads lines record each fragment entry's mask after every other header line", "[vulkan]")
{
    const std::string fsOne = spirv({ { kFragment, "fsOne" } });
    const std::string fsTwo = spirv({ { kFragment, "fsTwo" } });
    const std::string compute15 = spirv({ { kGLCompute, "csMain" } }, localSize(1, 8, 1, 1), 0x00010500u);
    const auto colorBlobOf = [&](std::string_view tail) {
        return bytesOf(
            std::format(
                "{}\nabi {}\nentry vsMain vertex 0 0 0 {}\nentry fsOne fragment 0 0 0 {}\nentry fsTwo fragment 0 0 0 {}\nentry csMain compute 8 1 1 {}\n"
                "{}spirv {}\n{}{}{}{}",
                vulkan::kLibraryMagic,
                core::kShaderAbiVersion,
                kVertexModule.size(),
                fsOne.size(),
                fsTwo.size(),
                compute15.size(),
                tail,
                kVertexModule.size() + fsOne.size() + fsTwo.size() + compute15.size(),
                kVertexModule,
                fsOne,
                fsTwo,
                compute15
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

    const Result<core::LibraryHeader> without = vulkan::parseShaderLibrary(colorBlobOf(kFactLines));
    REQUIRE(without.has_value());
    CHECK(masksOf(*without) == std::vector<uint32_t>{ 0, 0, 0, 0 });

    const std::vector<std::byte> oneBlob = colorBlobOf(std::format("{}colorreads fsOne 1\n", kFactLines));
    const Result<core::LibraryHeader> one = vulkan::parseShaderLibrary(oneBlob);
    REQUIRE(one.has_value());
    CHECK(masksOf(*one) == std::vector<uint32_t>{ 0, 1, 0, 0 });
    CHECK(one->entries[3].code.data() == oneBlob.data() + oneBlob.size() - compute15.size());

#if defined(ROJORHI_VULKAN_SETS)
    const std::string_view allFacts = "drawid vsMain\nvertexwrites\npointsize\nfloat16 csMain\nwaves csMain:ballot\n";
#else
    const std::string_view allFacts = "drawid vsMain\nvertexwrites\nfloat16 csMain\nwaves csMain:ballot\n";
#endif
    const std::vector<std::byte> twoBlob = colorBlobOf(std::format("{}colorreads fsOne 1\ncolorreads fsTwo 15\n", allFacts));
    const Result<core::LibraryHeader> two = vulkan::parseShaderLibrary(twoBlob);
    REQUIRE(two.has_value());
    CHECK(two->entries[3].usesFloat16);
    CHECK(two->entries[3].waveClasses == core::kWaveBallot);
    CHECK(masksOf(*two) == std::vector<uint32_t>{ 0, 1, 15, 0 });
    CHECK(two->entries[3].code.data() == twoBlob.data() + twoBlob.size() - compute15.size());
}

TEST_CASE("a malformed colorreads line in a Vulkan library is DriverFailure naming its line", "[vulkan]")
{
    const std::string fsOne = spirv({ { kFragment, "fsOne" } });
    const std::string fsTwo = spirv({ { kFragment, "fsTwo" } });
    const auto colorBlobOf = [&](std::string_view tail) {
        return bytesOf(
            std::format(
                "{}\nabi {}\nentry vsMain vertex 0 0 0 {}\nentry fsOne fragment 0 0 0 {}\nentry fsTwo fragment 0 0 0 {}\nentry csMain compute 8 1 1 {}\n"
                "{}spirv {}\n{}{}{}{}",
                vulkan::kLibraryMagic,
                core::kShaderAbiVersion,
                kVertexModule.size(),
                fsOne.size(),
                fsTwo.size(),
                kComputeModule.size(),
                tail,
                kVertexModule.size() + fsOne.size() + fsTwo.size() + kComputeModule.size(),
                kVertexModule,
                fsOne,
                fsTwo,
                kComputeModule
            )
        );
    };
    checkRefused(
        bytesOf(std::format("{}\nabi {}\ncolorreads fsOne 1\nspirv 0\n", vulkan::kLibraryMagic, core::kShaderAbiVersion)),
        ErrorCategory::DriverFailure,
        "line 3: is a `colorreads` line before any `entry` line"
    );
    // The entry lines are lines 3 to 6, so `drawid` is line 7 and the first `colorreads` line is line 8.
    const std::array<std::pair<std::string_view, std::string_view>, 22> cases{ {
        { "drawid vsMain\ncolorreads fsOne 1\ncolorreads fsOne 2\n", "line 9: the `colorreads` line names \"fsOne\" twice" },
        { "drawid vsMain\ncolorreads otherMain 1\n", "line 8: the `colorreads` line names \"otherMain\", which is no entry of the library" },
        { "drawid vsMain\ncolorreads vsMain 1\n", "line 8: the `colorreads` line names the vertex entry \"vsMain\", which is no fragment entry" },
        { "drawid vsMain\ncolorreads csMain 1\n", "line 8: the `colorreads` line names the compute entry \"csMain\", which is no fragment entry" },
        { "drawid vsMain\ncolorreads\n", "line 8: the `colorreads` line is not `colorreads <name> <mask>`" },
        { "drawid vsMain\ncolorreads fsOne\n", "line 8: the `colorreads` line is not `colorreads <name> <mask>`" },
        { "drawid vsMain\ncolorreads  fsOne 1\n", "line 8: the `colorreads` line has an empty name" },
        { "drawid vsMain\ncolorreads fsOne \n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"\", which is not a canonical number from 1 to 15" },
        { "drawid vsMain\ncolorreads fsOne 1 2\n",
          "line 8: the `colorreads` line gives \"fsOne\" the mask \"1 2\", which is not a canonical number from 1 to 15" },
        { "drawid vsMain\ncolorreads fsOne 1 \n",
          "line 8: the `colorreads` line gives \"fsOne\" the mask \"1 \", which is not a canonical number from 1 to 15" },
        { "drawid vsMain\ncolorreads fsOne 0\n", "line 8: the `colorreads` line gives \"fsOne\" the mask \"0\", which is not a canonical number from 1 to 15" },
        { "drawid vsMain\ncolorreads fsOne 01\n",
          "line 8: the `colorreads` line gives \"fsOne\" the mask \"01\", which is not a canonical number from 1 to 15" },
        { "drawid vsMain\ncolorreads fsOne 16\n",
          "line 8: the `colorreads` line gives \"fsOne\" the mask \"16\", which is not a canonical number from 1 to 15" },
        { "drawid vsMain\ncolorreads fsOne -1\n",
          "line 8: the `colorreads` line gives \"fsOne\" the mask \"-1\", which is not a canonical number from 1 to 15" },
        { "drawid vsMain\ncolorreads fsOne +1\n",
          "line 8: the `colorreads` line gives \"fsOne\" the mask \"+1\", which is not a canonical number from 1 to 15" },
        { "drawid vsMain\ncolorreads fsOne 1a\n",
          "line 8: the `colorreads` line gives \"fsOne\" the mask \"1a\", which is not a canonical number from 1 to 15" },
        { "drawid vsMain\ncolorreads fsOne 1\nentry lateMain fragment 0 0 0 4\n", "line 9: follows the `colorreads` line of line 8" },
        { "colorreads fsOne 1\ndrawid vsMain\n", "line 8: follows the `colorreads` line of line 7" },
        { "drawid vsMain\ncolorreads fsOne 1\nvertexwrites\n", "line 9: follows the `colorreads` line of line 8" },
        { "drawid vsMain\ncolorreads fsOne 1\nfloat16\n", "line 9: follows the `colorreads` line of line 8" },
        { "drawid vsMain\ncolorreads fsOne 1\nwaves\n", "line 9: follows the `colorreads` line of line 8" },
        { "colorreads fsOne 1\n", "line 8: is the `spirv` line, but no `drawid` line precedes it" },
    } };
    for (const auto& [tail, message] : cases)
    {
        INFO(tail);
        checkRefused(colorBlobOf(tail), ErrorCategory::DriverFailure, message);
    }
#if defined(ROJORHI_VULKAN_SETS)
    checkRefused(
        colorBlobOf("drawid vsMain\ncolorreads fsOne 1\npointsize\n"), ErrorCategory::DriverFailure, "line 9: follows the `colorreads` line of line 8"
    );
#endif
}

TEST_CASE("a real reading module whose colorreads mask is lowered or removed is DriverFailure", "[vulkan]")
{
    const std::vector<std::byte> oracle = test::shaderLibraryFile("ColorReadOracle");
    const std::string_view text(reinterpret_cast<const char*>(oracle.data()), oracle.size());
    const size_t headerEnd = text.find("\nspirv ");
    REQUIRE(headerEnd != std::string_view::npos);
    const std::string_view header = text.substr(0, headerEnd + 1);
    constexpr std::string_view kEntryLine = "colorreads readTwoWriteTarget2FragmentMain 3\n";
    const size_t at = header.find(kEntryLine);
    REQUIRE(at != std::string_view::npos);
    REQUIRE((at == 0 || header[at - 1] == '\n'));

    std::vector<std::byte> lowered = oracle;
    lowered[at + kEntryLine.size() - 2] = std::byte{ '1' };
    checkRefused(
        lowered,
        ErrorCategory::DriverFailure,
        "gives \"readTwoWriteTarget2FragmentMain\" a SPIR-V module that declares InputAttachmentIndex 1, which is not in its colorreads mask 1"
    );

    std::vector<std::byte> removed = oracle;
    removed.erase(removed.begin() + static_cast<std::ptrdiff_t>(at), removed.begin() + static_cast<std::ptrdiff_t>(at + kEntryLine.size()));
    checkRefused(
        removed,
        ErrorCategory::DriverFailure,
        "gives \"readTwoWriteTarget2FragmentMain\" a SPIR-V module that declares InputAttachmentIndex 0, which is not in its colorreads mask 0"
    );

    std::vector<std::byte> widened = oracle;
    widened[at + kEntryLine.size() - 2] = std::byte{ '7' };
    CHECK(vulkan::parseShaderLibrary(widened).has_value());
}

TEST_CASE("an InputAttachmentIndex outside an entry's colorreads mask is DriverFailure on any stage", "[vulkan]")
{
#if defined(ROJORHI_VULKAN_SETS)
    constexpr std::string_view kEmptyFacts = "drawid\nvertexwrites\npointsize\n";
#else
    constexpr std::string_view kEmptyFacts = "drawid\n";
#endif
    const auto singleWithColorReads =
        [&](std::string_view entry, std::string_view stage, std::array<uint32_t, 3> size, std::string_view code, std::string_view colorReadsLine = {}) {
            return bytesOf(
                std::format(
                    "{}\nabi {}\nentry {} {} {} {} {} {}\n{}{}spirv {}\n{}",
                    vulkan::kLibraryMagic,
                    core::kShaderAbiVersion,
                    entry,
                    stage,
                    size[0],
                    size[1],
                    size[2],
                    code.size(),
                    kEmptyFacts,
                    colorReadsLine,
                    code.size(),
                    code
                )
            );
        };

    checkRefused(
        singleWithColorReads(
            "vsMain", "vertex", { 0, 0, 0 }, spirv({ { kVertex, "vsMain" } }, decoration(kOpDecorate, { 2, kDecorationInputAttachmentIndex, 0 }))
        ),
        ErrorCategory::DriverFailure,
        "gives \"vsMain\" a SPIR-V module that declares InputAttachmentIndex 0, which is not in its colorreads mask 0"
    );
    checkRefused(
        singleWithColorReads(
            "csMain",
            "compute",
            { 8, 1, 1 },
            spirv({ { kGLCompute, "csMain" } }, localSize(1, 8, 1, 1) + decoration(kOpMemberDecorate, { 2, 0, kDecorationInputAttachmentIndex, 0 }))
        ),
        ErrorCategory::DriverFailure,
        "gives \"csMain\" a SPIR-V module that declares InputAttachmentIndex 0, which is not in its colorreads mask 0"
    );
    checkRefused(
        singleWithColorReads(
            "fsMain",
            "fragment",
            { 0, 0, 0 },
            spirv({ { kFragment, "fsMain" } }, decoration(kOpMemberDecorate, { 2, 1, kDecorationInputAttachmentIndex, 2 })),
            "colorreads fsMain 1\n"
        ),
        ErrorCategory::DriverFailure,
        "gives \"fsMain\" a SPIR-V module that declares InputAttachmentIndex 2, which is not in its colorreads mask 1"
    );
    checkRefused(
        singleWithColorReads(
            "fsMain",
            "fragment",
            { 0, 0, 0 },
            spirv({ { kFragment, "fsMain" } }, decoration(kOpDecorate, { 2, kDecorationInputAttachmentIndex, 4 })),
            "colorreads fsMain 15\n"
        ),
        ErrorCategory::DriverFailure,
        "gives \"fsMain\" a SPIR-V module that declares InputAttachmentIndex 4, which is not in its colorreads mask 15"
    );
    checkRefused(
        singleWithColorReads(
            "fsMain",
            "fragment",
            { 0, 0, 0 },
            spirv({ { kFragment, "fsMain" } }, decoration(kOpDecorate, { 2, kDecorationInputAttachmentIndex, 32 })),
            "colorreads fsMain 15\n"
        ),
        ErrorCategory::DriverFailure,
        "gives \"fsMain\" a SPIR-V module that declares InputAttachmentIndex 32, which is not in its colorreads mask 15"
    );
    checkRefused(
        singleWithColorReads(
            "fsMain", "fragment", { 0, 0, 0 }, spirv({ { kFragment, "fsMain" } }, decoration(kOpDecorate, { 2, kDecorationInputAttachmentIndex }))
        ),
        ErrorCategory::DriverFailure,
        "gives \"fsMain\" a SPIR-V module whose InputAttachmentIndex decoration at word"
    );
    checkRefused(
        singleWithColorReads(
            "fsMain", "fragment", { 0, 0, 0 }, spirv({ { kFragment, "fsMain" } }, decoration(kOpMemberDecorate, { 2, 0, kDecorationInputAttachmentIndex }))
        ),
        ErrorCategory::DriverFailure,
        "gives \"fsMain\" a SPIR-V module whose InputAttachmentIndex decoration at word"
    );
    CHECK(
        vulkan::parseShaderLibrary(singleWithColorReads(
                                       "fsMain",
                                       "fragment",
                                       { 0, 0, 0 },
                                       spirv({ { kFragment, "fsMain" } }, decoration(kOpDecorate, { 2, kDecorationInputAttachmentIndex, 0 })),
                                       "colorreads fsMain 3\n"
                                   ))
            .has_value()
    );
}
