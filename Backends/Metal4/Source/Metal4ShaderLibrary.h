//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4ShaderLibrary.h
/// @brief Declares the RojoRHI shader library container the Metal 4 backend reads and the payload it keeps per library.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Records.h"

#include <Metal/Metal.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI::metal4 {
    inline constexpr std::string_view kLibraryMagic = "rojorhi.metal4.shaderlibrary";

    struct LibraryEntry
    {
        std::string name;
        core::ShaderStage stage;
        std::array<uint32_t, 3> size = {}; // Zero for vertex and fragment.
    };

    struct LibraryHeader
    {
        uint32_t abi = 0;
        std::vector<LibraryEntry> entries;
        std::span<const std::byte> metallib; // A view into the parsed blob.
    };

    // Another ABI stamp is `ShaderAbiMismatch`, reported before any entry line is read; any other bad blob is
    // `DriverFailure`. No Metal object is touched, and the bytes after the `metallib` line are never read as text.
    Result<LibraryHeader> parseShaderLibrary(std::span<const std::byte> blob);

    struct LibraryPayload
    {
        MTL::Library* library = nullptr;            // +1.
        std::vector<std::array<uint32_t, 3>> sizes; // `sizes[i]` is the threadgroup size of `record.entries[i]`.
        std::vector<uint8_t> reserved;              // `reserved[i]` is the reserved buffers `record.entries[i]` uses.

        void release();
    };

    // The reserved buffers `buffer(0)` to `buffer(3)` (ADR 0018), one bit each; a vertex, task or mesh entry reads the
    // draw's record through the last (ADR 0028).
    inline constexpr NS::UInteger kReservedBuffers = 4;
    inline constexpr uint8_t kAllReserved = (1u << kReservedBuffers) - 1;
    inline constexpr uint8_t kDrawRecordBit = 1u << 3;

    // The reserved buffers an entry's function uses, from its reflection (chapter 05 part 4, chapter 07 part 2): bit `i` is
    // the `isUsed` of the buffer binding at index `i`, found by type and index, and clear where the reflection holds no
    // such binding. A library with no reflection gives null, and every bit is set.
    uint8_t reservedBuffers(MTL::FunctionReflection* reflection);

    void retireShaderLibrary(void* context, core::ShaderLibraryRecord& record);
} // namespace rojoRHI::metal4
