//----------------------------------------------------------------------------------------------------------------------
/// @file FrameArena.cpp
/// @brief Implements the frame arena's page claiming and rewinding; `DeviceCore.h` declares the arena.
//----------------------------------------------------------------------------------------------------------------------

#include "Core/DeviceCore.h"

#include "Base/Assert.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <utility>

namespace rojoRHI::core {
    FrameArena::FrameArena(uint32_t slots) : m_slots(slots)
    {
    }

    ArenaPage FrameArena::claim(uint32_t slot, uint64_t minSize, uint64_t maxPageBytes, ArenaPageSource source, void* context, bool keep)
    {
        std::lock_guard lock(m_mutex);
        ROJORHI_INTERNAL_ASSERT(slot < m_slots.size(), "a frame slot outside the device's slots was used");
        Slot& owner = m_slots[slot];
        std::vector<Entry>& entries = owner.entries;
        // A request larger than a standard page may pass over unclaimed smaller pages, which keep the cursor where it is.
        for (size_t index = owner.firstUnclaimed; index < entries.size(); ++index)
        {
            Entry& entry = entries[index];
            if (!entry.claimed && entry.page.size >= minSize)
            {
                entry.claimed = true;
                entry.kept = keep && entry.page.size == kFrameArenaPageBytes;
                while (owner.firstUnclaimed < entries.size() && entries[owner.firstUnclaimed].claimed)
                {
                    ++owner.firstUnclaimed;
                }
                return entry.page;
            }
        }
        if (minSize > maxPageBytes)
        {
            base::emitFatal(std::format("the frame arena cannot hold {} bytes of frame data: a page is at most {} bytes", minSize, maxPageBytes));
            std::abort();
        }
        uint64_t pageSize = std::max(kFrameArenaPageBytes, minSize);
        if (pageSize > maxPageBytes)
        {
            pageSize = minSize;
        }
        Result<ArenaPage> created = source(context, pageSize);
        if (!created)
        {
            base::emitFatal(std::format("the frame arena could not grow by {} bytes: {}", pageSize, created.error().message));
            std::abort();
        }
        m_growths.fetch_add(1, std::memory_order_relaxed);
        entries.push_back(Entry{ *created, true, keep && created->size == kFrameArenaPageBytes });
        if (owner.firstUnclaimed == entries.size() - 1)
        {
            owner.firstUnclaimed = entries.size();
        }
        return *created;
    }

    void FrameArena::rewind(uint32_t slot)
    {
        std::lock_guard lock(m_mutex);
        ROJORHI_INTERNAL_ASSERT(slot < m_slots.size(), "a frame slot outside the device's slots was rewound");
        Slot& owner = m_slots[slot];
        // Kept entries need not be a prefix: a list that grew past its kept page leaves an unkept one before the next
        // list's kept page. Moving them to the front, in their order, keeps the cursor's promise exact, at the cost of a
        // rewind only. One pass of swaps, in place and linear: `std::stable_partition` may allocate, and `beginFrame` makes
        // no allocation. The unkept pages may change order, which no claim depends on.
        std::vector<Entry>& entries = owner.entries;
        size_t kept = 0;
        for (size_t index = 0; index < entries.size(); ++index)
        {
            if (entries[index].kept)
            {
                if (index != kept)
                {
                    std::swap(entries[kept], entries[index]);
                }
                ++kept;
            }
        }
        for (size_t index = kept; index < entries.size(); ++index)
        {
            entries[index].claimed = false;
        }
        owner.firstUnclaimed = kept;
    }

    std::vector<Buffer> FrameArena::takePages()
    {
        std::lock_guard lock(m_mutex);
        std::vector<Buffer> taken;
        for (Slot& owner : m_slots)
        {
            for (const Entry& entry : owner.entries)
            {
                taken.push_back(entry.page.buffer);
            }
            owner.entries.clear();
            owner.firstUnclaimed = 0;
        }
        return taken;
    }

    std::vector<Buffer> FrameArena::pageBuffers() const
    {
        std::lock_guard lock(m_mutex);
        std::vector<Buffer> buffers;
        for (const Slot& owner : m_slots)
        {
            for (const Entry& entry : owner.entries)
            {
                buffers.push_back(entry.page.buffer);
            }
        }
        return buffers;
    }

    uint64_t FrameArena::growths() const
    {
        return m_growths.load(std::memory_order_relaxed);
    }
} // namespace rojoRHI::core
