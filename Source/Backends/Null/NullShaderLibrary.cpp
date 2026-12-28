//----------------------------------------------------------------------------------------------------------------------
/// @file NullShaderLibrary.cpp
/// @brief Implements the parsing and serialization of the Null backend's blob formats.
//----------------------------------------------------------------------------------------------------------------------

#include "NullDevice.h"

#include "Core/Pipelines.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <optional>
#include <string>
#include <utility>

namespace rojoRHI {
    namespace {
        std::vector<std::string_view> splitLines(std::string_view text)
        {
            std::vector<std::string_view> lines;
            while (!text.empty())
            {
                const size_t end = text.find('\n');
                lines.push_back(text.substr(0, end));
                text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
            }
            return lines;
        }

        std::string_view textOf(std::span<const std::byte> blob)
        {
            return { reinterpret_cast<const char*>(blob.data()), blob.size() };
        }

        std::optional<uint64_t> numberAfter(std::string_view text, std::string_view prefix)
        {
            if (!text.starts_with(prefix))
            {
                return std::nullopt;
            }
            const std::string_view digits = text.substr(prefix.size());
            uint64_t value = 0;
            const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
            if (error != std::errc{} || end != digits.data() + digits.size())
            {
                return std::nullopt;
            }
            return value;
        }

        std::optional<core::ShaderStage> stageOf(std::string_view word)
        {
            for (core::ShaderStage stage :
                 { core::ShaderStage::Vertex, core::ShaderStage::Fragment, core::ShaderStage::Task, core::ShaderStage::Mesh, core::ShaderStage::Compute })
            {
                if (core::stageName(stage) == word)
                {
                    return stage;
                }
            }
            return std::nullopt;
        }

        // `<x> <y> <z>`, three canonical numbers of at least 1: a leading zero, which every zero has, is refused.
        std::optional<std::array<uint32_t, 3>> groupSizeOf(std::string_view text)
        {
            std::array<uint32_t, 3> size = {};
            const char* next = text.data();
            const char* const end = text.data() + text.size();
            for (size_t axis = 0; axis < size.size(); ++axis)
            {
                if (axis != 0)
                {
                    if (next == end || *next != ' ')
                    {
                        return std::nullopt;
                    }
                    ++next;
                }
                if (next == end || *next == '0')
                {
                    return std::nullopt;
                }
                const auto [last, error] = std::from_chars(next, end, size[axis]);
                if (error != std::errc{})
                {
                    return std::nullopt;
                }
                next = last;
            }
            return next == end ? std::optional(size) : std::nullopt;
        }

        std::unexpected<Error> malformed(std::string_view why)
        {
            return std::unexpected(Error{ ErrorCategory::DriverFailure, std::format("malformed Null shader library: {}", why) });
        }
    } // namespace

