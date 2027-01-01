//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Buffers.cpp
/// @brief Implements the Metal 4 buffer and heap entries and their retire hooks, the memory translation, the address map and address arithmetic.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Resources.h"

#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "Core/Memory.h"
#include "Core/Records.h"
#include "Metal4Device.h"

#include <Metal/Metal.hpp>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <utility>

namespace rojoRHI {
    namespace {
        PlacementRequirements placedRequirements(MTL::Device* device, const BufferDesc& desc)
        {
            const MTL::SizeAndAlign answer = device->heapBufferSizeAndAlign(desc.size, metal4::placedOptions(desc.memory));
            return PlacementRequirements{ answer.size, answer.align };
        }

        // The caller holds an autorelease pool.
        void discardBuffer(DeviceImpl& impl, MTL::Buffer* buffer, bool placed)
        {
            if (!placed)
            {
                impl.residency.remove(buffer);
            }
            buffer->release();
        }
    } // namespace

    namespace metal4 {
        std::unique_ptr<BufferPayload> makeBufferPayload(core::DeviceCore& core, MTL::Buffer* buffer)
        {
            auto payload = std::make_unique<BufferPayload>(BufferPayload{ .buffer = buffer, .address = buffer->gpuAddress(), .length = buffer->length() });
            core::DeviceCounts::add(core.counts().cpuAllocations);
            return payload;
        }

        void retireBuffer(void* context, core::BufferRecord& record)
        {
            auto* payload = static_cast<BufferPayload*>(record.native);
            if (payload == nullptr)
            {
                return;
            }
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            MTL::Buffer* buffer = payload->buffer;
            const AutoreleasePool pool;
#ifndef NDEBUG
            impl.addresses.erase(payload->address, buffer);
#endif
            // A placed buffer never joined the set: its heap did.
            if (record.heap.bits == 0)
            {
                impl.residency.remove(buffer);
            }
            buffer->release();
            delete payload;
            record.native = nullptr;
        }

        void retireHeap(void* context, core::HeapRecord& record)
        {
            auto* heap = static_cast<MTL::Heap*>(record.native);
            if (heap == nullptr)
            {
                return;
            }
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            const AutoreleasePool pool;
            impl.residency.remove(heap);
            heap->release();
            record.native = nullptr;
        }
    } // namespace metal4

