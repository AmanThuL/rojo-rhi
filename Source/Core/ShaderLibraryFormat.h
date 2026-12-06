//----------------------------------------------------------------------------------------------------------------------
/// @file ShaderLibraryFormat.h
/// @brief Declares the reader of the packaged shader library form that D3D12 and Vulkan share (chapter 05 part 4).
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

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