    Result<std::vector<core::ShaderEntryRecord>> parseNullShaderLibrary(std::span<const std::byte> blob)
    {
        const std::string_view text = textOf(blob);
        const std::vector<std::string_view> lines = splitLines(text);
        if (lines.empty() || lines[0] != kNullLibraryMagic)
        {
            return std::unexpected(Error{ ErrorCategory::DriverFailure, "the shader library was not built for the Null backend" });
        }
        const std::optional<uint64_t> abi = lines.size() > 1 ? numberAfter(lines[1], "abi ") : std::nullopt;
        if (!abi)
        {
            return malformed("the second line is not `abi <version>`");
        }
        if (*abi != core::kShaderAbiVersion)
        {
            return std::unexpected(
                Error{ ErrorCategory::ShaderAbiMismatch,
                       std::format("the shader library has ABI version {}, this build needs {}", *abi, core::kShaderAbiVersion) }
            );
        }
        std::vector<core::ShaderEntryRecord> entries;
        bool drawIdLine = false;
        bool colorReadsLine = false;
        // The lines that record a fact of the entries they name, each at most once, after the `drawid` line.
        struct FactLine
        {
            std::string_view word;
            std::optional<std::string> (*apply)(std::string_view names, std::span<core::ShaderEntryRecord> entries);
            bool seen = false;
        };
        FactLine facts[] = {
            { "vertexwrites", core::applyVertexWritesLine },
            { "pointsize", core::applyPointSizeLine },
            { "float16", core::applyFloat16Line },
            { "waves", core::applyWavesLine },
        };
        for (size_t i = 2; i < lines.size(); ++i)
        {
            const std::string_view line = lines[i];
            if (line == "colorreads" || line.starts_with("colorreads "))
            {
                if (entries.empty())
                {
                    return malformed(std::format("line {} is a `colorreads` line before any entry line", i + 1));
                }
                // Cut short, the mask could lose a digit and still parse, so its line feed is required.
                if (i + 1 == lines.size() && !text.ends_with('\n'))
                {
                    return malformed(std::format("line {}, the `colorreads` line, ends without a line feed", i + 1));
                }
                if (const std::optional<std::string> why = core::applyColorReadsLine(line.substr(10), entries))
                {
                    return malformed(std::format("line {}, the `colorreads` line, {}", i + 1, *why));
                }
                colorReadsLine = true;
                continue;
            }
            if (colorReadsLine)
            {
                return malformed(std::format("line {} follows the `colorreads` line, which comes at the end of the file", i + 1));
            }
            if (line == "drawid" || line.starts_with("drawid "))
            {
                if (drawIdLine)
                {
                    return malformed(std::format("line {} is a second `drawid` line", i + 1));
                }
                if (entries.empty())
                {
                    return malformed(std::format("line {} is a `drawid` line before any entry line", i + 1));
                }
                // Cut short, the line would name fewer entries and still parse, so its line feed is required.
                if (i + 1 == lines.size() && !text.ends_with('\n'))
                {
                    return malformed(std::format("line {}, the `drawid` line, ends without a line feed", i + 1));
                }
                if (const std::optional<std::string> why = core::applyDrawIdLine(line.substr(6), entries))
                {
                    return malformed(std::format("line {}, the `drawid` line, {}", i + 1, *why));
                }
                drawIdLine = true;
                continue;
            }
            const auto fact = std::ranges::find_if(facts, [&](const FactLine& f) { return f.word == line.substr(0, line.find(' ')); });
            if (fact != std::end(facts))
            {
                if (fact->seen)
                {
                    return malformed(std::format("line {} is a second `{}` line", i + 1, fact->word));
                }
                if (!drawIdLine)
                {
                    return malformed(std::format("line {} is a `{}` line before the `drawid` line", i + 1, fact->word));
                }
                if (i + 1 == lines.size() && !text.ends_with('\n'))
                {
                    return malformed(std::format("line {}, the `{}` line, ends without a line feed", i + 1, fact->word));
                }
                if (const std::optional<std::string> why = fact->apply(line.substr(fact->word.size()), entries))
                {
                    return malformed(std::format("line {}, the `{}` line, {}", i + 1, fact->word, *why));
                }
                fact->seen = true;
                continue;
            }
            if (drawIdLine)
            {
                return malformed(std::format("line {} follows the `drawid` line, which comes after the last entry line", i + 1));
            }
            // A compute entry's line must go on past its stage with its threadgroup size `<x> <y> <z>`. No stage is a
            // number, so the last word says whether a line states a size, whatever the name holds.
            constexpr std::string_view kCompute = " compute";
            const size_t compute = stageOf(line.substr(line.rfind(' ') + 1)) ? std::string_view::npos : line.rfind(" compute ");
            const std::string_view declaration = compute == std::string_view::npos ? line : line.substr(0, compute + kCompute.size());
            const size_t space = declaration.rfind(' ');
            const std::optional<core::ShaderStage> stage = space == std::string_view::npos ? std::nullopt : stageOf(declaration.substr(space + 1));
            if (!declaration.starts_with("entry ") || !stage || space <= 6)
            {
                return malformed(std::format("line {} is not `entry <name> <stage>`", i + 1));
            }
            const std::string_view name = declaration.substr(6, space - 6);
            if (*stage == core::ShaderStage::Compute && declaration.size() == line.size())
            {
                return malformed(std::format("line {} declares the compute entry \"{}\" without a threadgroup size", i + 1, name));
            }
            std::array<uint32_t, 3> groupSize = {};
            if (declaration.size() != line.size())
            {
                const std::optional<std::array<uint32_t, 3>> size = groupSizeOf(line.substr(declaration.size() + 1));
                if (!size)
                {
                    return malformed(
                        std::format("line {} states a threadgroup size for the compute entry \"{}\" that is not three numbers, each at least 1", i + 1, name)
                    );
                }
                groupSize = *size;
            }
            if (std::ranges::any_of(entries, [&](const core::ShaderEntryRecord& e) { return e.name == name; }))
            {
                return malformed(std::format("line {} repeats the entry name \"{}\"", i + 1, name));
            }
            entries.push_back({ .name = std::string(name), .stage = *stage, .groupSize = groupSize });
        }
        return entries;
    }

    std::vector<std::byte> serializeNullPipelineCache(uint64_t pipelines)
    {
        const std::string text = std::format("{}\nversion {}\npipelines {}\n", kNullCacheMagic, kNullCacheVersion, pipelines);
        const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
        return { bytes, bytes + text.size() };
    }

    std::optional<uint64_t> parseNullPipelineCache(std::span<const std::byte> blob)
    {
        const std::vector<std::string_view> lines = splitLines(textOf(blob));
        if (lines.size() != 3 || lines[0] != kNullCacheMagic || numberAfter(lines[1], "version ") != kNullCacheVersion)
        {
            return std::nullopt;
        }
        return numberAfter(lines[2], "pipelines ");
    }
} // namespace rojoRHI
