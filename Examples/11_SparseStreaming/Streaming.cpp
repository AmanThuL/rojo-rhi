//----------------------------------------------------------------------------------------------------------------------
/// @file Streaming.cpp
/// @brief Implements the tile cache: requests, eviction, and the per-frame plan of maps and uploads.
//----------------------------------------------------------------------------------------------------------------------
#include "Streaming.h"

#include "TileContent.h"

#include <algorithm>

using namespace rojoRHI;

namespace {
    constexpr uint32_t alignUp(uint32_t value, uint32_t alignment)
    {
        return (value + alignment - 1) / alignment * alignment;
    }
} // namespace

TileCache::TileCache(TileShape shape, uint32_t textureSize, uint32_t floorLevel, uint32_t poolTiles)
    : m_shape(shape), m_textureSize(textureSize),
      // A buffer-to-texture copy wants 256-byte row pitches and 512-byte offsets (VU-rojo-cmd-0034 and VU-rojo-cmd-0035).
      m_rowPitch(alignUp(shape.width * 4, 256)), m_uploadBytes(alignUp(m_rowPitch * shape.height, 512)), m_tileOfSlot(poolTiles, kNone), m_texels(poolTiles)
{
    uint32_t base = 0;
    for (uint32_t level = 0; level < floorLevel; ++level)
    {
        const uint32_t size = std::max(1u, textureSize >> level);
        const uint32_t tilesX = (size + shape.width - 1) / shape.width;
        const uint32_t tilesY = (size + shape.height - 1) / shape.height;
        m_levels.push_back({ base, tilesX, tilesY, 0 });
        base += tilesX * tilesY;
    }
    m_tableSize = base;
    m_slotOfTile.assign(base, kNone);
    m_lastRequested.assign(base, 0);
    // Slot 0 goes out first.
    for (uint32_t slot = poolTiles; slot-- > 0;)
    {
        m_freeSlots.push_back(slot);
    }
}

TileCache::Tile TileCache::tileAt(uint32_t index) const
{
    uint32_t level = uint32_t(m_levels.size());
    while (m_levels[--level].base > index)
    {
    }
    const LevelInfo& info = m_levels[level];
    const uint32_t local = index - info.base;
    Tile tile{ .level = level, .x = local % info.tilesX, .y = local / info.tilesX, .index = index, .slot = m_slotOfTile[index] };
    const uint32_t size = std::max(1u, m_textureSize >> level);
    tile.width = std::min(m_shape.width, size - tile.x * m_shape.width);
    tile.height = std::min(m_shape.height, size - tile.y * m_shape.height);
    return tile;
}

TextureRegion TileCache::region(const Tile& tile) const
{
    return { .mip = tile.level, .offset = { tile.x * m_shape.width, tile.y * m_shape.height, 0 }, .extent = { tile.width, tile.height, 1 } };
}

void TileCache::request(std::span<const uint32_t> feedback, uint64_t frame)
{
    m_now = frame;
    m_requested = 0;
    m_wanted.clear();
    for (uint32_t index = 0; index < m_tableSize; ++index)
    {
        if (feedback[index] == 0)
        {
            continue;
        }
        ++m_requested;
        if (m_slotOfTile[index] != kNone)
        {
            m_lastRequested[index] = frame;
        }
        else
        {
            m_wanted.push_back(index);
        }
    }
}

uint32_t TileCache::takeSlot(Plan& plan, std::vector<uint32_t>& resident)
{
    if (!m_freeSlots.empty())
    {
        const uint32_t slot = m_freeSlots.back();
        m_freeSlots.pop_back();
        return slot;
    }

    // The pool is full: evict the tile requested longest ago. A tile requested in the feedback just read, or mapped in this
    // plan, carries this frame's stamp and stays.
    uint32_t victim = kNone;
    for (uint32_t slot = 0; slot < m_tileOfSlot.size(); ++slot)
    {
        const uint32_t index = m_tileOfSlot[slot];
        if (index != kNone && m_lastRequested[index] < m_now && (victim == kNone || m_lastRequested[index] < m_lastRequested[m_tileOfSlot[victim]]))
        {
            victim = slot;
        }
    }
    if (victim == kNone)
    {
        return kNone;
    }
    const Tile tile = tileAt(m_tileOfSlot[victim]);
    plan.unmaps.push_back(tile);
    --resident[tile.level];
    --m_residentTiles;
    m_slotOfTile[tile.index] = kNone;
    m_tileOfSlot[victim] = kNone;
    return victim;
}

