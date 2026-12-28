//----------------------------------------------------------------------------------------------------------------------
/// @file ShaderLibraryTests.cpp
/// @brief Tests the RojoRHI shader library containers, the Null libraries the build writes and the embedded library.
//----------------------------------------------------------------------------------------------------------------------
#include "Core/Pipelines.h"
#include "EmbeddedShaders.h"
#include "ShaderList.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    // A production reader lives in each backend; the readers here only check what the build wrote.

    struct LibraryFormat
    {
        std::string_view magic;
        std::string_view extension;
        std::string_view closing;      // The first word of the last header line, a payload byte count follows it.
        std::size_t entryTokens;       // The fields of an `entry` line, the word included.
        std::string_view payloadMagic; // The four bytes that start the metallib, or each entry's DXIL.
    };

    constexpr LibraryFormat kMetal = { "rojorhi.metal4.shaderlibrary", ".metal4lib", "metallib", 6, "MTLB" };
    constexpr LibraryFormat kD3D12 = { "rojorhi.d3d12.shaderlibrary", ".d3d12lib", "dxil", 7, "DXBC" };

    struct LibraryEntry
    {
        std::string name;
        std::string stage;                 // The stage word, as `core::stageName` spells it.
        std::array<uint64_t, 3> size = {}; // The threadgroup size; zero for vertex and fragment.
        uint64_t bytes = 0;                // The DXIL byte count of a D3D12 entry line; zero for Metal, which has none.

        // The byte count is read, not compared.
        friend bool operator==(const LibraryEntry& left, const LibraryEntry& right)
        {
            return left.name == right.name && left.stage == right.stage && left.size == right.size;
        }
    };

    struct ColorRead
    {
        std::string name;
        uint64_t mask = 0;

        friend bool operator==(const ColorRead&, const ColorRead&) = default;
    };

    struct PinnedColorRead
    {
        std::string_view name;
        uint64_t mask;
    };

    // Pinned colorreads lines for the current ColorReadOracle entries; other entries in that file are only required
    // to be well formed so later entries can be added without editing this table.
    constexpr std::array<PinnedColorRead, 4> kColorReadOracle = { {
        { "readStoreFragmentMain", 1 },
        { "readTwoWriteTarget2FragmentMain", 3 },
        { "readHelperFragmentMain", 1 },
        { "readIgnoreFragmentMain", 1 },
    } };

    // Read up to and including the closing line.
    struct LibraryHeader
    {
        uint64_t abi = 0;
        std::vector<LibraryEntry> entries;
        std::optional<std::string> drawId;   // What follows the word on the `drawid` line; absent with no line.
        std::optional<std::string> float16;  // The same of the `float16` line.
        std::vector<std::string> noPosition; // `noposition <name>` lines, in file order (Metal 4 only).
        std::vector<ColorRead> colorReads;   // Trailing `colorreads <name> <mask>` lines, in file order.
        uint64_t declaredBytes = 0;
        std::vector<char> payload; // The bytes after the closing line, to the end of the file.
        std::string error;         //"line <n>: <breach>" for the first breach; empty when there is none.
    };

    std::vector<char> readFile(const std::filesystem::path& file)
    {
        std::ifstream stream(file, std::ios::binary);
        return { std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
    }

    // A canonical unsigned decimal: digits only, no sign, no leading zero except for 0 itself.
    std::optional<uint64_t> canonicalNumber(std::string_view text)
    {
        if (text.empty() || (text.size() > 1 && text.front() == '0'))
        {
            return std::nullopt;
        }
        uint64_t value = 0;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (error != std::errc() || end != text.data() + text.size())
        {
            return std::nullopt;
        }
        return value;
    }

    bool validName(std::string_view name)
    {
        const auto letter = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
        const auto digit = [](char c) { return c >= '0' && c <= '9'; };
        if (name.empty() || !letter(name.front()))
        {
            return false;
        }
        for (const char c : name)
        {
            if (!letter(c) && !digit(c))
            {
                return false;
            }
        }
        return true;
    }

    std::vector<std::string_view> splitSpaces(std::string_view line)
    {
        std::vector<std::string_view> tokens;
        for (std::size_t first = 0;;)
        {
            const std::size_t space = line.find(' ', first);
            tokens.push_back(line.substr(first, space == std::string_view::npos ? std::string_view::npos : space - first));
            if (space == std::string_view::npos)
            {
                return tokens;
            }
            first = space + 1;
        }
    }

    bool knownStage(std::string_view stage)
    {
        bool known = false;
        for (const core::ShaderStage candidate :
             { core::ShaderStage::Vertex, core::ShaderStage::Fragment, core::ShaderStage::Task, core::ShaderStage::Mesh, core::ShaderStage::Compute })
        {
            known = known || core::stageName(candidate) == stage;
        }
        return known;
    }

    // Reads an `entry <name> <stage> <x> <y> <z>` line, with a trailing byte count in a D3D12 library, into `header`, or
    // returns the breach.
    std::string readEntry(const LibraryFormat& format, std::string_view line, LibraryHeader& header, std::set<std::string, std::less<>>& names)
    {
        const std::vector<std::string_view> tokens = splitSpaces(line);
        if (tokens.size() != format.entryTokens)
        {
            return std::format("an entry line holds {} tokens, not {}", tokens.size(), format.entryTokens);
        }
        LibraryEntry entry;
        entry.name = tokens[1];
        entry.stage = tokens[2];
        if (!validName(entry.name))
        {
            return std::format("entry name '{}' is not [A-Za-z_][A-Za-z0-9_]*", entry.name);
        }
        if (!names.insert(entry.name).second)
        {
            return std::format("entry '{}' is repeated", entry.name);
        }
        if (!knownStage(entry.stage))
        {
            return std::format("entry '{}' has unknown stage '{}'", entry.name, entry.stage);
        }
        for (std::size_t axis = 0; axis < 3; ++axis)
        {
            const std::optional<uint64_t> value = canonicalNumber(tokens[3 + axis]);
            if (!value)
            {
                return std::format("entry '{}' size '{}' is not a canonical number", entry.name, tokens[3 + axis]);
            }
            entry.size[axis] = *value;
        }
        const bool sized = entry.stage == "compute" || entry.stage == "task" || entry.stage == "mesh";
        for (const uint64_t extent : entry.size)
        {
            if (sized ? extent == 0 : extent != 0)
            {
                return std::format("{} entry '{}' size {} {} {} breaks the size rule", entry.stage, entry.name, entry.size[0], entry.size[1], entry.size[2]);
            }
        }
        if (format.entryTokens == 7)
        {
            const std::optional<uint64_t> bytes = canonicalNumber(tokens[6]);
            if (!bytes || *bytes == 0)
            {
                return std::format("entry '{}' byte count '{}' is not a canonical nonzero number", entry.name, tokens[6]);
            }
            entry.bytes = *bytes;
        }
        header.entries.push_back(std::move(entry));
        return {};
    }

    bool isNoPositionLine(std::string_view line)
    {
        return line == "noposition" || line.starts_with("noposition ");
    }

    bool isColorReadsLine(std::string_view line)
    {
        return line == "colorreads" || line.starts_with("colorreads ");
    }

    // Parses one `colorreads <name> <mask>` line against `entryStages` (name -> stage) and `seen` fragment names.
    std::optional<ColorRead> readColorRead(
        std::string_view line, const std::map<std::string, std::string, std::less<>>& entryStages, std::set<std::string, std::less<>>& seen, std::string& breach
    )
    {
        const std::vector<std::string_view> tokens = splitSpaces(line);
        if (tokens.size() != 3 || tokens[0] != "colorreads")
        {
            breach = std::format("a colorreads line holds {} tokens, not 3", tokens.size());
            return std::nullopt;
        }
        const auto stage = entryStages.find(tokens[1]);
        if (stage == entryStages.end())
        {
            breach = std::format("colorreads names '{}', which is no entry of the library", tokens[1]);
            return std::nullopt;
        }
        if (stage->second != "fragment")
        {
            breach = std::format("colorreads names {} entry '{}', which is not a fragment entry", stage->second, tokens[1]);
            return std::nullopt;
        }
        if (!seen.insert(std::string(tokens[1])).second)
        {
            breach = std::format("colorreads names '{}' twice", tokens[1]);
            return std::nullopt;
        }
        const std::optional<uint64_t> mask = canonicalNumber(tokens[2]);
        if (!mask || *mask < 1 || *mask > 15)
        {
            breach = std::format("colorreads entry '{}' mask '{}' is not a canonical number from 1 to 15", tokens[1], tokens[2]);
            return std::nullopt;
        }
        return ColorRead{ std::string(tokens[1]), *mask };
    }

    // Reads LF-ended header lines up to and including the closing `metallib <n>` or `dxil <n>`, never the payload as text.
    LibraryHeader readHeader(const LibraryFormat& format, std::span<const char> bytes)
    {
        LibraryHeader header;
        std::set<std::string, std::less<>> names;
        std::map<std::string, std::string, std::less<>> entryStages;
        std::set<std::string, std::less<>> noPositionNames;
        std::set<std::string, std::less<>> colorReadNames;
        std::size_t at = 0;
        for (std::size_t number = 1;; ++number)
        {
            const auto fail = [&](std::string breach) {
                header.error = std::format("line {}: {}", number, breach);
                return header;
            };
            const std::string_view rest(bytes.data() + at, bytes.size() - at);
            const std::size_t end = rest.find('\n');
            if (end == std::string_view::npos)
            {
                return fail(std::format("the header ends before the {} line", format.closing));
            }
            const std::string_view line = rest.substr(0, end);
            at += end + 1;
            if (line.find('\r') != std::string_view::npos)
            {
                return fail("the line holds a carriage return");
            }
            if (number == 1)
            {
                if (line != format.magic)
                {
                    return fail(std::format("the first line is not '{}'", format.magic));
                }
                continue;
            }
            if (number == 2)
            {
                const std::optional<uint64_t> abi = line.starts_with("abi ") ? canonicalNumber(line.substr(4)) : std::nullopt;
                if (!abi)
                {
                    return fail("the second line is not 'abi <number>'");
                }
                header.abi = *abi;
                continue;
            }
            if (line.starts_with("entry "))
            {
                if (header.drawId)
                {
                    return fail("an entry line follows the drawid line");
                }
                if (!header.noPosition.empty())
                {
                    return fail("an entry line follows a noposition line");
                }
                if (!header.colorReads.empty())
                {
                    return fail("an entry line follows a colorreads line");
                }
                std::string breach = readEntry(format, line, header, names);
                if (!breach.empty())
                {
                    return fail(std::move(breach));
                }
                entryStages.emplace(header.entries.back().name, header.entries.back().stage);
                continue;
            }
            if (isNoPositionLine(line))
            {
                if (format.magic != kMetal.magic)
                {
                    return fail("a noposition line in a container other than Metal 4");
                }
                if (header.entries.empty())
                {
                    return fail("a noposition line follows no entry line");
                }
                if (!header.colorReads.empty())
                {
                    return fail("a noposition line follows a colorreads line");
                }
                const std::vector<std::string_view> tokens = splitSpaces(line);
                if (tokens.size() != 2 || tokens[0] != "noposition" || tokens[1].empty())
                {
                    return fail("a noposition line is not 'noposition <name>'");
                }
                const auto stage = entryStages.find(tokens[1]);
                if (stage == entryStages.end())
                {
                    return fail(std::format("noposition names '{}', which is no entry of the library", tokens[1]));
                }
                if (stage->second != "vertex")
                {
                    return fail(std::format("noposition names {} entry '{}', which is not a vertex entry", stage->second, tokens[1]));
                }
                if (!noPositionNames.insert(std::string(tokens[1])).second)
                {
                    return fail(std::format("noposition names '{}' twice", tokens[1]));
                }
                header.noPosition.emplace_back(tokens[1]);
                continue;
            }
            // Chapter 05 part 4: at most one `drawid` line, after the last entry line; the backends judge its names.
            if (line == "drawid" || line.starts_with("drawid "))
            {
                if (!header.colorReads.empty())
                {
                    return fail("a drawid line follows a colorreads line");
                }
                if (header.drawId)
                {
                    return fail("a second drawid line");
                }
                if (header.entries.empty())
                {
                    return fail("the drawid line follows no entry line");
                }
                header.drawId = std::string(line.substr(6));
                continue;
            }
            if (line == "float16" || line.starts_with("float16 "))
            {
                if (!header.colorReads.empty())
                {
                    return fail("a float16 line follows a colorreads line");
                }
                if (!header.drawId || header.float16)
                {
                    return fail("a float16 line before the drawid line, or a second one");
                }
                header.float16 = std::string(line.substr(7));
                continue;
            }
            if (isColorReadsLine(line))
            {
                if (header.entries.empty())
                {
                    return fail("a colorreads line follows no entry line");
                }
                std::string breach;
                std::optional<ColorRead> read = readColorRead(line, entryStages, colorReadNames, breach);
                if (!read)
                {
                    return fail(std::move(breach));
                }
                header.colorReads.push_back(std::move(*read));
                continue;
            }
            const std::string closing = std::format("{} ", format.closing);
            if (!line.starts_with(closing))
            {
                return fail(std::format("'{}' is neither an entry line nor the {} line", line, format.closing));
            }
            if (header.entries.empty())
            {
                return fail(std::format("the {} line follows no entry line", format.closing));
            }
            const std::optional<uint64_t> count = canonicalNumber(line.substr(closing.size()));
            if (!count)
            {
                return fail(std::format("the {} line holds no canonical byte count", format.closing));
            }
            header.declaredBytes = *count;
            header.payload.assign(bytes.begin() + static_cast<std::ptrdiff_t>(at), bytes.end());
            if (header.declaredBytes != header.payload.size())
            {
                return fail(std::format("the {} line declares {} bytes but {} follow", format.closing, header.declaredBytes, header.payload.size()));
            }
            return header;
        }
    }

    // Catch2 prints a failed comparison of entries or colorreads through these.
    std::ostream& operator<<(std::ostream& stream, const LibraryEntry& entry)
    {
        return stream << std::format("{} {} {} {} {}", entry.name, entry.stage, entry.size[0], entry.size[1], entry.size[2]);
    }

    std::ostream& operator<<(std::ostream& stream, const ColorRead& read)
    {
        return stream << std::format("{} {}", read.name, read.mask);
    }

    void checkColorReads(std::string_view shader, const std::vector<ColorRead>& colorReads)
    {
        if (shader != "ColorReadOracle")
        {
            CHECK(colorReads.empty());
            return;
        }
        std::vector<ColorRead> pinned;
        for (const ColorRead& read : colorReads)
        {
            if (std::ranges::any_of(kColorReadOracle, [&](const PinnedColorRead& expected) { return expected.name == read.name; }))
            {
                pinned.push_back(read);
            }
        }
        std::vector<ColorRead> expected;
        expected.reserve(kColorReadOracle.size());
        for (const PinnedColorRead& entry : kColorReadOracle)
        {
            expected.push_back({ std::string(entry.name), entry.mask });
        }
        CHECK(pinned == expected);
    }

    // Reads the header of a conformance shader's library and fails the case on a breach. xmake runs a test from its target
    // directory, which is where the build wrote Shaders/.
    LibraryHeader readLibrary(const LibraryFormat& format, std::string_view shader)
    {
        const auto file = std::filesystem::path("Shaders") / (std::string(shader) + std::string(format.extension));
        INFO(file.string());
        REQUIRE(std::filesystem::exists(file));
        LibraryHeader header = readHeader(format, readFile(file));
        INFO(header.error);
        REQUIRE(header.error.empty());
        return header;
    }

    using Entries = std::vector<LibraryEntry>;

    struct ExpectedLibrary
    {
        std::string_view shader; // The entry file's basename.
        Entries entries;         // Its entries, in the order of the reflection.
    };

    // The kernels of AbiTextures: one per texture type, seven sampled, the comparison sample, two multisample and five
    // storage, and one more per multisample type for its size.
    constexpr std::size_t kTextureEntries = 17;

    std::vector<ExpectedLibrary> expectedLibraries()
    {
        return {
            { "AbiMesh",
              { { "taskMain", "task", { 1, 1, 1 } },
                { "meshMain", "mesh", { 3, 1, 1 } },
                { "meshPortableMain", "mesh", { 3, 1, 1 } },
                { "fragmentMain", "fragment", { 0, 0, 0 } } } },
            { "AbiVertex", { { "vertexMain", "vertex", { 0, 0, 0 } } } },
            { "AbiFragment", { { "fragmentMain", "fragment", { 0, 0, 0 } } } },
            { "AbiCompute", { { "computeMain", "compute", { 1, 1, 1 } } } },
            { "Standard",
              { { "vsMain", "vertex", { 0, 0, 0 } },
                { "fsMain", "fragment", { 0, 0, 0 } },
                { "tsMain", "task", { 1, 1, 1 } },
                { "msMain", "mesh", { 1, 1, 1 } },
                { "msLinesMain", "mesh", { 1, 1, 1 } },
                { "csMain", "compute", { 1, 1, 1 } },
                { "vsPointsMain", "vertex", { 0, 0, 0 } } } },
            { "SharedImport", { { "sharedMain", "compute", { 1, 1, 1 } } } },
            // Every overload of readSample and multisampleSize at every element width.
            { "AbiMultisample",
              { { "ms2DFloatMain", "compute", { 1, 1, 1 } },
                { "ms2DFloat2Main", "compute", { 1, 1, 1 } },
                { "ms2DFloat3Main", "compute", { 1, 1, 1 } },
                { "ms2DFloat4Main", "compute", { 1, 1, 1 } },
                { "ms2DUintMain", "compute", { 1, 1, 1 } },
                { "ms2DUint2Main", "compute", { 1, 1, 1 } },
                { "ms2DUint4Main", "compute", { 1, 1, 1 } },
                { "ms2DArrayFloatMain", "compute", { 1, 1, 1 } },
                { "ms2DArrayFloat2Main", "compute", { 1, 1, 1 } },
                { "ms2DArrayFloat3Main", "compute", { 1, 1, 1 } },
                { "ms2DArrayFloat4Main", "compute", { 1, 1, 1 } },
                { "ms2DArrayUintMain", "compute", { 1, 1, 1 } },
                { "ms2DArrayUint2Main", "compute", { 1, 1, 1 } },
                { "ms2DArrayUint4Main", "compute", { 1, 1, 1 } } } },
        };
    }

    // Checks the entry lists of every conformance shader's library in `format`; both formats carry the same ones.
    void checkEntryLists(const LibraryFormat& format)
    {
        for (const ExpectedLibrary& expected : expectedLibraries())
        {
            INFO(expected.shader);
            CHECK(readLibrary(format, expected.shader).entries == expected.entries);
        }

        const Entries textures = readLibrary(format, "AbiTextures").entries;
        CHECK(textures.size() == kTextureEntries);
        for (const LibraryEntry& entry : textures)
        {
            INFO(entry.name);
            CHECK(entry.stage == "compute");
            CHECK(entry.size == std::array<uint64_t, 3>{ 1, 1, 1 });
        }
    }

    struct NullEntry
    {
        std::string name;
        std::string stage;                 // The stage word, as `core::stageName` spells it.
        std::array<uint64_t, 3> size = {}; // A compute line's threadgroup size; zero for a line that states none.

        friend bool operator==(const NullEntry&, const NullEntry&) = default;
    };

    // Catch2 prints a failed comparison of Null entries through this.
    std::ostream& operator<<(std::ostream& stream, const NullEntry& entry)
    {
        return stream << std::format("{} {} {} {} {}", entry.name, entry.stage, entry.size[0], entry.size[1], entry.size[2]);
    }

    // Reads the LF-ended lines of a conformance shader's Null library, failing the case on a missing file, a missing final
    // line feed or a carriage return.
    std::vector<std::string> readNullLines(std::string_view shader)
    {
        const auto file = std::filesystem::path("Shaders") / (std::string(shader) + ".nulllib");
        INFO(file.string());
        REQUIRE(std::filesystem::exists(file));
        const std::vector<char> bytes = readFile(file);
        const std::string_view text(bytes.data(), bytes.size());
        REQUIRE(text.ends_with('\n'));
        REQUIRE(text.find('\r') == std::string_view::npos);
        std::vector<std::string> lines;
        for (std::size_t first = 0; first < text.size();)
        {
            const std::size_t end = text.find('\n', first);
            lines.emplace_back(text.substr(first, end - first));
            first = end + 1;
        }
        return lines;
    }

    std::vector<NullEntry> readNullEntries(std::string_view shader)
    {
        const std::vector<std::string> lines = readNullLines(shader);
        std::vector<NullEntry> entries;
        for (std::size_t i = 2; i < lines.size(); ++i)
        {
            if (lines[i].starts_with("drawid"))
            {
                // Only a vertexwrites line, a pointsize line, a float16 line, a waves line and colorreads lines may follow it.
                std::size_t next = i + 1;
                next += next < lines.size() && lines[next].starts_with("vertexwrites ") ? 1u : 0u;
                next += next < lines.size() && lines[next].starts_with("pointsize ") ? 1u : 0u;
                next += next < lines.size() && lines[next].starts_with("float16 ") ? 1u : 0u;
                next += next < lines.size() && lines[next].starts_with("waves ") ? 1u : 0u;
                std::map<std::string, std::string, std::less<>> entryStages;
                for (const NullEntry& entry : entries)
                {
                    entryStages.emplace(entry.name, entry.stage);
                }
                std::set<std::string, std::less<>> seen;
                while (next < lines.size() && isColorReadsLine(lines[next]))
                {
                    INFO(lines[next]);
                    std::string breach;
                    const std::optional<ColorRead> read = readColorRead(lines[next], entryStages, seen, breach);
                    INFO(breach);
                    REQUIRE(read.has_value());
                    ++next;
                }
                REQUIRE(next == lines.size());
                break;
            }
            const std::vector<std::string_view> tokens = splitSpaces(lines[i]);
            REQUIRE(tokens.size() >= 3);
            NullEntry entry{ std::string(tokens[1]), std::string(tokens[2]) };
            REQUIRE(tokens.size() == (entry.stage == "compute" ? 6 : 3));
            for (std::size_t axis = 0; axis + 3 < tokens.size(); ++axis)
            {
                entry.size[axis] = std::stoull(std::string(tokens[axis + 3]));
            }
            entries.push_back(entry);
        }
        return entries;
    }
} // namespace

