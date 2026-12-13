//----------------------------------------------------------------------------------------------------------------------
/// @file TileContent.h
/// @brief Declares the procedural texels of one tile of the virtual texture.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

// Writes the RGBA8 texels of a `width` x `height` box of mip `level`, whose first texel is (`originX`, `originY`) of
// that level, into `out`, `rowPitch` bytes per row. `tileX` and `tileY` are the box's tile coordinates, printed on it
// with the level, so a screenshot shows which tile of which level every region of the ground came from.
void generateTile(
    uint32_t level,
    uint32_t originX,
    uint32_t originY,
    uint32_t width,
    uint32_t height,
    uint32_t tileX,
    uint32_t tileY,
    uint32_t rowPitch,
    std::span<std::byte> out
);
