//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4ShaderLibrary.cpp
/// @brief Implements the parsing of the RojoRHI shader library container and the retirement of a library's payload.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Pipelines.h"

#include "Core/Pipelines.h"
#include "Metal4Device.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace rojoRHI::metal4 {
    namespace {
        std::unexpected<Error> malformed(size_t line, std::string_view why)
        {
            return std::unexpected(Error{ ErrorCategory::DriverFailure, std::format("malformed Metal 4 shader library: line {} {}", line, why) });
        }

        // Canonical: digits only, no leading zero except for 0 itself.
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

        bool validName(std::string_view name)
        {
            const auto letter = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
            const auto digit = [](char c) { return c >= '0' && c <= '9'; };
            return !name.empty() && letter(name.front()) && std::ranges::all_of(name, [&](char c) { return letter(c) || digit(c); });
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

        // Nothing past the line last asked for is looked at, so the metallib bytes are never read as text.
        struct LineReader
        {
            std::span<const std::byte> blob;
            size_t offset = 0;
            size_t line = 0; // 1-based.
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

        std::expected<LibraryEntry, std::string> readEntry(std::string_view line)
        {
            const std::vector<std::string_view> tokens = splitSpaces(line);
            if (tokens.size() != 6 || tokens[0] != "entry")
            {
                return std::unexpected(std::format("is not `entry <name> <stage> <x> <y> <z>` ({} tokens)", tokens.size()));
            }
            if (!validName(tokens[1]))
            {
                return std::unexpected(std::format("has the entry name \"{}\", not [A-Za-z_][A-Za-z0-9_]*", tokens[1]));
            }
            const std::optional<core::ShaderStage> stage = stageOf(tokens[2]);
            if (!stage)
            {
                return std::unexpected(std::format("has the unknown stage \"{}\"", tokens[2]));
            }
            LibraryEntry entry{ std::string(tokens[1]), *stage, {} };
            for (size_t axis = 0; axis < 3; ++axis)
            {
                const std::optional<uint64_t> value = canonicalNumber(tokens[3 + axis]);
                if (!value || *value > UINT32_MAX)
                {
                    return std::unexpected(std::format("has the size \"{}\", not a canonical number", tokens[3 + axis]));
                }
                entry.size[axis] = static_cast<uint32_t>(*value);
            }
            const bool grouped = *stage == core::ShaderStage::Compute || *stage == core::ShaderStage::Task || *stage == core::ShaderStage::Mesh;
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
            return entry;
        }

        // Chapter 05 part 6's `noposition <name>` line, naming a vertex entry that returns nothing at most once.
        std::optional<std::string> applyNoPosition(std::string_view rest, std::vector<LibraryEntry>& entries)
        {
            if (!rest.starts_with(' '))
            {
                return std::string("is not `noposition <name>`");
            }
            const std::string_view name = rest.substr(1);
            if (name.empty())
            {
                return std::string("has an empty name");
            }
            if (name.find(' ') != std::string_view::npos)
            {
                return std::string("is not `noposition <name>`");
            }
            const auto found = std::ranges::find_if(entries, [&](const LibraryEntry& e) { return e.name == name; });
            if (found == entries.end())
            {
                return std::format("names \"{}\", which is no entry of the library", name);
            }
            if (found->stage != core::ShaderStage::Vertex)
            {
                return std::format("names the {} entry \"{}\", which is no vertex entry", core::stageName(found->stage), name);
            }
            if (found->noPosition)
            {
                return std::format("names \"{}\" twice", name);
            }
            found->noPosition = true;
            return std::nullopt;
        }
    } // namespace

    Result<LibraryHeader> parseShaderLibrary(std::span<const std::byte> blob)
    {
        LineReader reader{ blob };
        const std::optional<std::string_view> magic = nextLine(reader);
        if (!magic || *magic != kLibraryMagic)
        {
            return std::unexpected(Error{ ErrorCategory::DriverFailure, "the shader library was not built for the Metal 4 backend" });
        }
        const std::optional<std::string_view> abiLine = nextLine(reader);
        const std::optional<uint64_t> abi = abiLine && abiLine->starts_with("abi ") ? canonicalNumber(abiLine->substr(4)) : std::nullopt;
        if (!abi)
        {
            return malformed(2, "is not `abi <version>`");
        }
        if (*abi != core::kShaderAbiVersion)
        {
            return std::unexpected(
                Error{ ErrorCategory::ShaderAbiMismatch,
                       std::format("the shader library has ABI version {}, this build needs {}", *abi, core::kShaderAbiVersion) }
            );
        }
        LibraryHeader header;
        header.abi = static_cast<uint32_t>(*abi);
        size_t noPositionLine = 0;
        size_t colorReadsLine = 0;
        for (;;)
        {
            const std::optional<std::string_view> line = nextLine(reader);
            if (!line)
            {
                return malformed(reader.line + 1, "is missing: the library has no `metallib <bytes>` line");
            }
            if (*line == "metallib" || line->starts_with("metallib "))
            {
                if (header.entries.empty())
                {
                    return malformed(reader.line, "is the `metallib` line, but no entry line precedes it");
                }
                const std::optional<uint64_t> bytes = line->size() > 9 ? canonicalNumber(line->substr(9)) : std::nullopt;
                if (!bytes)
                {
                    return malformed(reader.line, "is not `metallib <bytes>`");
                }
                const std::span<const std::byte> rest = std::span<const std::byte>(reader.blob).subspan(reader.offset);
                if (*bytes != rest.size())
                {
                    return malformed(reader.line, std::format("declares {} metallib bytes, but {} follow", *bytes, rest.size()));
                }
                header.metallib = rest;
                return header;
            }
            if (*line == "colorreads" || line->starts_with("colorreads "))
            {
                if (header.entries.empty())
                {
                    return malformed(reader.line, "is a `colorreads` line before any `entry` line");
                }
                std::vector<core::ShaderEntryRecord> records;
                records.reserve(header.entries.size());
                for (const LibraryEntry& e : header.entries)
                {
                    records.push_back({ .name = e.name, .stage = e.stage, .colorReads = e.colorReads });
                }
                if (const std::optional<std::string> why = core::applyColorReadsLine(line->substr(10), records))
                {
                    return malformed(reader.line, std::format("the `colorreads` line {}", *why));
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
                    reader.line,
                    std::format(
                        "follows the `colorreads` line of line {}, where only another `colorreads` line or the `metallib` line may stand", colorReadsLine
                    )
                );
            }
            if (*line == "noposition" || line->starts_with("noposition "))
            {
                if (header.entries.empty())
                {
                    return malformed(reader.line, "is a `noposition` line before any `entry` line");
                }
                if (const std::optional<std::string> why = applyNoPosition(line->substr(10), header.entries))
                {
                    return malformed(reader.line, std::format("the `noposition` line {}", *why));
                }
                if (noPositionLine == 0)
                {
                    noPositionLine = reader.line;
                }
                continue;
            }
            if (noPositionLine != 0)
            {
                return malformed(
                    reader.line,
                    std::format(
                        "follows the `noposition` line of line {}, where only another `noposition` line, a `colorreads` line or the `metallib` line may stand",
                        noPositionLine
                    )
                );
            }
            std::expected<LibraryEntry, std::string> entry = readEntry(*line);
            if (!entry)
            {
                return malformed(reader.line, entry.error());
            }
            if (std::ranges::any_of(header.entries, [&](const LibraryEntry& e) { return e.name == entry->name; }))
            {
                return malformed(reader.line, std::format("repeats the entry name \"{}\"", entry->name));
            }
            header.entries.push_back(std::move(*entry));
        }
    }

    uint8_t reservedBuffers(MTL::FunctionReflection* reflection)
    {
        if (reflection == nullptr)
        {
            return kAllReserved;
        }
        // Found by type and index, never by name: the name is the compiler's.
        uint8_t used = 0;
        const NS::Array* bindings = reflection->bindings();
        for (NS::UInteger i = 0; bindings != nullptr && i < bindings->count(); ++i)
        {
            const auto* binding = bindings->object<MTL::Binding>(i);
            if (binding->type() == MTL::BindingTypeBuffer && binding->index() < kReservedBuffers && binding->isUsed())
            {
                used |= static_cast<uint8_t>(1u << binding->index());
            }
        }
        return used;
    }

    void LibraryPayload::release()
    {
        if (library != nullptr)
        {
            library->release();
            library = nullptr;
        }
    }

    void retireShaderLibrary([[maybe_unused]] void* context, core::ShaderLibraryRecord& record)
    {
        const AutoreleasePool pool;
        auto* payload = static_cast<LibraryPayload*>(record.native);
        if (payload != nullptr)
        {
            payload->release();
            delete payload;
            record.native = nullptr;
        }
    }
} // namespace rojoRHI::metal4