TEST_CASE("every conformance shader packages a Metal shader library", "[abi]")
{
    if (!kMetalLibrariesBuilt)
    {
        SKIP("the build had no Metal toolchain");
    }
    for (const std::string_view name : kConformanceShaders)
    {
        INFO(name);
        const LibraryHeader header = readLibrary(kMetal, name);
        CHECK(header.abi == core::kShaderAbiVersion);
        CHECK_FALSE(header.entries.empty());
        CHECK(header.declaredBytes == header.payload.size());
        CHECK_FALSE(header.float16.has_value());
        const std::vector<std::string> expectedNoPosition = name == "AbiVertex" ? std::vector<std::string>{ "vertexMain" } : std::vector<std::string>{};
        CHECK(header.noPosition == expectedNoPosition);
        checkColorReads(name, header.colorReads);
        REQUIRE(header.payload.size() >= 4);
        CHECK(std::string_view(header.payload.data(), 4) == kMetal.payloadMagic);
    }
}

TEST_CASE("the Metal shader libraries carry each entry's stage and threadgroup size", "[abi]")
{
    if (!kMetalLibrariesBuilt)
    {
        SKIP("the build had no Metal toolchain");
    }
    checkEntryLists(kMetal);
}

TEST_CASE("every conformance shader packages a D3D12 shader library", "[abi]")
{
    if (!kD3D12LibrariesBuilt)
    {
        SKIP("the build had no DXC");
    }
    for (const std::string_view name : kConformanceShaders)
    {
        INFO(name);
        const LibraryHeader header = readLibrary(kD3D12, name);
        CHECK(header.abi == core::kShaderAbiVersion);
        CHECK_FALSE(header.entries.empty());
        CHECK(header.declaredBytes == header.payload.size());
        uint64_t sum = 0;
        std::size_t at = 0;
        for (const LibraryEntry& entry : header.entries)
        {
            INFO(entry.name);
            sum += entry.bytes;
            REQUIRE(at + 4 <= header.payload.size());
            CHECK(std::string_view(header.payload.data() + at, 4) == kD3D12.payloadMagic);
            at += entry.bytes;
        }
        CHECK(sum == header.payload.size());
    }
}

