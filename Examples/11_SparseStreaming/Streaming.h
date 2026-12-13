//----------------------------------------------------------------------------------------------------------------------
/// @file Streaming.h
/// @brief Declares the tile cache: which tiles of the virtual texture are resident, and what each frame maps and uploads.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// One level of the residency and feedback tables, as the shader reads it: the level's first entry and its tile counts.
struct LevelInfo
{
    uint32_t base;
    uint32_t tilesX;
    uint32_t tilesY;
    uint32_t pad;
};
static_assert(sizeof(LevelInfo) == 16);

// Bookkeeping for a virtual texture whose tiles above the resident floor share a fixed pool of heap tiles. It touches no GPU
// object: it decides, and the frame loop records. A table holds one entry per tile of every level above the resident floor, in
// level order and row-major inside a level, the order the shader indexes `LevelInfo` by.
class TileCache
{
  public:
    struct Tile
    {
        uint32_t level = 0;
        uint32_t x = 0;
        uint32_t y = 0;
        uint32_t index = 0; // Into a table.
        uint32_t slot = 0;  // Of the pool.
        uint32_t width = 0; // Texels, less than the tile shape at a level's right or bottom edge.
        uint32_t height = 0;
    };

    // What one frame does to the mapping. `maps` and `uploads` leave the texels of every tile of a level that gained a tile
    // to the frame, because that level is discarded first (see `discardedLevels`).
    struct Plan
    {
        std::vector<Tile> unmaps;     // Evicted: least recently requested, and not requested in the feedback just read.
        std::vector<Tile> maps;       // Newly mapped, coarse levels first.
        std::vector<Tile> uploads;    // Every tile to upload, grouped by level: the new ones and each re-upload.
        uint32_t discardedLevels = 0; // Bit i: level i gained a tile, so the frame discards it and uploads all its tiles again.
        uint32_t requested = 0;       // Tiles the feedback asked for, resident or not.
        uint32_t wanted = 0;          // Of those, the ones that were not resident.
        uint32_t deferred = 0;        // Of those, the ones not mapped this frame.
    };

    // Levels from `floorLevel` down are not streamed: the caller keeps them resident, so the cache tables stop above it.
    TileCache(rojoRHI::TileShape shape, uint32_t textureSize, uint32_t floorLevel, uint32_t poolTiles);

    std::span<const LevelInfo> levels() const
    {
        return m_levels;
    }
    uint32_t tableSize() const
    {
        return m_tableSize;
    }
    uint32_t poolTiles() const
    {
        return uint32_t(m_tileOfSlot.size());
    }
    uint32_t residentTiles() const
    {
        return m_residentTiles;
    }
    uint32_t rowPitch() const
    {
        return m_rowPitch;
    }
    // Bytes of one tile in a buffer: its rows at `rowPitch`, rounded up to the 512-byte offset a copy needs.
    uint64_t uploadBytes() const
    {
        return m_uploadBytes;
    }

    // Reads a feedback table written some frames ago: a tile with a nonzero entry was wanted. `frame` stamps the ones that
    // are resident, and collects the others for `plan`.
    void request(std::span<const uint32_t> feedback, uint64_t frame);

    // Chooses the frame's changes from what `request` collected and applies them to the cache: at most `maxNew` new
    // tiles, evicting when the pool is full or a tile has gone `maxAge` frames unrequested, and at most `uploadCapacity`
    // tiles uploaded in all. It prefers coarse levels,
    // because a finer level is only worth drawing over a coarser one that is already there.
    Plan plan(uint32_t maxNew, uint32_t uploadCapacity, uint32_t maxAge);

    // The texels of the tile in `slot`, filled by `fill`.
    std::span<const std::byte> texels(uint32_t slot) const
    {
        return m_texels[slot];
    }
    void fill(const Tile& tile);

    // Writes the residency table: 1 for a tile that holds data, else 0.
    void writeResidency(std::span<uint32_t> table) const;

    rojoRHI::TextureRegion region(const Tile& tile) const;

  private:
    static constexpr uint32_t kNone = ~0u;

    Tile tileAt(uint32_t index) const;
    uint32_t takeSlot(Plan& plan, std::vector<uint32_t>& resident);

    rojoRHI::TileShape m_shape;
    uint32_t m_textureSize;
    uint32_t m_rowPitch;
    uint64_t m_uploadBytes;
    uint32_t m_tableSize = 0;
    uint32_t m_residentTiles = 0;
    uint32_t m_requested = 0;
    uint64_t m_now = 0;
    std::vector<LevelInfo> m_levels;
    std::vector<uint32_t> m_slotOfTile;
    std::vector<uint64_t> m_lastRequested;
    std::vector<uint32_t> m_tileOfSlot;
    std::vector<uint32_t> m_freeSlots;
    std::vector<uint32_t> m_wanted;
    // The CPU's copy of what each slot holds: the stand-in for the file a real streamer would read the tile from.
    std::vector<std::vector<std::byte>> m_texels;
};
