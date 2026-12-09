//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanAddr.h
/// @brief Declares the Vulkan lowering of an Addr, a buffer device address, and the map that decodes one to its buffer.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Addresses.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <set>

namespace rojoRHI::vulkan {
    // An Addr is the buffer device address: `lo` its low word, `hi` its high word.
    inline Addr encodeAddr(uint64_t address)
    {
        return Addr{ static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32) };
    }

    inline uint64_t decodeAddress(Addr addr)
    {
        return uint64_t{ addr.lo } | uint64_t{ addr.hi } << 32;
    }

    // From device addresses to the buffers that hold them, for the Debug tier's checks. Placed buffers may alias, so
    // several buffers can share a base address or overlap; `identity`, the `VkBuffer`'s bits, tells them apart. Every
    // member takes only the map's own mutex and calls nothing else, so a retire hook may call it under a pool's lock.
    // Maintained in Debug builds only.
    class AddressMap
    {
      public:
        void insert(uint64_t base, uint64_t size, uint32_t slot, uint64_t identity);

        // It still decodes until it leaves, but only where no live buffer holds the same address.
        void markDestroyed(uint64_t base, uint64_t identity);

        // A buffer not in the map is ignored.
        void erase(uint64_t base, uint64_t identity);

        // Prefers a buffer that is not destroyed; `{ 0, 0 }` when no buffer holds `address`.
        core::DecodedAddr find(uint64_t address) const;

      private:
        struct Entry
        {
            uint64_t size = 0;
            uint32_t slot = 0;
            uint64_t identity = 0;
            bool destroyed = false; // Until its slot retires.
        };

        mutable std::mutex m_mutex;
        std::multimap<uint64_t, Entry> m_entries; // Equal keys keep their order of insertion.
        std::multiset<uint64_t> m_sizes;          // The largest bounds the search below an address.
    };

    // `Limits::maxAddrOffset` that `operator+` checks against, which takes no device: the smallest any device of the
    // process has reported, zero until one is created.
    uint64_t maxAddrOffset();

    // Lowers the process's value to `value` when it is smaller or none is set.
    void noteMaxAddrOffset(uint64_t value);
} // namespace rojoRHI::vulkan