    Result<Buffer> Device::createBuffer(const BufferDesc& desc, std::span<const std::byte> initial, Placement placement) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const bool placed = placement.heap.bits != 0;
        const metal4::AutoreleasePool pool;
        PlacementRequirements requirements;
        if (placed)
        {
            // Metal never sees a descriptor the core rejects: a size query of zero bytes could abort inside Metal before the
            // violation is reported.
            core::checkBufferDesc(impl.core, desc);
            requirements = placedRequirements(impl.device, desc);
        }
        core::BufferRecord record = core::prepareBuffer(impl.core, desc, initial, placement, requirements);
        MTL::Buffer* buffer = nullptr;
        if (placed)
        {
            auto* heap = static_cast<MTL::Heap*>(core::checkedHeap(impl.core, placement.heap).native);
            buffer = heap->newBuffer(desc.size, metal4::placedOptions(desc.memory), placement.offset);
        }
        else if ((desc.usage & BufferUsage::Sparse) != BufferUsage::None)
        {
            // A placement sparse buffer of any length; its last tile may be partial and maps like any other.
            buffer = impl.device->newBuffer(desc.size, metal4::resourceOptions(desc.memory), MTL::SparsePageSize64);
        }
        else
        {
            buffer = impl.device->newBuffer(desc.size, metal4::resourceOptions(desc.memory));
        }
        if (buffer == nullptr)
        {
            return std::unexpected(Error{ ErrorCategory::OutOfMemory, std::format("no device memory for {} bytes of buffer \"{}\"", desc.size, record.label) });
        }
        buffer->setLabel(metal4::makeString(record.label));
        if (!placed)
        {
            impl.residency.add(buffer);
        }
        if (!initial.empty())
        {
            // Readback and Sparse buffers take no initial data, so it is Upload memory, written through the CPU, or Gpu memory.
            if (desc.memory == Memory::Upload)
            {
                std::memcpy(buffer->contents(), initial.data(), initial.size());
            }
            else if (Result<void> uploaded = impl.stager.uploadBuffer(impl, initial, buffer); !uploaded)
            {
                discardBuffer(impl, buffer, placed);
                return std::unexpected(std::move(uploaded.error()));
            }
        }
        std::unique_ptr<metal4::BufferPayload> payload = metal4::makeBufferPayload(impl.core, buffer);
        record.native = payload.get();
        Result<Buffer> handle = core::addBuffer(impl.core, std::move(record));
        if (!handle)
        {
            discardBuffer(impl, buffer, placed);
            return handle;
        }
        // The pool's record owns the payload now; the retire hook frees it.
        [[maybe_unused]] const metal4::BufferPayload* owned = payload.release();
#ifndef NDEBUG
        // Only Debug checks decode addresses, so only Debug builds keep the address map.
        impl.addresses.insert(owned->address, desc.size, core::HandlePool<Buffer, core::BufferRecord>::slotIndex(*handle), buffer);
#endif
        return handle;
    }

    Result<Heap> Device::createHeap(const HeapDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::HeapRecord record = core::prepareHeap(desc);
        const metal4::AutoreleasePool pool;
        MTL::HeapDescriptor* descriptor = MTL::HeapDescriptor::alloc()->init();
        descriptor->setType(MTL::HeapTypePlacement);
        descriptor->setSize(desc.size);
        descriptor->setStorageMode(metal4::storageMode(desc.memory));
        descriptor->setCpuCacheMode(MTL::CPUCacheModeDefaultCache);
        descriptor->setHazardTrackingMode(MTL::HazardTrackingModeUntracked);
        // Memory::Gpu is the only class that backs sparse tiles (VU-rojo-sparse-0009), and Metal maps a tile only from a heap
        // whose compatible page size is at least the resource's.
        if (desc.memory == Memory::Gpu && impl.core.capabilities().placementSparse)
        {
            descriptor->setMaxCompatiblePlacementSparsePageSize(MTL::SparsePageSize64);
        }
        MTL::Heap* heap = impl.device->newHeap(descriptor);
        descriptor->release();
        if (heap == nullptr)
        {
            return std::unexpected(Error{ ErrorCategory::OutOfMemory, std::format("no device memory for {} bytes of heap \"{}\"", desc.size, record.label) });
        }
        record.size = heap->size();
        heap->setLabel(metal4::makeString(record.label));
        impl.residency.add(heap);
        record.native = heap;
        const Heap handle = impl.core.pool<Heap>().allocate(std::move(record));
        if (handle.bits == 0)
        {
            impl.residency.remove(heap);
            heap->release();
            return std::unexpected(core::tableFull("heap", impl.core.pool<Heap>().capacity()));
        }
        return handle;
    }

    PlacementRequirements Device::placementRequirements(const BufferDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::checkBufferRequirementsQuery(impl.core, desc);
        return placedRequirements(impl.device, desc);
    }

    Addr Device::address(Buffer buffer, uint64_t offset) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const std::optional<uint64_t> base =
            core::readBufferAddress(impl.core, buffer, offset, impl.core.capabilities().limits.maxAddrOffset, [](const core::BufferRecord& record) {
                return static_cast<const metal4::BufferPayload*>(record.native)->address;
            });
        if (!base)
        {
            return Addr{};
        }
        const uint64_t value = *base + offset;
        return Addr{ static_cast<uint32_t>(value), static_cast<uint32_t>(value >> 32) };
    }

    std::byte* Device::cpuPointer(Buffer buffer) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        return core::readBufferCpuPointer(impl.core, buffer, [](const core::BufferRecord& record) {
            return static_cast<std::byte*>(static_cast<const metal4::BufferPayload*>(record.native)->buffer->contents());
        });
    }

    void Device::destroy(Buffer buffer) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