TEST_CASE("the D3D12 shader libraries carry each entry's stage, threadgroup size and DXIL", "[abi]")
{
    if (!kD3D12LibrariesBuilt)
    {
        SKIP("the build had no DXC");
    }
    checkEntryLists(kD3D12);
    // By its DXIL, so AbiFloat16's `halfBitsMain`, which only calls f16tof32, is not named, as it is in the other forms.
    const std::map<std::string_view, std::string> halves = { { "AbiFloat16", " halfMain halfMemoryMain" }, { "AbiFloat16Vertex", " halfVertexMain" } };
    for (const std::string_view name : kConformanceShaders)
    {
        INFO(name);
        const LibraryHeader header = readLibrary(kD3D12, name);
        const auto halved = halves.find(name);
        CHECK(header.float16 == (halved != halves.end() ? std::optional(halved->second) : std::nullopt));
        std::set<std::string, std::less<>> readers;
        for (const LibraryEntry& entry : header.entries)
        {
            INFO(entry.name);
            CHECK(entry.bytes > 0);
            if (entry.stage == "vertex" || entry.stage == "task" || entry.stage == "mesh")
            {
                readers.insert(entry.name);
            }
        }
        // The rule writes the drawid line, which names only vertex, task and mesh entries.
        REQUIRE(header.drawId.has_value());
        INFO("drawid" + *header.drawId);
        const std::string_view names = *header.drawId;
        if (!names.empty())
        {
            REQUIRE(names.starts_with(' '));
            for (const std::string_view reader : splitSpaces(names.substr(1)))
            {
                CHECK(readers.contains(reader));
            }
        }
        checkColorReads(name, header.colorReads);
    }
}