TileCache::Plan TileCache::plan(uint32_t maxNew, uint32_t uploadCapacity, uint32_t maxAge)
{
    Plan plan;
    plan.requested = m_requested;
    plan.wanted = uint32_t(m_wanted.size());

    // A resident tile nobody asks for still costs a re-upload each time its level gains a tile, so it leaves once it has gone
    // `maxAge` frames unrequested, with room in the pool or not.
    for (uint32_t slot = 0; slot < m_tileOfSlot.size(); ++slot)
    {
        const uint32_t index = m_tileOfSlot[slot];
        if (index != kNone && m_lastRequested[index] + maxAge < m_now)
        {
            plan.unmaps.push_back(tileAt(index));
            --m_residentTiles;
            m_slotOfTile[index] = kNone;
            m_tileOfSlot[slot] = kNone;
            m_freeSlots.push_back(slot);
        }
    }

    std::vector<uint32_t> resident(m_levels.size(), 0);
    for (const uint32_t index : m_tileOfSlot)
    {
        if (index != kNone)
        {
            ++resident[tileAt(index).level];
        }
    }

    // Coarse levels first: a finer tile is worth drawing only over a coarser one that is there, and a coarse tile covers more.
    std::ranges::sort(m_wanted, [&](uint32_t a, uint32_t b) {
        const uint32_t levelA = tileAt(a).level;
        const uint32_t levelB = tileAt(b).level;
        return levelA != levelB ? levelA > levelB : a < b;
    });

    uint32_t uploads = 0;
    for (const uint32_t index : m_wanted)
    {
        if (plan.maps.size() >= maxNew)
        {
            break;
        }
        Tile tile = tileAt(index);
        // The first new tile of a level discards the level and uploads all its resident tiles again, then itself; later
        // new tiles of the level add only themselves. Evictions below only lower the count, so this bounds the upload.
        const bool discarded = (plan.discardedLevels >> tile.level) & 1u;
        // A level that holds the whole pool still swaps a tile: the cost never exceeds the capacity.
        const uint32_t cost = std::min(discarded ? 1 : 1 + resident[tile.level], uploadCapacity);
        if (uploads + cost > uploadCapacity)
        {
            continue;
        }
        const uint32_t slot = takeSlot(plan, resident);
        if (slot == kNone)
        {
            // Every resident tile was requested in this feedback: the pool is smaller than the working set.
            continue;
        }
        tile.slot = slot;
        m_slotOfTile[index] = slot;
        m_tileOfSlot[slot] = index;
        m_lastRequested[index] = m_now;
        ++resident[tile.level];
        ++m_residentTiles;
        plan.discardedLevels |= 1u << tile.level;
        uploads += cost;
        plan.maps.push_back(tile);
    }

    for (uint32_t level = 0; level < m_levels.size(); ++level)
    {
        if (((plan.discardedLevels >> level) & 1u) == 0)
        {
            continue;
        }
        for (uint32_t slot = 0; slot < m_tileOfSlot.size(); ++slot)
        {
            if (m_tileOfSlot[slot] != kNone)
            {
                const Tile tile = tileAt(m_tileOfSlot[slot]);
                if (tile.level == level)
                {
                    plan.uploads.push_back(tile);
                }
            }
        }
    }
    // Every wanted tile this frame did not map waits for a later one: skipped, over budget or over the cap.
    plan.deferred = plan.wanted - uint32_t(plan.maps.size());
    m_wanted.clear();
    m_requested = 0;
    return plan;
}

void TileCache::fill(const Tile& tile)
{
    std::vector<std::byte>& texels = m_texels[tile.slot];
    texels.resize(size_t(m_rowPitch) * m_shape.height);
    generateTile(tile.level, tile.x * m_shape.width, tile.y * m_shape.height, tile.width, tile.height, tile.x, tile.y, m_rowPitch, texels);
}

void TileCache::writeResidency(std::span<uint32_t> table) const
{
    for (uint32_t index = 0; index < m_tableSize; ++index)
    {
        table[index] = m_slotOfTile[index] != kNone ? 1u : 0u;
    }
}