#ifndef NDEBUG
        // Only Debug checks decode addresses. The payload is read while the handle still holds its slot: once destroyed, a
        // frame may retire the slot and release the buffer. A bad handle is reported by the destroy before anything is marked.
        const metal4::BufferPayload* payload = metal4::bufferPayload(impl.core, buffer);
        const MTL::Buffer* native = payload != nullptr ? payload->buffer : nullptr;
        const uint64_t base = payload != nullptr ? payload->address : 0;
#endif
        core::destroyBuffer(impl.core, buffer);
#ifndef NDEBUG
        if (native != nullptr)
        {
            impl.addresses.markDestroyed(base, native);
        }
#endif
    }

    void Device::destroy(Heap heap) noexcept
    {
        core::destroyHeap(DeviceImpl::of(*this).core, heap);
    }
} // namespace rojoRHI

namespace rojoRHI::metal4 {
    MTL::ResourceOptions resourceOptions(Memory memory)
    {
        switch (memory)
        {
        case Memory::Gpu: return MTL::ResourceStorageModePrivate;
        case Memory::Upload:
            // Scattered small CPU writes are slow through write-combined memory, so Upload keeps the default cache mode.
            return MTL::ResourceStorageModeShared | MTL::ResourceCPUCacheModeDefaultCache;
        case Memory::Readback: return MTL::ResourceStorageModeShared;
        }
        return MTL::ResourceStorageModePrivate;
    }

    MTL::ResourceOptions placedOptions(Memory memory)
    {
        return resourceOptions(memory) | MTL::ResourceHazardTrackingModeUntracked;
    }

    MTL::StorageMode storageMode(Memory memory)
    {
        return memory == Memory::Gpu ? MTL::StorageModePrivate : MTL::StorageModeShared;
    }
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    namespace {
        std::atomic<uint64_t> g_maxAddrOffset = 0;
    } // namespace

    void AddressMap::insert(uint64_t base, uint64_t size, uint32_t slot, const MTL::Buffer* buffer)
    {
        std::lock_guard lock(m_mutex);
        m_entries.emplace(base, Entry{ size, slot, buffer, false });
        m_sizes.insert(size);
    }

    void AddressMap::markDestroyed(uint64_t base, const MTL::Buffer* buffer)
    {
        std::lock_guard lock(m_mutex);
        const auto [first, last] = m_entries.equal_range(base);
        for (auto it = first; it != last; ++it)
        {
            if (it->second.buffer == buffer)
            {
                it->second.destroyed = true;
                return;
            }
        }
    }

    void AddressMap::erase(uint64_t base, const MTL::Buffer* buffer)
    {
        std::lock_guard lock(m_mutex);
        const auto [first, last] = m_entries.equal_range(base);
        for (auto it = first; it != last; ++it)
        {
            if (it->second.buffer == buffer)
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
        // Walks down from the highest base at or below the address. No entry whose base lies the largest size of the map or
        // more below the address can hold it, which ends the walk.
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

    void setMaxAddrOffset(uint64_t value)
    {
        g_maxAddrOffset.store(value, std::memory_order_relaxed);
    }
} // namespace rojoRHI::metal4

namespace rojoRHI {
    namespace core {
        DecodedAddr decodeAddr(DeviceCore& core, Addr addr)
        {
            // The retire hooks' context is the device that owns the core. Only the address map's mutex is taken.
            const DeviceImpl& impl = *static_cast<const DeviceImpl*>(core.retireHooks().context);
            return impl.addresses.find(uint64_t{ addr.lo } | uint64_t{ addr.hi } << 32);
        }
    } // namespace core

    Addr operator+(Addr base, uint64_t offset) noexcept
    {
        // A sum past the buffer is VU-rojo-buffer-0009 where the address is used; here only the offset is checked.
        core::checkAddrOffset(offset, metal4::maxAddrOffset());
        const uint64_t sum = (uint64_t{ base.lo } | uint64_t{ base.hi } << 32) + offset;
        return Addr{ static_cast<uint32_t>(sum), static_cast<uint32_t>(sum >> 32) };
    }
} // namespace rojoRHI