TEST_CASE("each entry's DXIL in a D3D12 library is the rule's .dxil for that entry", "[abi]")
{
    if (!kD3D12LibrariesBuilt)
    {
        SKIP("the build had no DXC");
    }
    for (const std::string_view name : kConformanceShaders)
    {
        INFO(name);
        const LibraryHeader header = readLibrary(kD3D12, name);
        std::size_t at = 0;
        for (const LibraryEntry& entry : header.entries)
        {
            INFO(entry.name);
            const std::string base(name);
            const auto single = std::filesystem::path("Shaders") / (base + ".dxil");
            const auto file = header.entries.size() == 1 ? single : std::filesystem::path("Shaders") / (base + "." + entry.name + ".dxil");
            REQUIRE(std::filesystem::exists(file));
            const std::vector<char> expected = readFile(file);
            REQUIRE(at + entry.bytes <= header.payload.size());
            CHECK(
                std::equal(
                    expected.begin(),
                    expected.end(),
                    header.payload.begin() + static_cast<std::ptrdiff_t>(at),
                    header.payload.begin() + static_cast<std::ptrdiff_t>(at + entry.bytes)
                )
            );
            at += entry.bytes;
        }
    }
}

TEST_CASE("every conformance shader packages a Null shader library", "[abi]")
{
    STATIC_REQUIRE(kNullLibrariesBuilt);
    for (const std::string_view name : kConformanceShaders)
    {
        INFO(name);
        std::vector<std::string> lines = readNullLines(name);
        REQUIRE(lines.size() >= 3);
        CHECK(lines[0] == "rojorhi.null.shaderlibrary");
        CHECK(lines[1] == std::format("abi {}", core::kShaderAbiVersion));
        // The rule writes colorreads lines last, one for each reading fragment entry.
        std::vector<std::string> colorReadLines;
        while (lines.size() > 2 && isColorReadsLine(lines.back()))
        {
            colorReadLines.push_back(std::move(lines.back()));
            lines.pop_back();
        }
        std::ranges::reverse(colorReadLines);
        // The rule writes the waves line before them, where a compute entry declares ballot or arithmetic wave operations.
        std::vector<std::string> waveEntries;
        if (lines.back().starts_with("waves "))
        {
            for (const std::string_view item : splitSpaces(std::string_view(lines.back()).substr(std::string_view("waves ").size())))
            {
                const std::size_t colon = item.rfind(':');
                REQUIRE(colon != std::string_view::npos);
                const std::string_view classes = item.substr(colon + 1);
                CHECK((classes == "ballot" || classes == "arithmetic" || classes == "ballot,arithmetic"));
                waveEntries.emplace_back(item.substr(0, colon));
            }
            lines.pop_back();
        }
        // The rule writes the float16 line before it, where an entry declares Float16.
        std::vector<std::string> halfEntries;
        if (lines.back().starts_with("float16 "))
        {
            for (const std::string_view entry : splitSpaces(std::string_view(lines.back()).substr(std::string_view("float16 ").size())))
            {
                halfEntries.emplace_back(entry);
            }
            lines.pop_back();
        }
        // The rule writes the vertexwrites line and then the pointsize line before it, each where it names a vertex entry,
        // and neither names any other.
        std::vector<std::string> vertexEntries;
        for (const std::string_view word : { "pointsize ", "vertexwrites " })
        {
            if (lines.back().starts_with(word))
            {
                for (const std::string_view entry : splitSpaces(std::string_view(lines.back()).substr(word.size())))
                {
                    vertexEntries.emplace_back(entry);
                }
                lines.pop_back();
            }
        }
        // The drawid line comes before them, naming only vertex, task and mesh entries.
        REQUIRE(lines.size() >= 4);
        INFO(lines.back());
        REQUIRE(splitSpaces(lines.back()).front() == "drawid");
        std::set<std::string, std::less<>> names;
        std::set<std::string, std::less<>> readers;
        std::set<std::string, std::less<>> computes;
        std::map<std::string, std::string, std::less<>> entryStages;
        for (std::size_t i = 2; i + 1 < lines.size(); ++i)
        {
            INFO(lines[i]);
            const std::vector<std::string_view> tokens = splitSpaces(lines[i]);
            REQUIRE(tokens.size() >= 3);
            REQUIRE(tokens.size() == (tokens[2] == "compute" ? 6 : 3));
            CHECK(std::ranges::none_of(tokens, [](std::string_view token) { return token == "0"; }));
            CHECK(tokens[0] == "entry");
            CHECK(validName(tokens[1]));
            CHECK(names.insert(std::string(tokens[1])).second);
            CHECK(knownStage(tokens[2]));
            entryStages.emplace(std::string(tokens[1]), std::string(tokens[2]));
            if (tokens[2] == "vertex" || tokens[2] == "task" || tokens[2] == "mesh")
            {
                readers.insert(std::string(tokens[1]));
            }
            if (tokens[2] == "compute")
            {
                computes.insert(std::string(tokens[1]));
            }
        }
        const std::vector<std::string_view> named = splitSpaces(lines.back());
        for (std::size_t i = 1; i < named.size(); ++i)
        {
            CHECK(readers.contains(named[i]));
        }
        for (const std::string& entry : waveEntries)
        {
            INFO(entry);
            CHECK(computes.contains(entry));
        }
        for (const std::string& entry : halfEntries)
        {
            INFO(entry);
            CHECK(names.contains(entry));
        }
        for (const std::string& entry : vertexEntries)
        {
            INFO(entry);
            CHECK(std::ranges::find(lines, std::format("entry {} vertex", entry)) != lines.end());
        }
        std::vector<ColorRead> colorReads;
        std::set<std::string, std::less<>> colorReadNames;
        for (const std::string& line : colorReadLines)
        {
            INFO(line);
            std::string breach;
            std::optional<ColorRead> read = readColorRead(line, entryStages, colorReadNames, breach);
            INFO(breach);
            REQUIRE(read.has_value());
            colorReads.push_back(std::move(*read));
        }
        checkColorReads(name, colorReads);
    }
}

