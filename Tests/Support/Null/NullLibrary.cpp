//----------------------------------------------------------------------------------------------------------------------
/// @file NullLibrary.cpp
/// @brief Implements the helper that builds Null shader library blobs for the tests.
//----------------------------------------------------------------------------------------------------------------------

#include "Support/Null/NullLibrary.h"

#include <format>

namespace rojoRHI::test {
    std::vector<std::byte> nullLibrary(const std::vector<LibraryEntry>& entries, uint32_t abi, std::string_view magic)
    {
        std::string text = std::format("{}\nabi {}\n", magic, abi);
        for (const LibraryEntry& entry : entries)
        {
            text += std::format("entry {} {}", entry.name, entry.stage);
            if (entry.stage == "compute")
            {
                text += std::format(" {} {} {}", entry.size[0], entry.size[1], entry.size[2]);
            }
            text += '\n';
        }
        const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
        return { bytes, bytes + text.size() };
    }
} // namespace rojoRHI::test
