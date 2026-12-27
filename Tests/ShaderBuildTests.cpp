#include "ShaderList.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// xmake runs a test from its target directory, which is where the build wrote Shaders/.
TEST_CASE("every conformance shader compiles to MSL, SPIR-V, HLSL and a Vulkan library", "[abi]")
{
    const std::filesystem::path directory = "Shaders";
    for (const std::string_view name : kConformanceShaders)
    {
        for (const char* extension : { ".metal", ".spv", ".vklib", ".hlsl" })
        {
            const auto output = directory / (std::string(name) + extension);
            INFO(output.string());
            CHECK(std::filesystem::exists(output));
        }
    }
}

// An SPIR-V module is a 5-word header, then instructions whose first word is (word count << 16) | opcode.
static constexpr std::size_t kSpirvHeaderWords = 5;

static bool declaresCapability(const std::vector<std::uint32_t>& words, std::uint32_t capability)
{
    constexpr std::uint32_t kOpCapability = 17;
    for (std::size_t at = kSpirvHeaderWords; at < words.size();)
    {
        const std::uint32_t count = words[at] >> 16;
        if (count == 0)
        {
            return false;
        }
        if ((words[at] & 0xFFFF) == kOpCapability && at + 1 < words.size() && words[at + 1] == capability)
        {
            return true;
        }
        at += count;
    }
    return false;
}

// A literal string operand: NUL-terminated UTF-8 packed little-endian into words.
static std::string spirvString(const std::vector<std::uint32_t>& words, std::size_t first, std::size_t end)
{
    std::string text;
    for (std::size_t at = first; at < end; ++at)
    {
        for (int shift = 0; shift < 32; shift += 8)
        {
            const char character = static_cast<char>((words[at] >> shift) & 0xFF);
            if (character == '\0')
            {
                return text;
            }
            text.push_back(character);
        }
    }
    return text;
}