TEST_CASE("the Null shader libraries list the entries the Metal and D3D12 libraries carry", "[abi]")
{
    for (const ExpectedLibrary& expected : expectedLibraries())
    {
        INFO(expected.shader);
        std::vector<NullEntry> entries;
        for (const LibraryEntry& entry : expected.entries)
        {
            // Only a compute line states a size.
            entries.push_back({ entry.name, entry.stage, entry.stage == "compute" ? entry.size : std::array<uint64_t, 3>{} });
        }
        CHECK(readNullEntries(expected.shader) == entries);
    }

    const std::vector<NullEntry> textures = readNullEntries("AbiTextures");
    CHECK(textures.size() == kTextureEntries);
    for (const NullEntry& entry : textures)
    {
        INFO(entry.name);
        CHECK(entry.stage == "compute");
        CHECK(entry.size == std::array<uint64_t, 3>{ 1, 1, 1 });
    }
}

TEST_CASE("the embedded Standard library is the configured backend's library", "[abi]")
{
#if defined(ROJORHI_TEST_BACKEND_METAL4)
    constexpr std::string_view magic = "rojorhi.metal4.shaderlibrary\n";
#elif defined(ROJORHI_TEST_BACKEND_D3D12)
    constexpr std::string_view magic = "rojorhi.d3d12.shaderlibrary\n";
#elif defined(ROJORHI_TEST_BACKEND_VULKAN) && defined(ROJORHI_VULKAN_SETS)
    constexpr std::string_view magic = "rojorhi.vulkan.sets.shaderlibrary\n";
#elif defined(ROJORHI_TEST_BACKEND_VULKAN)
    constexpr std::string_view magic = "rojorhi.vulkan.shaderlibrary\n";
#elif defined(ROJORHI_TEST_BACKEND_NULL)
    constexpr std::string_view magic = "rojorhi.null.shaderlibrary\n";
#else
#error "the test build defines no ROJORHI_TEST_BACKEND_*"
#endif
    const std::span<const std::byte> library = embedded::kStandardLibrary;
    REQUIRE(library.size() > magic.size());
    const std::string first(reinterpret_cast<const char*>(library.data()), magic.size());
    CHECK(first == magic);
}
