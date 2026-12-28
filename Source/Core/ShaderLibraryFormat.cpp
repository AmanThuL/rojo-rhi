//----------------------------------------------------------------------------------------------------------------------
/// @file ShaderLibraryFormat.cpp
/// @brief Implements the reader of the packaged shader library form that D3D12 and Vulkan share (chapter 05 part 4).
//----------------------------------------------------------------------------------------------------------------------

#include "Core/Pipelines.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace rojoRHI::core {
    namespace {
        std::unexpected<Error> malformed(const LibraryFormat& format, size_t line, std::string_view why)
        {
            return std::unexpected(Error{ ErrorCategory::DriverFailure, std::format("malformed {} shader library: line {}: {}", format.backend, line, why) });
        }

        // The word alone, or the word and a space.
        bool isKeywordLine(std::string_view line, std::string_view word)
        {
            return line.starts_with(word) && (line.size() == word.size() || line[word.size()] == ' ');
        }

        // Digits only, no leading zero except for 0 itself.
        std::optional<uint64_t> canonicalNumber(std::string_view text)
        {
            if (text.empty() || (text.size() > 1 && text.front() == '0'))
            {
                return std::nullopt;
            }
            uint64_t value = 0;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (error != std::errc{} || end != text.data() + text.size())
            {
                return std::nullopt;
            }
            return value;
        }

        // `[A-Za-z_][A-Za-z0-9_]*`.
        bool validName(std::string_view name)
        {
            const auto letter = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
            const auto digit = [](char c) { return c >= '0' && c <= '9'; };
            return !name.empty() && letter(name.front()) && std::ranges::all_of(name, [&](char c) { return letter(c) || digit(c); });
        }

        std::optional<ShaderStage> stageOf(std::string_view word)
        {
            for (ShaderStage stage : { ShaderStage::Vertex, ShaderStage::Fragment, ShaderStage::Task, ShaderStage::Mesh, ShaderStage::Compute })
            {
                if (stageName(stage) == word)
                {
                    return stage;
                }
            }
            return std::nullopt;
        }

        // Empty tokens are kept.
        std::vector<std::string_view> splitSpaces(std::string_view line)
        {
            std::vector<std::string_view> tokens;
            for (size_t first = 0;;)
            {
                const size_t space = line.find(' ', first);
                tokens.push_back(line.substr(first, space == std::string_view::npos ? std::string_view::npos : space - first));
                if (space == std::string_view::npos)
                {
                    return tokens;
                }
                first = space + 1;
            }
        }

        // Nothing past the line last asked for is looked at.
        struct LineReader
        {
            std::span<const std::byte> blob;
            size_t offset = 0;
            size_t line = 0; // 1-based, of the line returned last.
        };

        std::optional<std::string_view> nextLine(LineReader& reader)
        {
            if (reader.offset >= reader.blob.size())
            {
                return std::nullopt;
            }
            const auto* begin = reinterpret_cast<const char*>(reader.blob.data()) + reader.offset;
            const size_t left = reader.blob.size() - reader.offset;
            const void* newline = std::memchr(begin, '\n', left);
            const size_t length = newline == nullptr ? left : static_cast<size_t>(static_cast<const char*>(newline) - begin);
            reader.offset += std::min(left, length + 1);
            ++reader.line;
            return std::string_view(begin, length);
        }

        struct EntryLine
        {
            LibraryEntry entry; // Without its code slice.
            uint64_t bytes = 0;
        };

        // `entry <name> <stage> <x> <y> <z> <bytes>`; returns why a line breaches it.
        std::expected<EntryLine, std::string> readEntry(std::string_view line)
        {
            const std::vector<std::string_view> tokens = splitSpaces(line);
            if (tokens.size() != 7 || tokens[0] != "entry")
            {
                return std::unexpected(std::format("is not `entry <name> <stage> <x> <y> <z> <bytes>` ({} tokens)", tokens.size()));
            }
            if (!validName(tokens[1]))
            {
                return std::unexpected(std::format("has the entry name \"{}\", not [A-Za-z_][A-Za-z0-9_]*", tokens[1]));
            }
            const std::optional<ShaderStage> stage = stageOf(tokens[2]);
            if (!stage)
            {
                return std::unexpected(std::format("has the unknown stage \"{}\"", tokens[2]));
            }
            EntryLine result{ LibraryEntry{ std::string(tokens[1]), *stage, {}, {} }, 0 };
            LibraryEntry& entry = result.entry;
            for (size_t axis = 0; axis < 3; ++axis)
            {
                const std::optional<uint64_t> value = canonicalNumber(tokens[3 + axis]);
                if (!value || *value > UINT32_MAX)
                {
                    return std::unexpected(std::format("has the size \"{}\", not a canonical number", tokens[3 + axis]));
                }
                entry.size[axis] = static_cast<uint32_t>(*value);
            }
            const bool grouped = *stage == ShaderStage::Compute || *stage == ShaderStage::Task || *stage == ShaderStage::Mesh;
            const bool valid = grouped ? std::ranges::all_of(entry.size, [](uint32_t v) { return v >= 1; })
                                       : std::ranges::all_of(entry.size, [](uint32_t v) { return v == 0; });
            if (!valid)
            {
                return std::unexpected(
                    std::format(
                        "gives \"{}\" the size {} {} {}, which {} stage needs {}",
                        entry.name,
                        entry.size[0],
                        entry.size[1],
                        entry.size[2],
                        tokens[2],
                        grouped ? "at least 1 on every axis" : "to be 0 0 0"
                    )
                );
            }
            const std::optional<uint64_t> bytes = canonicalNumber(tokens[6]);
            if (!bytes)
            {
                return std::unexpected(std::format("has the byte count \"{}\", not a canonical number", tokens[6]));
            }
            result.bytes = *bytes;
            return result;
        }
    } // namespace

    Result<LibraryHeader> parseShaderLibrary(std::span<const std::byte> blob, const LibraryFormat& format)
    {
        LineReader reader{ blob };
        const std::optional<std::string_view> magic = nextLine(reader);
        if (!magic || *magic != format.magic)
        {
            return std::unexpected(Error{ ErrorCategory::DriverFailure, std::format("the shader library was not built for the {} backend", format.backend) });
        }
        const std::optional<std::string_view> abiLine = nextLine(reader);
        const std::optional<uint64_t> abi = abiLine && abiLine->starts_with("abi ") ? canonicalNumber(abiLine->substr(4)) : std::nullopt;
        if (!abi)
        {
            return malformed(format, 2, "is not `abi <version>`");
        }
        if (*abi != kShaderAbiVersion)
        {
            return std::unexpected(
                Error{ ErrorCategory::ShaderAbiMismatch, std::format("the shader library has ABI version {}, this build needs {}", *abi, kShaderAbiVersion) }
            );
        }
        LibraryHeader header;
        header.abi = static_cast<uint32_t>(*abi);
        std::vector<uint64_t> bytes;
        std::vector<size_t> lines;
        size_t drawIdLine = 0;
        size_t colorReadsLine = 0;
        // The lines that record a fact of the entries they name, each at most once, after the `drawid` line.
        struct FactLine
        {
            std::string_view word;
            bool taken;
            std::optional<std::string> (*apply)(std::string_view names, std::span<ShaderEntryRecord> entries);
            void (*copy)(LibraryEntry& entry, const ShaderEntryRecord& record);
            size_t line = 0;
        };
        FactLine facts[] = {
            { "vertexwrites",
              format.takesVertexWrites,
              applyVertexWritesLine,
              [](LibraryEntry& e, const ShaderEntryRecord& r) { e.vertexWrites = r.vertexWrites; } },
            { "pointsize",
              format.requiresPointSize,
              applyPointSizeLine,
              [](LibraryEntry& e, const ShaderEntryRecord& r) { e.writesPointSize = r.writesPointSize; } },
            { "float16", format.takesFloat16, applyFloat16Line, [](LibraryEntry& e, const ShaderEntryRecord& r) { e.usesFloat16 = r.usesFloat16; } },
            { "waves", format.takesWaves, applyWavesLine, [](LibraryEntry& e, const ShaderEntryRecord& r) { e.waveClasses = r.waveClasses; } },
        };
        const FactLine& vertexWrites = facts[0];
        const FactLine& pointSize = facts[1];
        for (;;)
        {
            const std::optional<std::string_view> line = nextLine(reader);
            if (!line)
            {
                return malformed(format, reader.line + 1, std::format("is missing: the library has no `{} <bytes>` line", format.payload));
            }
            if (isKeywordLine(*line, format.payload))
            {
                if (header.entries.empty())
                {
                    return malformed(format, reader.line, std::format("is the `{}` line, but no entry line precedes it", format.payload));
                }
                if (format.requiresDrawId && drawIdLine == 0)
                {
                    return malformed(
                        format,
                        reader.line,
                        std::format("is the `{}` line, but no `drawid` line precedes it, which a {} library requires", format.payload, format.backend)
                    );
                }
                if (format.requiresVertexWrites && vertexWrites.line == 0)
                {
                    return malformed(
                        format,
                        reader.line,
                        std::format(
                            "is the `{}` line, but no `vertexwrites` line precedes it, which a library whose first line is `{}` requires",
                            format.payload,
                            format.magic
                        )
                    );
                }
                if (format.requiresPointSize && pointSize.line == 0)
                {
                    return malformed(
                        format,
                        reader.line,
                        std::format(
                            "is the `{}` line, but no `pointsize` line precedes it, which a library whose first line is `{}` requires",
                            format.payload,
                            format.magic
                        )
                    );
                }
                const size_t word = format.payload.size() + 1;
                const std::optional<uint64_t> total = line->size() > word ? canonicalNumber(line->substr(word)) : std::nullopt;
                if (!total)
                {
                    return malformed(format, reader.line, std::format("is not `{} <bytes>`", format.payload));
                }
                uint64_t sum = 0;
                bool overflow = false;
                for (uint64_t entryBytes : bytes)
                {
                    overflow = overflow || entryBytes > UINT64_MAX - sum;
                    sum += entryBytes;
                }
                if (overflow || sum != *total)
                {
                    return malformed(format, reader.line, std::format("declares {} {} bytes, but the entry lines add up to {}", *total, format.payload, sum));
                }
                const std::span<const std::byte> rest = blob.subspan(reader.offset);
                if (*total != rest.size())
                {
                    return malformed(format, reader.line, std::format("declares {} {} bytes, but {} follow", *total, format.payload, rest.size()));
                }
                size_t offset = 0;
                for (size_t i = 0; i < header.entries.size(); ++i)
                {
                    header.entries[i].code = rest.subspan(offset, static_cast<size_t>(bytes[i]));
                    if (format.checkEntry != nullptr)
                    {
                        if (const std::optional<std::string> why = format.checkEntry(header.entries[i]))
                        {
                            return malformed(format, lines[i], *why);
                        }
                    }
                    offset += static_cast<size_t>(bytes[i]);
                }
                return header;
            }
            if (isKeywordLine(*line, "colorreads"))
            {
                if (header.entries.empty())
                {
                    return malformed(format, reader.line, "is a `colorreads` line before any `entry` line");
                }
                std::vector<ShaderEntryRecord> records;
                records.reserve(header.entries.size());
                for (const LibraryEntry& e : header.entries)
                {
                    records.push_back({ .name = e.name, .stage = e.stage, .colorReads = e.colorReads });
                }
                if (const std::optional<std::string> why = applyColorReadsLine(line->substr(10), records))
                {
                    return malformed(format, reader.line, std::format("the `colorreads` line {}", *why));
                }
                for (size_t i = 0; i < records.size(); ++i)
                {
                    header.entries[i].colorReads = records[i].colorReads;
                }
                if (colorReadsLine == 0)
                {
                    colorReadsLine = reader.line;
                }
                continue;
            }
            if (colorReadsLine != 0)
            {
                return malformed(
                    format,
                    reader.line,
                    std::format(
                        "follows the `colorreads` line of line {}, where only another `colorreads` line or the `{}` line may stand",
                        colorReadsLine,
                        format.payload
                    )
                );
            }
            if (*line == "drawid" || line->starts_with("drawid "))
            {
                if (drawIdLine != 0)
                {
                    return malformed(format, reader.line, std::format("is a second `drawid` line, after line {}", drawIdLine));
                }
                if (header.entries.empty())
                {
                    return malformed(format, reader.line, "is a `drawid` line before any `entry` line");
                }
                std::vector<ShaderEntryRecord> records;
                records.reserve(header.entries.size());
                for (const LibraryEntry& e : header.entries)
                {
                    records.push_back({ e.name, e.stage });
                }
                if (const std::optional<std::string> why = applyDrawIdLine(line->substr(6), records))
                {
                    return malformed(format, reader.line, std::format("the `drawid` line {}", *why));
                }
                for (size_t i = 0; i < records.size(); ++i)
                {
                    header.entries[i].readsDrawId = records[i].readsDrawId;
                }
                drawIdLine = reader.line;
                continue;
            }
            const auto fact = std::ranges::find_if(facts, [&](const FactLine& f) { return f.taken && isKeywordLine(*line, f.word); });
            if (fact != std::end(facts))
            {
                if (drawIdLine == 0)
                {
                    return malformed(format, reader.line, std::format("is a `{}` line, but no `drawid` line precedes it", fact->word));
                }
                if (fact->line != 0)
                {
                    return malformed(format, reader.line, std::format("is a second `{}` line, after line {}", fact->word, fact->line));
                }
                std::vector<ShaderEntryRecord> records;
                records.reserve(header.entries.size());
                for (const LibraryEntry& e : header.entries)
                {
                    records.push_back({ e.name, e.stage });
                }
                if (const std::optional<std::string> why = fact->apply(line->substr(fact->word.size()), records))
                {
                    return malformed(format, reader.line, std::format("the `{}` line {}", fact->word, *why));
                }
                // Each line sets its own fact and leaves the others'.
                for (size_t i = 0; i < records.size(); ++i)
                {
                    fact->copy(header.entries[i], records[i]);
                }
                fact->line = reader.line;
                continue;
            }
            if (drawIdLine != 0)
            {
                return malformed(
                    format, reader.line, std::format("follows the `drawid` line of line {}, where only the `{}` line may stand", drawIdLine, format.payload)
                );
            }
            std::expected<EntryLine, std::string> entry = readEntry(*line);
            if (!entry)
            {
                return malformed(format, reader.line, entry.error());
            }
            if (std::ranges::any_of(header.entries, [&](const LibraryEntry& e) { return e.name == entry->entry.name; }))
            {
                return malformed(format, reader.line, std::format("repeats the entry name \"{}\"", entry->entry.name));
            }
            bytes.push_back(entry->bytes);
            lines.push_back(reader.line);
            header.entries.push_back(std::move(entry->entry));
        }
    }
} // namespace rojoRHI::core