static std::string readFile(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

// The header lines up to and including the first that starts with `last`, and the offset after it; a file with no
// such line gives every line.
static std::vector<std::string> headerLines(const std::string& bytes, std::string_view last, std::size_t& end)
{
    std::vector<std::string> lines;
    end = 0;
    while (end < bytes.size() && (lines.empty() || !lines.back().starts_with(last)))
    {
        const std::size_t newline = bytes.find('\n', end);
        if (newline == std::string::npos)
        {
            break;
        }
        lines.push_back(bytes.substr(end, newline - end));
        end = newline + 1;
    }
    return lines;
}

// A .vklib, read as chapter 05's library section gives it: the header lines, and each entry's line split into its
// fields with that entry's SPIR-V module, the slice its seventh field counts.
struct VulkanEntry
{
    std::string name;
    std::string stage;
    std::string size;
    std::string bytes;
    std::vector<std::uint32_t> words;
};

struct VulkanLibrary
{
    std::vector<std::string> lines;
    std::vector<VulkanEntry> entries;
    std::size_t payload = 0;
    std::string bytes;
};

static VulkanLibrary readVulkanLibrary(std::string_view name)
{
    VulkanLibrary library;
    library.bytes = readFile(std::filesystem::path("Shaders") / (std::string(name) + ".vklib"));
    library.lines = headerLines(library.bytes, "spirv ", library.payload);
    std::size_t at = library.payload;
    for (const std::string& line : library.lines)
    {
        if (!line.starts_with("entry "))
        {
            continue;
        }
        std::vector<std::string> fields;
        for (std::size_t first = 0; first <= line.size();)
        {
            const std::size_t space = std::min(line.find(' ', first), line.size());
            fields.push_back(line.substr(first, space - first));
            first = space + 1;
        }
        if (fields.size() != 7)
        {
            continue;
        }
        VulkanEntry entry{ fields[1], fields[2], fields[3] + " " + fields[4] + " " + fields[5], {}, {} };
        const std::size_t count = std::stoul(fields[6]);
        entry.bytes = library.bytes.substr(std::min(at, library.bytes.size()), count);
        at += count;
        entry.words.resize(entry.bytes.size() / sizeof(std::uint32_t));
        std::copy_n(entry.bytes.data(), entry.words.size() * sizeof(std::uint32_t), reinterpret_cast<char*>(entry.words.data()));
        library.entries.push_back(std::move(entry));
    }
    return library;
}

TEST_CASE("write-only accessors lower to write-only storage textures", "[abi]")
{
    std::ifstream file("Shaders/AbiWriteOnly.metal");
    const std::string msl((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    CHECK(msl.find("access::write>") != std::string::npos);
    CHECK(msl.find("access::read_write>") == std::string::npos);

    constexpr std::uint32_t kStorageImageReadWithoutFormat = 55;
    constexpr std::uint32_t kStorageImageWriteWithoutFormat = 56;
    const VulkanLibrary library = readVulkanLibrary("AbiWriteOnly");
    REQUIRE(!library.entries.empty());
    for (const VulkanEntry& entry : library.entries)
    {
        INFO(entry.name);
        CHECK(declaresCapability(entry.words, kStorageImageWriteWithoutFormat));
        CHECK_FALSE(declaresCapability(entry.words, kStorageImageReadWithoutFormat));
    }
}

TEST_CASE("unsigned accessors of every texture shape lower to unsigned texture types", "[abi]")
{
    const auto readText = [](const char* name) {
        std::ifstream file(name);
        return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    };
    // AbiUintTextures reads or writes each shape the module names through an unsigned element type.
    const std::string msl = readText("Shaders/AbiUintTextures.metal");
    for (const char* type : { "texture1d<uint, access::sample>",
                              "texture1d_array<uint, access::sample>",
                              "texture2d<uint, access::sample>",
                              "texture2d_array<uint, access::sample>",
                              "texture3d<uint, access::sample>",
                              "texturecube<uint, access::sample>",
                              "texturecube_array<uint, access::sample>",
                              "texture2d_ms<uint, access::read>",
                              "texture2d_ms_array<uint, access::read>",
                              "texture1d<uint, access::read_write>",
                              "texture1d_array<uint, access::read_write>",
                              "texture2d<uint, access::read_write>",
                              "texture2d_array<uint, access::read_write>",
                              "texture3d<uint, access::read_write>",
                              "texture1d<uint, access::write>",
                              "texture1d_array<uint, access::write>",
                              "texture2d<uint, access::write>",
                              "texture2d_array<uint, access::write>",
                              "texture3d<uint, access::write>" })
    {
        INFO(type);
        CHECK(msl.find(type) != std::string::npos);
    }
    const std::string hlsl = readText("Shaders/AbiUintTextures.hlsl");
    for (const char* type : { "Texture1D<uint ",
                              "Texture1DArray<uint2 ",
                              "Texture2D<uint4 ",
                              "Texture2DArray<uint4 ",
                              "Texture3D<uint2 ",
                              "TextureCube<uint4 ",
                              "TextureCubeArray<uint4 ",
                              "Texture2DMS<uint4 ",
                              "Texture2DMSArray<uint4 ",
                              "RWTexture1D<uint ",
                              "RWTexture1DArray<uint4 ",
                              "RWTexture2D<uint4 ",
                              "RWTexture2DArray<uint ",
                              "RWTexture3D<uint4 " })
    {
        INFO(type);
        CHECK(hlsl.find(type) != std::string::npos);
    }
}

TEST_CASE("readSample narrows Metal's four-component read to each element width", "[abi]")
{
    std::ifstream file("Shaders/AbiMultisample.metal");
    const std::string msl((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    // Each kernel reads once, and what follows the read's closing parenthesis is its swizzle: `.x` for float and uint,
    // `.xy` for float2 and uint2, `.xyz` for float3, and nothing for float4 and uint4, which take the read whole. MSL
    // refuses to narrow a vector implicitly, so a missing swizzle would fail the Metal compile; this pins which one each
    // width gets, and that none reorders the components.
    constexpr std::array<std::pair<std::string_view, std::string_view>, 7> kElements{ {
        { "Float", ".x" },
        { "Float2", ".xy" },
        { "Float3", ".xyz" },
        { "Float4", "" },
        { "Uint", ".x" },
        { "Uint2", ".xy" },
        { "Uint4", "" },
    } };
    for (const std::string_view shape : { "ms2D", "ms2DArray" })
    {
        for (const auto& [element, swizzle] : kElements)
        {
            const std::string entry = std::format("{}{}Main", shape, element);
            CAPTURE(entry);
            const std::size_t kernel = msl.find(std::format("[[kernel]] void {}(", entry));
            REQUIRE(kernel != std::string::npos);
            const std::size_t read = msl.find(".read(", kernel);
            REQUIRE(read != std::string::npos);
            // The read's own closing parenthesis, then the text up to the statement's end without the parentheses that
            // close the expression around it.
            std::size_t close = read + std::string_view(".read").size();
            for (int depth = 0; close < msl.size(); ++close)
            {
                depth += msl[close] == '(' ? 1 : msl[close] == ')' ? -1 : 0;
                if (depth == 0)
                {
                    break;
                }
            }
            const std::size_t end = msl.find(';', close);
            REQUIRE(end != std::string::npos);
            std::string_view after(msl.data() + close + 1, end - close - 1);
            while (after.ends_with(')'))
            {
                after.remove_suffix(1);
            }
            CHECK(after == swizzle);
        }
    }
}

// SPIR-V binds through the two descriptor heaps, with no descriptor set, no binding and no
// NonUniform decoration, since `rojoRHI::nonUniform` lowers to nothing there, and each heap is indexed at the size
// of its own descriptor type, never Slang's unified stride.
TEST_CASE("SPIR-V binds through the descriptor heaps", "[abi]")
{
    constexpr std::uint32_t kOpEntryPoint = 15;
    constexpr std::uint32_t kOpTypeRuntimeArray = 29;
    constexpr std::uint32_t kOpFunction = 54;
    constexpr std::uint32_t kOpDecorate = 71;
    constexpr std::uint32_t kOpDecorateId = 332;
    constexpr std::uint32_t kOpUntypedAccessChain = 4419;
    constexpr std::uint32_t kOpConstantSizeOf = 5129;
    constexpr std::uint32_t kBuiltIn = 11;
    constexpr std::uint32_t kArrayStride = 6;
    constexpr std::uint32_t kBinding = 33;
    constexpr std::uint32_t kDescriptorSet = 34;
    constexpr std::uint32_t kNonUniform = 5300;
    constexpr std::uint32_t kSamplerHeap = 5122;
    constexpr std::uint32_t kResourceHeap = 5123;
    constexpr std::uint32_t kArrayStrideId = 5124;
    constexpr std::uint32_t kDescriptorHeapCapability = 5128;

    // The files whose every entry fetches through the resource heap, and those that also sample.
    const std::set<std::string_view> resourceFiles = { "AbiTextures", "AbiWriteOnly", "AbiFragment", "AbiMultisample" };
    const std::set<std::string_view> samplerFiles = { "AbiTextures", "AbiFragment" };

    for (const std::string_view name : kConformanceShaders)
    {
        const VulkanLibrary library = readVulkanLibrary(name);
        REQUIRE(!library.entries.empty());
        bool samples = false;
        for (const VulkanEntry& entry : library.entries)
        {
            INFO(std::string(name) + ".vklib entry " + entry.name);
            const std::vector<std::uint32_t>& words = entry.words;
            REQUIRE(words.size() > kSpirvHeaderWords);

            std::map<std::uint32_t, std::uint32_t> heaps;
            std::map<std::uint32_t, std::uint32_t> elementOf;
            std::map<std::uint32_t, std::uint32_t> sizeOf;
            std::vector<std::pair<std::uint32_t, std::uint32_t>> strides;
            std::set<std::uint32_t> literalStrides;
            std::set<std::uint32_t> entryFunctions;
            std::map<std::uint32_t, std::set<std::uint32_t>> fetchedIn;
            std::map<std::uint32_t, std::uint32_t> chainBaseType;
            std::uint32_t function = 0;
            for (std::size_t at = kSpirvHeaderWords; at < words.size();)
            {
                const std::uint32_t count = words[at] >> 16;
                const std::uint32_t opcode = words[at] & 0xFFFF;
                REQUIRE(count != 0);
                REQUIRE(at + count <= words.size());
                if (opcode == kOpDecorate && count >= 3)
                {
                    const std::uint32_t decoration = words[at + 2];
                    INFO("decoration " + std::to_string(decoration) + " on %" + std::to_string(words[at + 1]));
                    CHECK(decoration != kBinding);
                    CHECK(decoration != kDescriptorSet);
                    CHECK(decoration != kNonUniform);
                    if (decoration == kBuiltIn && count >= 4 && (words[at + 3] == kSamplerHeap || words[at + 3] == kResourceHeap))
                    {
                        heaps[words[at + 1]] = words[at + 3];
                    }
                    if (decoration == kArrayStride)
                    {
                        literalStrides.insert(words[at + 1]);
                    }
                }
                else if (opcode == kOpDecorateId && count >= 4 && words[at + 2] == kArrayStrideId)
                {
                    strides.emplace_back(words[at + 1], words[at + 3]);
                }
                else if (opcode == kOpTypeRuntimeArray && count >= 3)
                {
                    elementOf[words[at + 1]] = words[at + 2];
                }
                else if (opcode == kOpConstantSizeOf && count >= 4)
                {
                    sizeOf[words[at + 2]] = words[at + 3];
                }
                else if (opcode == kOpEntryPoint && count >= 3)
                {
                    entryFunctions.insert(words[at + 2]);
                }
                else if (opcode == kOpFunction && count >= 3)
                {
                    function = words[at + 2];
                }
                else if (opcode == kOpUntypedAccessChain && count >= 5 && heaps.contains(words[at + 4]))
                {
                    fetchedIn[function].insert(heaps[words[at + 4]]);
                    chainBaseType[words[at + 3]] = heaps[words[at + 4]];
                }
                at += count;
            }

            // Every array a heap is indexed through takes its stride from the size of its own element type.
            for (const auto& [array, heap] : chainBaseType)
            {
                INFO("heap array %" + std::to_string(array));
                CHECK_FALSE(literalStrides.contains(array));
                const auto stride = std::ranges::find(strides, array, &std::pair<std::uint32_t, std::uint32_t>::first);
                REQUIRE(stride != strides.end());
                REQUIRE(sizeOf.contains(stride->second));
                CHECK(sizeOf[stride->second] == elementOf[array]);
            }
            // The files that fetch from the heap declare its capability and fetch in each entry function, which
            // Slang inlines into, so a module that no longer reaches a heap cannot pass vacuously.
            if (resourceFiles.contains(name))
            {
                CHECK(declaresCapability(words, kDescriptorHeapCapability));
                REQUIRE(entryFunctions.size() == 1);
                CHECK(fetchedIn[*entryFunctions.begin()].contains(kResourceHeap));
            }
            samples = samples || std::ranges::any_of(fetchedIn, [&](const auto& fetched) { return fetched.second.contains(kSamplerHeap); });
        }
        if (samplerFiles.contains(name))
        {
            CHECK(samples);
        }
    }
}

// Each entry's module, compiled alone, holds that one entry point (chapter 05).
TEST_CASE("every Vulkan library entry's module holds that one entry point", "[abi]")
{
    constexpr std::uint32_t kOpEntryPoint = 15;
    const std::map<std::string, std::uint32_t> modelOf = {
        { "vertex", 0 }, { "fragment", 4 }, { "compute", 5 }, { "task", 5364 }, { "mesh", 5365 },
    };
    std::set<std::string> stages;
    for (const std::string_view name : kConformanceShaders)
    {
        const VulkanLibrary library = readVulkanLibrary(name);
        REQUIRE(!library.entries.empty());
        for (const VulkanEntry& entry : library.entries)
        {
            INFO(std::string(name) + ".vklib entry " + entry.name);
            REQUIRE(entry.words.size() > kSpirvHeaderWords);
            std::vector<std::pair<std::uint32_t, std::string>> points;
            for (std::size_t at = kSpirvHeaderWords; at < entry.words.size();)
            {
                const std::uint32_t count = entry.words[at] >> 16;
                REQUIRE(count != 0);
                REQUIRE(at + count <= entry.words.size());
                if ((entry.words[at] & 0xFFFF) == kOpEntryPoint && count >= 4)
                {
                    points.emplace_back(entry.words[at + 1], spirvString(entry.words, at + 3, at + count));
                }
                at += count;
            }
            REQUIRE(points.size() == 1);
            CHECK(points[0].second == entry.name);
            REQUIRE(modelOf.contains(entry.stage));
            CHECK(points[0].first == modelOf.at(entry.stage));
            stages.insert(entry.stage);
        }
    }
    // The conformance shaders reach every stage word, so the evidence covers each.
    CHECK(stages == std::set<std::string>{ "vertex", "fragment", "compute", "task", "mesh" });
}

// A .vklib is the header of chapter 05's library section, its drawid and vertexwrites lines included, then each entry's
// module. The pointsize line is the Null library's alone here.
TEST_CASE("every conformance shader packages a Vulkan library with its drawid line", "[abi]")
{
    // The entries whose module reads DrawIndex; every other file reads it in none. AbiMesh's `meshPortableMain` reads
    // the identifier from its payload alone, the portable form, so its line leaves it out.
    const std::map<std::string_view, std::string> expected = {
        { "AbiMesh", "drawid taskMain meshMain" },   { "AbiVertex", "drawid vertexMain" },
        { "DrawOracle", "drawid oracleVertexMain" }, { "MeshOracle", "drawid oracleTaskMain oracleMeshOnlyMain" },
        { "MeshRootOracle", "drawid rootTaskMain" },
    };
    // The files with a vertex entry that writes memory or uses a storage image; no other file has the line.
    const std::map<std::string_view, std::string> writes = { { "AbiVertex", "vertexwrites vertexMain" } };
    // The files with a vertex entry that stores a point size; no other .nulllib has the line.
    const std::map<std::string_view, std::string> sizes = { { "PointFaceOracle", "pointsize pointFaceVertexMain" }, { "Standard", "pointsize vsPointsMain" } };
    // The files with an entry that declares Float16, before any waves line; no other file has it.
    const std::map<std::string_view, std::string> halves = { { "AbiFloat16", "float16 halfMain halfMemoryMain halfBitsMain" },
                                                             { "AbiFloat16Vertex", "float16 halfVertexMain" } };
    // The files with a compute entry that declares ballot or arithmetic wave operations; no other file has it.
    const std::map<std::string_view, std::string> waves = { { "WaveArrivalOracle", "waves arrivalMain:ballot,arithmetic" },
                                                            { "WaveOpsOracle", "waves waveOpsMain:ballot,arithmetic" },
                                                            { "WaveOracle", "waves firstWaveMain:ballot secondWaveMain:ballot" } };
    for (const std::string_view name : kConformanceShaders)
    {
        const std::filesystem::path directory = "Shaders";
        INFO(std::string(name) + ".vklib");
        const VulkanLibrary library = readVulkanLibrary(name);
        const std::vector<std::string>& lines = library.lines;
        REQUIRE(lines.size() >= 5);
        CHECK(lines[0] == "rojorhi.vulkan.shaderlibrary");
        CHECK(lines[1] == "abi 3");

        // The entry lines are the Null library's, in its order, each with a threadgroup size and a byte count; the
        // drawid line follows them, once, the Null library's own, then its vertexwrites, float16 and waves lines if it
        // has them, and the spirv line ends the header.
        std::size_t nullEnd = 0;
        std::vector<std::string> nullLines = headerLines(readFile(directory / (std::string(name) + ".nulllib")), "\n", nullEnd);
        REQUIRE(nullLines.size() >= 4);
        nullLines.erase(nullLines.begin(), nullLines.begin() + 2);
        const auto waved = waves.find(name);
        const std::size_t wave = waved != waves.end() ? 1 : 0;
        if (wave != 0)
        {
            CHECK(nullLines.back() == waved->second);
            CHECK(lines[lines.size() - 2] == waved->second);
            nullLines.pop_back();
        }
        const auto halved = halves.find(name);
        const std::size_t half = halved != halves.end() ? 1 : 0;
        if (half != 0)
        {
            CHECK(nullLines.back() == halved->second);
            CHECK(lines[lines.size() - 2 - wave] == halved->second);
            nullLines.pop_back();
        }
        if (const auto sizer = sizes.find(name); sizer != sizes.end())
        {
            CHECK(nullLines.back() == sizer->second);
            nullLines.pop_back();
        }
        const auto written = writes.find(name);
        const std::size_t extra = written != writes.end() ? 1 : 0;
        if (extra != 0)
        {
            CHECK(nullLines.back() == written->second);
            CHECK(lines[lines.size() - 2 - wave - half] == written->second);
            nullLines.pop_back();
        }
        const std::string nullDrawId = nullLines.back();
        nullLines.pop_back();
        REQUIRE(lines.size() == nullLines.size() + 4 + extra + half + wave);
        CHECK(lines[lines.size() - 2 - extra - half - wave] == nullDrawId);
        REQUIRE(library.entries.size() == nullLines.size());
        std::size_t total = 0;
        std::string modules;
        for (std::size_t index = 0; index < nullLines.size(); ++index)
        {
            const VulkanEntry& entry = library.entries[index];
            INFO(lines[index + 2]);
            const std::string nullSize = entry.stage == "compute" ? " " + entry.size : "";
            CHECK(std::format("entry {} {}{}", entry.name, entry.stage, nullSize) == nullLines[index]);
            const bool sized = entry.stage != "vertex" && entry.stage != "fragment";
            CHECK((sized ? entry.size != "0 0 0" : entry.size == "0 0 0"));
            CHECK(lines[index + 2] == std::format("entry {} {} {} {}", entry.name, entry.stage, entry.size, entry.bytes.size()));
            CHECK(entry.bytes.size() % 4 == 0);
            CHECK(entry.bytes.compare(0, 4, std::string("\x03\x02\x23\x07", 4)) == 0);
            total += entry.bytes.size();
            // A file of several entries compiles each alone; a file of one has one module.
            const std::string file = nullLines.size() == 1 ? std::string(name) + ".spv" : std::format("{}.{}.spv", name, entry.name);
            modules += readFile(directory / file);
        }
        const auto named = expected.find(name);
        CHECK(lines[lines.size() - 2 - extra - half - wave] == (named != expected.end() ? named->second : std::string("drawid")));
        CHECK(lines.back() == std::format("spirv {}", total));
        CHECK(library.bytes.size() - library.payload == total);
        CHECK(library.bytes.substr(library.payload) == modules);
    }
}

TEST_CASE("D3D12 shader records mark only compute wave entries with -O0", "[abi]")
{
    if (!kD3D12LibrariesBuilt)
    {
        SKIP("the build had no DXC");
    }
    const auto isSha256Hex = [](const std::string& text) {
        return text.size() == 64 && std::all_of(text.begin(), text.end(), [](unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
    };
    const std::filesystem::path directory = "Shaders";
    const std::map<std::string_view, std::vector<std::string>> waveRecords = {
        { "WaveArrivalOracle", { "arrivalMain" } },
        { "WaveBasicOracle", { "waveBasicMain" } },
        { "WaveOpsOracle", { "waveOpsMain" } },
        { "WaveOracle", { "firstWaveMain", "secondWaveMain" } },
        { "WaveRuleProbe", { "firstLaneOnlyMain", "hlslOnlyWaveMain" } },
    };
    for (const std::string_view name : kConformanceShaders)
    {
        const auto libraryPath = directory / (std::string(name) + ".d3d12lib");
        INFO(libraryPath.string());
        REQUIRE(std::filesystem::exists(libraryPath));
        std::size_t libraryEnd = 0;
        const std::vector<std::string> libraryLines = headerLines(readFile(libraryPath), "dxil ", libraryEnd);
        std::map<std::string, std::string> libraryEntries;
        for (const std::string& line : libraryLines)
        {
            if (!line.starts_with("entry "))
            {
                continue;
            }
            std::istringstream stream(line);
            std::vector<std::string> fields;
            for (std::string field; stream >> field;)
            {
                fields.push_back(std::move(field));
            }
            REQUIRE(fields.size() == 7);
            const std::string expectedStage = fields[2] == "task" ? "amplification" : fields[2];
            CHECK(libraryEntries.emplace(fields[1], expectedStage).second);
        }
        REQUIRE(!libraryEntries.empty());

        const auto path = directory / (std::string(name) + ".precision");
        INFO(path.string());
        REQUIRE(std::filesystem::exists(path));
        std::size_t end = 0;
        const std::vector<std::string> lines = headerLines(readFile(path), "\n", end);
        std::map<std::string, std::string> recordedEntries;
        std::size_t dxilEntryCount = 0;
        std::vector<std::string> o0Entries;
        for (std::string line : lines)
        {
            if (line.ends_with('\r'))
            {
                line.pop_back();
            }
            if (line.starts_with("dxil-entry "))
            {
                std::istringstream stream(line);
                std::vector<std::string> fields;
                for (std::string field; stream >> field;)
                {
                    fields.push_back(std::move(field));
                }
                INFO(line);
                REQUIRE(fields.size() == 5);
                CHECK(fields[0] == "dxil-entry");
                CHECK((fields[3] == "-O0" || fields[3] == "default"));
                CHECK(isSha256Hex(fields[4]));
                CHECK(recordedEntries.emplace(fields[1], fields[2]).second);
                if (fields[3] == "-O0")
                {
                    CHECK(fields[2] == "compute");
                    o0Entries.push_back(fields[1]);
                }
                ++dxilEntryCount;
            }
        }
        CHECK(dxilEntryCount == libraryEntries.size());
        CHECK(recordedEntries == libraryEntries);
        if (const auto expected = waveRecords.find(name); expected != waveRecords.end())
        {
            CHECK(o0Entries == expected->second);
        }
        else
        {
            CHECK(o0Entries.empty());
        }
    }
}
