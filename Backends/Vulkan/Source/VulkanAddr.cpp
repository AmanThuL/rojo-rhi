//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanAddr.cpp
/// @brief Implements the Vulkan address map, address decoding for the core and the offsetting of an Addr.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanAddr.h"

#include <rojoRHI/RHI.h>

#include "Core/Addresses.h"
#include "Core/Buffers.h"
#include "Core/DeviceCore.h"
#include "VulkanDevice.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>

namespace rojoRHI {
    namespace {
        std::atomic<uint64_t> g_maxAddrOffset = 0;
    } // namespace

    namespace vulkan {
        void AddressMap::insert(uint64_t base, uint64_t size, uint32_t slot, uint64_t identity)
        {
            std::lock_guard lock(m_mutex);
            m_entries.emplace(base, Entry{ size, slot, identity, false });
            m_sizes.insert(size);
        }

        void AddressMap::markDestroyed(uint64_t base, uint64_t identity)
        {
            std::lock_guard lock(m_mutex);
            const auto [first, last] = m_entries.equal_range(base);
            for (auto it = first; it != last; ++it)
            {
                if (it->second.identity == identity)
                {
                    it->second.destroyed = true;
                    return;
                }
            }
        }

        void AddressMap::erase(uint64_t base, uint64_t identity)
        {
            std::lock_guard lock(m_mutex);
            const auto [first, last] = m_entries.equal_range(base);
            for (auto it = first; it != last; ++it)
            {
                if (it->second.identity == identity)
                {
                    m_sizes.erase(m_sizes.find(it->second.size));
                    m_entries.erase(it);
                    return;
                }
            }
        }

        core::DecodedAddr AddressMap::find(uint64_t address) const
        {
            std::lock_guard lock(m_mutex);
            if (m_sizes.empty())
            {
                return core::DecodedAddr{ 0, 0 };
            }
            const uint64_t largest = *m_sizes.rbegin();
            std::optional<core::DecodedAddr> destroyed;
            // Walks down from the highest base at or below the address. No entry whose base lies the largest size of the map
            // or more below the address can hold it, which ends the walk.
            for (auto it = m_entries.upper_bound(address); it != m_entries.begin();)
            {
                --it;
                const uint64_t offset = address - it->first;
                if (offset >= largest)
                {
                    break;
                }
                if (offset < it->second.size)
                {
                    if (!it->second.destroyed)
                    {
                        return core::DecodedAddr{ it->second.slot, offset };
                    }
                    if (!destroyed)
                    {
                        destroyed = core::DecodedAddr{ it->second.slot, offset };
                    }
                }
            }
            return destroyed.value_or(core::DecodedAddr{ 0, 0 });
        }

        uint64_t maxAddrOffset()
        {
            return g_maxAddrOffset.load(std::memory_order_relaxed);
        }

        void noteMaxAddrOffset(uint64_t value)
        {
            uint64_t current = g_maxAddrOffset.load(std::memory_order_relaxed);
            while ((current == 0 || value < current) && !g_maxAddrOffset.compare_exchange_weak(current, value, std::memory_order_relaxed))
            {
            }
        }
    } // namespace vulkan

    namespace core {
        DecodedAddr decodeAddr(DeviceCore& core, Addr addr)
        {
            // The retire hooks' context is the device that owns the core. Only the address map's mutex is taken.
            const DeviceImpl& impl = *static_cast<const DeviceImpl*>(core.retireHooks().context);
            return impl.addresses.find(vulkan::decodeAddress(addr));
        }
    } // namespace core

    Addr operator+(Addr base, uint64_t offset) noexcept
    {
        // A sum past the buffer is VU-rojo-buffer-0009 where the address is used; here only the offset is checked.
        core::checkAddrOffset(offset, vulkan::maxAddrOffset());
        return vulkan::encodeAddr(vulkan::decodeAddress(base) + offset);
    }
} // namespace rojoRHI
