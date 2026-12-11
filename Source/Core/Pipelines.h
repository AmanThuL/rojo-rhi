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
    inline constexpr uint32_t kShaderAbiVersion = 3;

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
    };

    struct LibraryHeader
    {
        uint32_t abi = 0;
        std::vector<LibraryEntry> entries; // In file order.
    };

    // What one backend's form of the library sets: the rest of the grammar is the same for each.
    struct LibraryFormat
    {
        std::string_view magic;      // The first line, such as `rojorhi.d3d12.shaderlibrary`.
        std::string_view backend;    // Names the backend in every error, such as `D3D12`.
        std::string_view payload;    // The word of the line that ends the header, such as `dxil`.
        bool requiresDrawId = false; // A library of this form without a `drawid` line is malformed.
        // Why an entry's slice is not of the backend's form, or `std::nullopt`; called once for each entry, in order.
        std::optional<std::string> (*checkEntry)(const LibraryEntry& entry) = nullptr;
    };

    // Chapter 05 part 4's form: the magic, `abi <N>`, one `entry <name> <stage> <x> <y> <z> <bytes>` line per entry, the
    // `drawid` line, then `<payload> <total>` and each entry's bytes in entry order. Another backend's blob or a malformed
    // header is `DriverFailure` naming the line; another ABI stamp is `ShaderAbiMismatch`, reported before any entry line
    // or `drawid` line is read. The `drawid` line, required where the form says so, stands once between the last entry
    // line and the payload line and is read by `applyDrawIdLine`. The bytes after the payload line are never read as text;
    // each entry's slice goes to `format.checkEntry`, whose reason the error carries with the entry's line.
    Result<LibraryHeader> parseShaderLibrary(std::span<const std::byte> blob, const LibraryFormat& format);
} // namespace rojoRHI::core
