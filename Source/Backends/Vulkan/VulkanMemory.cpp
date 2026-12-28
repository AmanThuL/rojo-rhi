//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanMemory.cpp
/// @brief Implements Vulkan memory type choice, block suballocation, the address map and address offsetting; `VulkanResources.h` declares them.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanResources.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/DeviceCore.h"
#include "Core/Memory.h"
#include "VulkanDevice.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <format>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rojoRHI::vulkan {
    namespace {
        constexpr uint64_t kMaxBlock = uint64_t{ 256 } << 20;
        constexpr uint64_t kBlockGranule = uint64_t{ 64 } << 10;

        constexpr VkMemoryPropertyFlags kDeviceLocal = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        constexpr VkMemoryPropertyFlags kHostVisible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        constexpr VkMemoryPropertyFlags kHostCoherent = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        constexpr VkMemoryPropertyFlags kHostCached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        constexpr VkMemoryPropertyFlags kLazilyAllocated = VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
        constexpr VkMemoryPropertyFlags kCoherentHost = kHostVisible | kHostCoherent;
        // Protected memory needs protected queues, and AMD's device-coherent types are slower and meant for debugging.
        constexpr VkMemoryPropertyFlags kNeverChosenTransient =
            VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD | VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD;
        // Lazily allocated memory backs only transient attachments.
        constexpr VkMemoryPropertyFlags kNeverChosen = kNeverChosenTransient | kLazilyAllocated;

        bool has(VkMemoryPropertyFlags flags, VkMemoryPropertyFlags wanted)
        {
            return (flags & wanted) == wanted;
        }

        // Shared by capability reporting and transient memory choice so both exclude protected and AMD debug types.
        bool isChosenLazyType(VkMemoryPropertyFlags flags)
        {
            return has(flags, kLazilyAllocated) && (flags & kNeverChosenTransient) == 0;
        }

        uint64_t alignUp(uint64_t value, uint64_t alignment)
        {
            return (value + alignment - 1) & ~(alignment - 1);
        }

        uint32_t heapOf(const VkPhysicalDeviceMemoryProperties& properties, uint32_t type)
        {
            return properties.memoryTypes[type].heapIndex;
        }

        uint64_t heapSize(const VkPhysicalDeviceMemoryProperties& properties, uint32_t type)
        {
            return properties.memoryHeaps[heapOf(properties, type)].size;
        }

        bool hostVisible(const VkPhysicalDeviceMemoryProperties& properties, uint32_t type)
        {
            return has(properties.memoryTypes[type].propertyFlags, kHostVisible);
        }

        // One step of a use's order: the types `accepts` takes, larger heaps first, then lower indices.
        template<typename Accepts>
        void appendStep(
            const VkPhysicalDeviceMemoryProperties& properties,
            uint32_t memoryTypeBits,
            std::vector<uint32_t>& chosen,
            Accepts&& accepts,
            VkMemoryPropertyFlags neverChosen = kNeverChosen
        )
        {
            std::vector<uint32_t> step;
            for (uint32_t type = 0; type < properties.memoryTypeCount; ++type)
            {
                const VkMemoryPropertyFlags flags = properties.memoryTypes[type].propertyFlags;
                if ((memoryTypeBits & (1u << type)) == 0 || (flags & neverChosen) != 0 || std::ranges::find(chosen, type) != chosen.end() ||
                    !accepts(type, flags))
                {
                    continue;
                }
                step.push_back(type);
            }
            std::ranges::stable_sort(step, [&](uint32_t a, uint32_t b) { return heapSize(properties, a) > heapSize(properties, b); });
            chosen.insert(chosen.end(), step.begin(), step.end());
        }

        void appendUpload(const VkPhysicalDeviceMemoryProperties& properties, uint32_t memoryTypeBits, bool smallBar, std::vector<uint32_t>& chosen)
        {
            if (!smallBar && uploadInDeviceMemory(properties))
            {
                const uint32_t largest = largestDeviceLocalHeap(properties);
                appendStep(properties, memoryTypeBits, chosen, [&](uint32_t type, VkMemoryPropertyFlags flags) {
                    return has(flags, kDeviceLocal | kCoherentHost) && heapOf(properties, type) == largest;
                });
            }
            appendStep(properties, memoryTypeBits, chosen, [](uint32_t, VkMemoryPropertyFlags flags) {
                return has(flags, kCoherentHost) && (flags & (kDeviceLocal | kHostCached)) == 0;
            });
            appendStep(properties, memoryTypeBits, chosen, [](uint32_t, VkMemoryPropertyFlags flags) {
                return has(flags, kCoherentHost) && (flags & kDeviceLocal) == 0;
            });
            appendStep(properties, memoryTypeBits, chosen, [](uint32_t, VkMemoryPropertyFlags flags) { return has(flags, kCoherentHost); });
        }

        std::string_view useName(MemoryUse use)
        {
            switch (use)
            {
            case MemoryUse::Gpu: return "Gpu";
            case MemoryUse::Upload: return "Upload";
            case MemoryUse::Readback: return "Readback";
            case MemoryUse::ArenaPage: return "frame-arena";
            case MemoryUse::DescriptorHeap: return "descriptor-heap";
            case MemoryUse::Transient: return "Transient";
            }
            return "Gpu";
        }

        Error noType(MemoryUse use, uint32_t memoryTypeBits, std::string_view label)
        {
            return Error{
                ErrorCategory::Unsupported,
                std::format("no {} memory type of the device is in the types \"{}\" accepts (0x{:x})", useName(use), label, memoryTypeBits),
            };
        }
    } // namespace

    uint32_t largestDeviceLocalHeap(const VkPhysicalDeviceMemoryProperties& properties)
    {
        uint32_t largest = 0;
        uint64_t size = 0;
        for (uint32_t heap = 0; heap < properties.memoryHeapCount; ++heap)
        {
            if ((properties.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0 && properties.memoryHeaps[heap].size > size)
            {
                largest = heap;
                size = properties.memoryHeaps[heap].size;
            }
        }
        return largest;
    }

    bool uploadInDeviceMemory(const VkPhysicalDeviceMemoryProperties& properties)
    {
        const uint32_t largest = largestDeviceLocalHeap(properties);
        for (uint32_t type = 0; type < properties.memoryTypeCount; ++type)
        {
            const VkMemoryPropertyFlags flags = properties.memoryTypes[type].propertyFlags;
            if (has(flags, kDeviceLocal | kCoherentHost) && (flags & kNeverChosen) == 0 && heapOf(properties, type) == largest)
            {
                return true;
            }
        }
        return false;
    }

    bool hasMemorylessAttachments(const VkPhysicalDeviceMemoryProperties& properties)
    {
        for (uint32_t type = 0; type < properties.memoryTypeCount; ++type)
        {
            if (isChosenLazyType(properties.memoryTypes[type].propertyFlags))
            {
                return true;
            }
        }
        return false;
    }

    std::vector<uint32_t> chooseMemoryTypes(const VkPhysicalDeviceMemoryProperties& properties, MemoryUse use, uint32_t memoryTypeBits, bool smallBar)
    {
        std::vector<uint32_t> chosen;
        switch (use)
        {
        case MemoryUse::Gpu:
            appendStep(properties, memoryTypeBits, chosen, [](uint32_t, VkMemoryPropertyFlags flags) {
                return has(flags, kDeviceLocal) && (flags & kHostVisible) == 0;
            });
            appendStep(properties, memoryTypeBits, chosen, [](uint32_t, VkMemoryPropertyFlags flags) { return has(flags, kDeviceLocal); });
            break;
        case MemoryUse::Upload: appendUpload(properties, memoryTypeBits, smallBar, chosen); break;
        case MemoryUse::Readback:
            appendStep(properties, memoryTypeBits, chosen, [](uint32_t, VkMemoryPropertyFlags flags) {
                return has(flags, kCoherentHost | kHostCached) && (flags & kDeviceLocal) == 0;
            });
            appendStep(properties, memoryTypeBits, chosen, [](uint32_t, VkMemoryPropertyFlags flags) { return has(flags, kCoherentHost | kHostCached); });
            appendStep(properties, memoryTypeBits, chosen, [](uint32_t, VkMemoryPropertyFlags flags) {
                return has(flags, kCoherentHost) && (flags & kDeviceLocal) == 0;
            });
            appendStep(properties, memoryTypeBits, chosen, [](uint32_t, VkMemoryPropertyFlags flags) { return has(flags, kCoherentHost); });
            break;
        case MemoryUse::ArenaPage:
        case MemoryUse::DescriptorHeap:
            appendStep(properties, memoryTypeBits, chosen, [](uint32_t, VkMemoryPropertyFlags flags) { return has(flags, kDeviceLocal | kCoherentHost); });
            appendUpload(properties, memoryTypeBits, smallBar, chosen);
            break;
        case MemoryUse::Transient:
            appendStep(
                properties,
                memoryTypeBits,
                chosen,
                [](uint32_t, VkMemoryPropertyFlags flags) { return isChosenLazyType(flags) && has(flags, kDeviceLocal); },
                kNeverChosenTransient
            );
            appendStep(
                properties, memoryTypeBits, chosen, [](uint32_t, VkMemoryPropertyFlags flags) { return isChosenLazyType(flags); }, kNeverChosenTransient
            );
            break;
        }
        return chosen;
    }

    uint64_t blockSize(uint64_t heapSize)
    {
        return std::max(std::min(kMaxBlock, heapSize / 8) & ~(kBlockGranule - 1), kBlockGranule);
    }

    RangeList::RangeList(uint64_t size) : m_size(size), m_free(size)
    {
        m_ranges.emplace(0, size);
    }

    std::optional<uint64_t> RangeList::allocate(uint64_t size, uint64_t alignment)
    {
        ROJORHI_INTERNAL_ASSERT(size > 0 && alignment > 0 && (alignment & (alignment - 1)) == 0, "a range of no bytes or an alignment that is no power of two");
        auto best = m_ranges.end();
        for (auto it = m_ranges.begin(); it != m_ranges.end(); ++it)
        {
            const uint64_t aligned = alignUp(it->first, alignment);
            if (aligned - it->first > it->second || it->second - (aligned - it->first) < size)
            {
                continue;
            }
            if (best == m_ranges.end() || it->second < best->second)
            {
                best = it;
            }
        }
        if (best == m_ranges.end())
        {
            return std::nullopt;
        }
        const uint64_t start = best->first;
        const uint64_t end = best->first + best->second;
        const uint64_t offset = alignUp(start, alignment);
        m_ranges.erase(best);
        if (offset > start)
        {
            m_ranges.emplace(start, offset - start);
        }
        if (offset + size < end)
        {
            m_ranges.emplace(offset + size, end - (offset + size));
        }
        m_free -= size;
        return offset;
    }

    void RangeList::free(uint64_t offset, uint64_t size)
    {
        ROJORHI_INTERNAL_ASSERT(offset + size <= m_size, "a freed range past its block");
        uint64_t start = offset;
        uint64_t length = size;
        auto next = m_ranges.lower_bound(offset);
        if (next != m_ranges.begin())
        {
            auto previous = std::prev(next);
            ROJORHI_INTERNAL_ASSERT(previous->first + previous->second <= offset, "a freed range overlaps a free one");
            if (previous->first + previous->second == offset)
            {
                start = previous->first;
                length += previous->second;
                m_ranges.erase(previous);
            }
        }
        if (next != m_ranges.end())
        {
            ROJORHI_INTERNAL_ASSERT(offset + size <= next->first, "a freed range overlaps a free one");
            if (offset + size == next->first)
            {
                length += next->second;
                m_ranges.erase(next);
            }
        }
        m_ranges.emplace(start, length);
        m_free += size;
    }

    bool RangeList::empty() const
    {
        return m_free == m_size;
    }

    uint64_t RangeList::freeBytes() const
    {
        return m_free;
    }

    size_t RangeList::freeRanges() const
    {
        return m_ranges.size();
    }

    void MemoryAllocator::create(const VkPhysicalDeviceMemoryProperties& properties, const NativeMemory& native, bool smallBar, uint32_t maxAllocations)
    {
        m_properties = properties;
        m_native = native;
        m_smallBar = smallBar;
        m_maxAllocations = maxAllocations;
    }

    Result<NativeAllocation> MemoryAllocator::allocateOne(const NativeRequest& request)
    {
        const uint64_t heap = heapSize(m_properties, request.type);
        if (request.size > heap)
        {
            const std::string what = std::format("\"{}\" needs {} bytes, more than type {}'s heap of {}", request.label, request.size, request.type, heap);
            return std::unexpected(Error{ ErrorCategory::OutOfMemory, what });
        }
        if (m_liveAllocations.fetch_add(1, std::memory_order_relaxed) >= m_maxAllocations)
        {
            m_liveAllocations.fetch_sub(1, std::memory_order_relaxed);
            const std::string what = std::format("\"{}\" needs a memory object, and all {} the device allows are alive", request.label, m_maxAllocations);
            return std::unexpected(Error{ ErrorCategory::OutOfMemory, what });
        }
        Result<NativeAllocation> allocated = m_native.allocate(m_native.context, request);
        if (!allocated)
        {
            m_liveAllocations.fetch_sub(1, std::memory_order_relaxed);
        }
        return allocated;
    }

    void MemoryAllocator::freeOne(VkDeviceMemory memory)
    {
        m_native.free(m_native.context, memory);
        m_liveAllocations.fetch_sub(1, std::memory_order_relaxed);
    }

    std::vector<uint32_t> MemoryAllocator::byHeadroom(const std::vector<uint32_t>& types, uint64_t size) const
    {
        std::vector<uint32_t> ordered;
        std::vector<uint32_t> over;
        for (const uint32_t type : types)
        {
            (m_native.headroom(m_native.context, heapOf(m_properties, type)) >= size ? ordered : over).push_back(type);
        }
        ordered.insert(ordered.end(), over.begin(), over.end());
        return ordered;
    }

    Result<NativeAllocation> MemoryAllocator::allocateNative(
        const std::vector<uint32_t>& types, NativeRequest request, uint32_t& chosen, bool allowMap, bool stopOnNonOom
    )
    {
        std::optional<Error> failure;
        for (const uint32_t type : byHeadroom(types, request.size))
        {
            request.type = type;
            request.map = allowMap && hostVisible(m_properties, type);
            Result<NativeAllocation> allocated = allocateOne(request);
            if (allocated)
            {
                chosen = type;
                return allocated;
            }
            if (stopOnNonOom && allocated.error().category != ErrorCategory::OutOfMemory)
            {
                return std::unexpected(std::move(allocated.error()));
            }
            failure = std::move(allocated.error());
        }
        return std::unexpected(std::move(*failure));
    }

    Result<MemoryRange> MemoryAllocator::allocate(const MemoryRequest& request)
    {
        const std::vector<uint32_t> types = chooseMemoryTypes(m_properties, request.use, request.requirements.memoryTypeBits, m_smallBar);
        const uint64_t size = request.requirements.size;
        if (request.use == MemoryUse::Transient)
        {
            ROJORHI_INTERNAL_ASSERT(request.kind == BlockKind::Image, "transient memory backs only images");
            if (!types.empty())
            {
                uint32_t type = 0;
                const NativeRequest native{
                    .size = size,
                    .dedicatedImage = request.dedicatedImage,
                    .deviceAddress = false,
                    .label = request.label,
                };
                Result<NativeAllocation> allocated = allocateNative(types, native, type, false, true);
                if (allocated)
                {
                    return MemoryRange{ allocated->memory, 0, size, allocated->host, type, nullptr };
                }
                if (allocated.error().category != ErrorCategory::OutOfMemory)
                {
                    return std::unexpected(std::move(allocated.error()));
                }
            }
            MemoryRequest fallback = request;
            fallback.use = MemoryUse::Gpu;
            return allocate(fallback);
        }
        if (types.empty())
        {
            return std::unexpected(noType(request.use, request.requirements.memoryTypeBits, request.label));
        }
        const uint64_t alignment = std::max<uint64_t>(request.requirements.alignment, 1);
        const bool deviceAddress = request.kind == BlockKind::Buffer;
        if (request.dedicated)
        {
            uint32_t type = 0;
            const NativeRequest native{
                .size = size,
                .dedicatedBuffer = request.dedicatedBuffer,
                .dedicatedImage = request.dedicatedImage,
                .deviceAddress = deviceAddress,
                .label = request.label,
#if defined(ROJORHI_VULKAN_SETS)
                .singleBufferSize = request.singleBufferSize,
#endif
            };
            Result<NativeAllocation> allocated = allocateNative(types, native, type);
            if (!allocated)
            {
                return std::unexpected(std::move(allocated.error()));
            }
            return MemoryRange{ allocated->memory, 0, size, allocated->host, type, nullptr };
        }

        // Each type in preference order: its blocks' free ranges, then a new block while its heap has the room; a request
        // over half that type's block size takes an allocation of its own instead. Only when no type has the room does a
        // new allocation go over a budget.
        std::vector<uint32_t> failed;
        std::optional<Error> failure;
        for (const bool withinBudget : { true, false })
        {
            for (const uint32_t type : types)
            {
                if (std::ranges::find(failed, type) != failed.end())
                {
                    continue;
                }
                const uint64_t bytes = blockSize(heapSize(m_properties, type));
                if (size > bytes / 2)
                {
                    if (withinBudget && m_native.headroom(m_native.context, heapOf(m_properties, type)) < size)
                    {
                        continue;
                    }
                    const NativeRequest native{
                        .type = type,
                        .size = size,
                        .dedicatedBuffer = request.dedicatedBuffer,
                        .dedicatedImage = request.dedicatedImage,
                        .deviceAddress = deviceAddress,
                        .map = hostVisible(m_properties, type),
                        .label = request.label,
#if defined(ROJORHI_VULKAN_SETS)
                        .singleBufferSize = request.singleBufferSize,
#endif
                    };
                    Result<NativeAllocation> allocated = allocateOne(native);
                    if (!allocated)
                    {
                        failed.push_back(type);
                        failure = std::move(allocated.error());
                        continue;
                    }
                    return MemoryRange{ allocated->memory, 0, size, allocated->host, type, nullptr };
                }
                TypeState& state = m_types[type];
                std::lock_guard lock(state.mutex);
                if (withinBudget)
                {
                    for (const std::unique_ptr<Block>& block : state.blocks)
                    {
                        if (block->kind != request.kind)
                        {
                            continue;
                        }
                        if (const std::optional<uint64_t> offset = block->ranges.allocate(size, alignment))
                        {
                            std::byte* host = block->native.host != nullptr ? block->native.host + *offset : nullptr;
                            return MemoryRange{ block->native.memory, *offset, size, host, type, block.get() };
                        }
                    }
                }
                if (withinBudget && m_native.headroom(m_native.context, heapOf(m_properties, type)) < bytes)
                {
                    continue;
                }
                const NativeRequest native{
                    .type = type,
                    .size = bytes,
                    .deviceAddress = deviceAddress,
                    .map = hostVisible(m_properties, type),
                    .label = request.kind == BlockKind::Buffer ? "rojorhi.memory.buffers" : "rojorhi.memory.images",
                };
                Result<NativeAllocation> allocated = allocateOne(native);
                if (!allocated)
                {
                    failed.push_back(type);
                    failure = std::move(allocated.error());
                    continue;
                }
                auto block = std::make_unique<Block>(Block{ *allocated, bytes, request.kind, RangeList(bytes) });
                const std::optional<uint64_t> offset = block->ranges.allocate(size, alignment);
                ROJORHI_INTERNAL_ASSERT(offset.has_value(), "a new block refused a range of at most half its size");
                std::byte* host = block->native.host != nullptr ? block->native.host + *offset : nullptr;
                const MemoryRange range{ block->native.memory, *offset, size, host, type, block.get() };
                state.blocks.push_back(std::move(block));
                return range;
            }
        }
        return std::unexpected(std::move(*failure));
    }

    Result<MemoryRange> MemoryAllocator::allocateHeap(MemoryUse use, uint32_t memoryTypeBits, uint64_t size, std::string_view label)
    {
        const std::vector<uint32_t> types = chooseMemoryTypes(m_properties, use, memoryTypeBits, m_smallBar);
        if (types.empty())
        {
            return std::unexpected(noType(use, memoryTypeBits, label));
        }
        uint32_t type = 0;
        Result<NativeAllocation> allocated = allocateNative(types, NativeRequest{ .size = size, .deviceAddress = true, .label = label }, type);
        if (!allocated)
        {
            return std::unexpected(std::move(allocated.error()));
        }
        return MemoryRange{ allocated->memory, 0, size, allocated->host, type, nullptr };
    }

    void MemoryAllocator::free(const MemoryRange& range)
    {
        if (range.block == nullptr)
        {
            freeOne(range.memory);
            return;
        }
        TypeState& state = m_types[range.type];
        std::lock_guard lock(state.mutex);
        auto* block = static_cast<Block*>(range.block);
        block->ranges.free(range.offset, range.size);
        if (!block->ranges.empty())
        {
            return;
        }
        const bool anotherEmpty =
            std::ranges::any_of(state.blocks, [&](const std::unique_ptr<Block>& other) { return other.get() != block && other->ranges.empty(); });
        if (!anotherEmpty)
        {
            return;
        }
        freeOne(block->native.memory);
        std::erase_if(state.blocks, [&](const std::unique_ptr<Block>& other) { return other.get() == block; });
    }

    void MemoryAllocator::destroyAll()
    {
        for (TypeState& state : m_types)
        {
            std::lock_guard lock(state.mutex);
            for (const std::unique_ptr<Block>& block : state.blocks)
            {
                freeOne(block->native.memory);
            }
            state.blocks.clear();
        }
    }

    const VkPhysicalDeviceMemoryProperties& MemoryAllocator::properties() const
    {
        return m_properties;
    }

    bool MemoryAllocator::smallBar() const
    {
        return m_smallBar;
    }

    size_t MemoryAllocator::blockCount(uint32_t type) const
    {
        const TypeState& state = m_types[type];
        std::lock_guard lock(state.mutex);
        return state.blocks.size();
    }
} // namespace rojoRHI::vulkan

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
