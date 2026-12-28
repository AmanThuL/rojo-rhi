//----------------------------------------------------------------------------------------------------------------------
/// @file Pipelines.h
/// @brief Declares the checks of the shader library and pipeline rules of chapter 06 and the reader of the packaged library form D3D12 and Vulkan share.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Records.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI::core {
    // Equals `ROJORHI_SHADER_ABI_VERSION` in `Shaders/RojoRHI/RojoRHI.slang` (chapter 05), which the shader build stamps into
    // every library; a change to one changes the other.
    inline constexpr uint32_t kShaderAbiVersion = 4;

    constexpr uint32_t stageBit(ShaderStage stage)
    {
        return 1u << static_cast<uint32_t>(stage);
    }

    // As a library blob spells it: vertex, fragment, task, mesh or compute.
    std::string_view stageName(ShaderStage stage);

    // The backend then parses the blob into the record's entries.
    ShaderLibraryRecord prepareShaderLibrary(std::span<const std::byte> blob, std::string_view label);

    // Chapter 05 part 4's `drawid` line, every backend's: `names` is what follows the word `drawid`, empty for the line
    // alone, else each name after one space.
    // Sets each entry's `readsDrawId`, true for a vertex, task or mesh entry the line names and false for every other
    // entry, or returns why the line is malformed and leaves the entries as they were: a name that repeats, is no entry
    // of the library, or is a fragment or compute entry. Where the line may stand, once, after the last entry line and
    // before the payload, is the backend's to check.
    std::optional<std::string> applyDrawIdLine(std::string_view names, std::span<ShaderEntryRecord> entries);

    // Chapter 05 part 4's `vertexwrites` line, read as `applyDrawIdLine` reads the other: sets `vertexWrites` for each
    // vertex entry `names` holds, or returns why the line is malformed: a name of any other stage too.
    std::optional<std::string> applyVertexWritesLine(std::string_view names, std::span<ShaderEntryRecord> entries);

    // Chapter 05 part 4's `pointsize` line, read as `applyVertexWritesLine` reads the other: sets `writesPointSize`.
    std::optional<std::string> applyPointSizeLine(std::string_view names, std::span<ShaderEntryRecord> entries);

    // Chapter 05 part 4's `float16` line: sets `usesFloat16` for each entry `names` holds, of any stage, or returns why
    // the line is malformed and leaves the entries as they were.
    std::optional<std::string> applyFloat16Line(std::string_view names, std::span<ShaderEntryRecord> entries);

    // Chapter 05 part 4's `waves` line: each item is `<name>:<classes>`, where `<classes>` is `ballot`, `arithmetic` or
    // `ballot,arithmetic`, naming a compute entry. Sets each entry's `waveClasses`, zero for every other entry, or
    // returns why the line is malformed and leaves the entries as they were.
    std::optional<std::string> applyWavesLine(std::string_view items, std::span<ShaderEntryRecord> entries);

    // Chapter 05 part 5's `colorreads` line: `<name> <mask>`, naming a fragment entry once across the library's lines,
    // with `<mask>` a canonical decimal number from 1 to 15. Sets that entry's `colorReads`, or returns why the line is
    // malformed and leaves the entries as they were.
    std::optional<std::string> applyColorReadsLine(std::string_view rest, std::span<ShaderEntryRecord> entries);

    PipelineRecord prepareGraphicsPipeline(DeviceCore& core, const GraphicsPipelineDesc& desc);

    PipelineRecord prepareComputePipeline(DeviceCore& core, const ComputePipelineDesc& desc);
} // namespace rojoRHI::core

namespace rojoRHI::core {
    struct LibraryEntry
    {
        std::string name;
        ShaderStage stage;
        std::array<uint32_t, 3> size = {}; // The threadgroup size; zero for vertex and fragment entries.
        std::span<const std::byte> code;   // A view into the parsed blob: the entry's DXIL container or SPIR-V module.
        bool readsDrawId = true;           // As `ShaderEntryRecord::readsDrawId`, from the `drawid` line.
        bool vertexWrites = false;         // As `ShaderEntryRecord::vertexWrites`, from the `vertexwrites` line.
        bool writesPointSize = false;      // As `ShaderEntryRecord::writesPointSize`, from the `pointsize` line.
        bool usesFloat16 = false;          // As `ShaderEntryRecord::usesFloat16`, from the `float16` line.
        uint32_t waveClasses = 0;          // As `ShaderEntryRecord::waveClasses`, from the `waves` line.
        uint32_t colorReads = 0;           // As `ShaderEntryRecord::colorReads`, from the `colorreads` lines.
    };

    struct LibraryHeader
    {
        uint32_t abi = 0;
        std::vector<LibraryEntry> entries; // In file order.
    };

    // What one backend's form of the library sets: the rest of the grammar is the same for each.
    struct LibraryFormat
    {
        std::string_view magic;         // The first line, such as `rojorhi.d3d12.shaderlibrary`.
        std::string_view backend;       // Names the backend in every error, such as `D3D12`.
        std::string_view payload;       // The word of the line that ends the header, such as `dxil`.
        bool requiresDrawId = false;    // A library of this form without a `drawid` line is malformed.
        bool takesVertexWrites = false; // The form may carry a `vertexwrites` line after its `drawid` line.
        // A library of this form, which takes the line, is malformed without it.
        bool requiresVertexWrites = false;
        // A library of this form carries a `pointsize` line after its `drawid` line and is malformed without it; another
        // form refuses the line.
        bool requiresPointSize = false;
        bool takesFloat16 = false; // The form may carry a `float16` line after its `drawid` line.
        bool takesWaves = false;   // The form may carry a `waves` line after its `drawid` line.
        // Why an entry's slice is not of the backend's form, or `std::nullopt`; called once for each entry, in order.
        std::optional<std::string> (*checkEntry)(const LibraryEntry& entry) = nullptr;
    };

    // Chapter 05 part 4's form: the magic, `abi <N>`, one `entry <name> <stage> <x> <y> <z> <bytes>` line per entry, the
    // `drawid` line, then `<payload> <total>` and each entry's bytes in entry order. Another backend's blob or a malformed
    // header is `DriverFailure` naming the line; another ABI stamp is `ShaderAbiMismatch`, reported before any entry line
    // or `drawid` line is read. The `drawid` line, required where the form says so, stands once between the last entry
    // line and the payload line and is read by `applyDrawIdLine`; where the form takes one, a `vertexwrites` line, read by
    // `applyVertexWritesLine`, may stand once between the two, and must where the form requires it; a form that requires
    // the `pointsize` line, read by `applyPointSizeLine`, has it once between the two as well; where the form takes one, a
    // `float16` line, read by `applyFloat16Line`, may stand once between the two, and a `waves` line, read by
    // `applyWavesLine`, may too. These four stand in any order. Any number of `colorreads` lines, read by
    // `applyColorReadsLine`, may follow every other header line before the payload line.
    // The bytes after the payload line are never read as text; each entry's slice goes to `format.checkEntry`, whose reason
    // the error carries with the entry's line.
    Result<LibraryHeader> parseShaderLibrary(std::span<const std::byte> blob, const LibraryFormat& format);
} // namespace rojoRHI::core
