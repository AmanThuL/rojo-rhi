//----------------------------------------------------------------------------------------------------------------------
/// @file Buffers.cpp
/// @brief Implements the checks of the buffer chapter and of the heap and placement rules, and the resolution of an address to its buffer.
//----------------------------------------------------------------------------------------------------------------------

#include "Core/Memory.h"

#include "Base/Assert.h"
#include "Core/DeviceCore.h"
#include "Core/Tracker/Tracker.h"

#include <string>
#include <utility>

namespace rojoRHI::core {
    namespace {
        [[maybe_unused]] bool hasUsage(BufferUsage usage, BufferUsage flag)
        {
            return (usage & flag) != BufferUsage::None;
        }
    } // namespace

    void checkBufferDesc(const DeviceCore& core, [[maybe_unused]] const BufferDesc& desc)
    {
        [[maybe_unused]] const Capabilities& capabilities = core.capabilities();
        ROJORHI_VU(
            desc.memory == Memory::Gpu || !hasUsage(desc.usage, BufferUsage::ShaderWrite | BufferUsage::Sparse),
            "VU-rojo-buffer-0003",
            "ShaderWrite or Sparse is set on a buffer whose memory is not Gpu"
        );
        ROJORHI_VU(
            desc.memory != Memory::Readback || !hasUsage(desc.usage, BufferUsage::Index | BufferUsage::IndirectArgs),
            "VU-rojo-buffer-0004",
            "Index or IndirectArgs is set on a Readback buffer"
        );
        ROJORHI_VU(
            !hasUsage(desc.usage, BufferUsage::Sparse) || capabilities.placementSparse,
            "VU-rojo-buffer-0005",
            "Sparse is set but the device reports no sparse resources"
        );
        ROJORHI_VU(
            desc.size > 0 && desc.size <= capabilities.limits.maxBufferSize,
            "VU-rojo-buffer-0006",
            "size {} is not in 1 to {}",
            desc.size,
            capabilities.limits.maxBufferSize
        );
    }

    BufferRecord prepareBuffer(
        DeviceCore& core, const BufferDesc& desc, std::span<const std::byte> initial, const Placement& placement, const PlacementRequirements& requirements
    )
    {
        checkBufferDesc(core, desc);
        ROJORHI_VU(initial.size() <= desc.size, "VU-rojo-buffer-0007", "{} initial bytes exceed the buffer size {}", initial.size(), desc.size);
        ROJORHI_VU(
            initial.empty() || (!hasUsage(desc.usage, BufferUsage::Sparse) && desc.memory != Memory::Readback),
            "VU-rojo-buffer-0008",
            "initial data is given for a Sparse or Readback buffer"
        );
        if (placement.heap.bits != 0)
        {
            checkPlacement(
                checkedHeap(core, placement.heap), placement, requirements, PlacedResource{ desc.memory, false, hasUsage(desc.usage, BufferUsage::Sparse) }
            );
        }
        BufferRecord record;
        record.heap = placement.heap;
        record.heapOffset = placement.heap.bits != 0 ? placement.offset : 0;
        record.label = resolveLabel(desc.label, "rojorhi.buffer.unnamed");
        record.size = desc.size;
        record.initialBytes = initial.size();
        record.memory = desc.memory;
        record.usage = desc.usage;
        return record;
    }

    Result<Buffer> addBuffer(DeviceCore& core, BufferRecord record)
    {
        const Heap heap = record.heap;
        if (heap.bits != 0)
        {
            addPlacedResource(core, heap);
        }
        // The alias tracker and the validation tracker copy what they follow before the record moves into the pool.
        const uint64_t size = record.size;
        const uint64_t heapOffset = record.heapOffset;
        const bool sparse = (record.usage & BufferUsage::Sparse) != BufferUsage::None;
#ifndef NDEBUG
        const std::string label = record.label;
#endif
        const Buffer buffer = core.pool<Buffer>().allocate(std::move(record));
        if (buffer.bits == 0)
        {
            if (heap.bits != 0)
            {
                removePlacedResource(core, heap);
            }
            return std::unexpected(tableFull("buffer", core.pool<Buffer>().capacity()));
        }
        if (heap.bits != 0)
        {
            core.aliasing().placeBuffer(buffer, heap, heapOffset, size);
        }
        if (sparse)
        {
            core.aliasing().addSparse();
        }
#ifndef NDEBUG
        trackBuffer(core, buffer, label, size, heap, heapOffset, sparse);
#endif
        return buffer;
    }

    Result<Buffer> addFrameArenaPage(DeviceCore& core, BufferRecord record)
    {
        const Buffer page = core.pool<Buffer>().allocate(std::move(record));
        if (page.bits == 0)
        {
            return std::unexpected(tableFull("buffer", core.pool<Buffer>().capacity()));
        }
        return page;
    }

    void destroyBuffer(DeviceCore& core, Buffer buffer)
    {
        // A bad handle is left to the destroy below, which reports VU-rojo-core-0001 to 0003 and releases nothing.
        Heap heap = {};
        bool sparse = false;
        TileMap tiles;
        core.pool<Buffer>().update(buffer, [&](BufferRecord& record) {
            heap = record.heap;
            sparse = (record.usage & BufferUsage::Sparse) != BufferUsage::None;
            tiles = std::move(record.mapped);
        });
        core.destroy(buffer);
        forgetBuffer(core, buffer);
        // Destroying a sparse buffer unmaps its tiles at the call, so its heaps may be destroyed before the slot retires.
        releaseTiles(core, tiles);
        if (heap.bits != 0)
        {
            core.aliasing().unplace(heap, buffer.bits);
            removePlacedResource(core, heap);
        }
        if (sparse)
        {
            core.aliasing().removeSparse();
        }
    }

    BufferRecord& checkedBuffer(DeviceCore& core, Buffer buffer)
    {
        BufferRecord* record = core.pool<Buffer>().checked(buffer, false);
        ROJORHI_INTERNAL_ASSERT(record != nullptr, "a checked lookup that does not allow null returned null");
        return *record;
    }

    void checkAddrOffset([[maybe_unused]] uint64_t offset, [[maybe_unused]] uint64_t maxAddrOffset)
    {
        ROJORHI_VU(offset < maxAddrOffset, "VU-rojo-buffer-0011", "offset {} reaches maxAddrOffset {}", offset, maxAddrOffset);
    }

    void checkBufferAddress([[maybe_unused]] const BufferRecord& record, [[maybe_unused]] uint64_t offset, [[maybe_unused]] uint64_t maxAddrOffset)
    {
        ROJORHI_VU(offset < record.size, "VU-rojo-buffer-0012", "offset {} is not inside the buffer \"{}\" of {} bytes", offset, record.label, record.size);
        ROJORHI_VU(record.memory != Memory::Readback, "VU-rojo-buffer-0013", "the buffer \"{}\" is a Readback buffer and has no address", record.label);
        checkAddrOffset(offset, maxAddrOffset);
    }

    void checkCpuAccess([[maybe_unused]] const BufferRecord& record)
    {
        ROJORHI_VU(record.memory != Memory::Gpu, "VU-rojo-buffer-0014", "the buffer \"{}\" is a Gpu buffer and is not mapped", record.label);
    }

    void checkCopySource([[maybe_unused]] const BufferRecord& record)
    {
        ROJORHI_VU(
            record.memory == Memory::Gpu || record.memory == Memory::Upload,
            "VU-rojo-buffer-0002",
            "the buffer \"{}\" is the source of a copy but its memory is neither Gpu nor Upload",
            record.label
        );
    }

    void checkCopyDestination([[maybe_unused]] const BufferRecord& record)
    {
        ROJORHI_VU(
            record.memory == Memory::Gpu || record.memory == Memory::Readback,
            "VU-rojo-buffer-0001",
            "the buffer \"{}\" is the destination of a copy but its memory is neither Gpu nor Readback",
            record.label
        );
    }
} // namespace rojoRHI::core

namespace rojoRHI::core {
    HeapRecord prepareHeap(const HeapDesc& desc)
    {
        ROJORHI_VU(desc.size > 0, "VU-rojo-heap-0001", "a heap has size zero");
        HeapRecord record;
        record.label = resolveLabel(desc.label, "rojorhi.heap.unnamed");
        record.size = desc.size;
        record.memory = desc.memory;
        return record;
    }

    HeapRecord& checkedHeap(DeviceCore& core, Heap heap)
    {
        HeapRecord* record = core.pool<Heap>().checked(heap, false);
        ROJORHI_INTERNAL_ASSERT(record != nullptr, "a checked lookup that does not allow null returned null");
        return *record;
    }

    void checkBufferRequirementsQuery(const DeviceCore& core, const BufferDesc& desc)
    {
        checkBufferDesc(core, desc);
        ROJORHI_VU((desc.usage & BufferUsage::Sparse) == BufferUsage::None, "VU-rojo-heap-0002", "placement requirements are requested for a Sparse buffer");
    }

    void checkPlacement(
        [[maybe_unused]] const HeapRecord& heap,
        [[maybe_unused]] const Placement& placement,
        [[maybe_unused]] const PlacementRequirements& requirements,
        [[maybe_unused]] const PlacedResource& resource
    )
    {
        ROJORHI_INTERNAL_ASSERT(
            requirements.alignment != 0 && (requirements.alignment & (requirements.alignment - 1)) == 0, "the alignment of a placement is not a power of two"
        );
        ROJORHI_VU(
            placement.offset <= heap.size && requirements.size <= heap.size - placement.offset,
            "VU-rojo-heap-0003",
            "{} bytes at offset {} do not fit the heap \"{}\" of {} bytes",
            requirements.size,
            placement.offset,
            heap.label,
            heap.size
        );
        ROJORHI_VU(
            placement.offset % requirements.alignment == 0,
            "VU-rojo-heap-0004",
            "offset {} is not a multiple of the alignment {}",
            placement.offset,
            requirements.alignment
        );
        ROJORHI_VU(
            resource.memory == heap.memory && (!resource.texture || heap.memory == Memory::Gpu),
            "VU-rojo-heap-0005",
            "a {} is placed in the heap \"{}\" of another memory class",
            resource.texture ? "texture" : "buffer",
            heap.label
        );
        ROJORHI_VU(!resource.sparse, "VU-rojo-heap-0006", "a Sparse resource is placed in the heap \"{}\"", heap.label);
        ROJORHI_VU(!resource.transient, "VU-rojo-heap-0008", "a Transient texture is placed in the heap \"{}\"", heap.label);
    }

    void addPlacedResource(DeviceCore& core, Heap heap)
    {
        [[maybe_unused]] const LookupStatus status = core.pool<Heap>().update(heap, [](HeapRecord& record) { ++record.placedResources; });
        ROJORHI_INTERNAL_ASSERT(status == LookupStatus::Ok, "a resource is placed in a heap that is gone");
    }

    void removePlacedResource(DeviceCore& core, Heap heap)
    {
        // The heap may already be gone when its resource is destroyed after the heap was misused; that is VU-rojo-device-0008's.
        core.pool<Heap>().update(heap, [](HeapRecord& record) {
            ROJORHI_INTERNAL_ASSERT(record.placedResources > 0, "a heap counts fewer placed resources than it holds");
            --record.placedResources;
        });
    }

    void destroyHeap(DeviceCore& core, Heap heap)
    {
        // A null, stale or foreign handle reaches the destroy below, which reports VU-rojo-core-0001 to 0003.
        [[maybe_unused]] uint64_t placed = 0;
        [[maybe_unused]] uint64_t mapped = 0;
        [[maybe_unused]] std::string label;
        [[maybe_unused]] const LookupStatus status = core.pool<Heap>().update(heap, [&](HeapRecord& record) {
            placed = record.placedResources;
            mapped = record.mappedTiles;
            label = record.label;
        });
        ROJORHI_VU(
            status != LookupStatus::Ok || placed == 0, "VU-rojo-device-0008", "the heap \"{}\" is destroyed with {} placed resources alive", label, placed
        );
        ROJORHI_VU(
            status != LookupStatus::Ok || mapped == 0, "VU-rojo-device-0009", "the heap \"{}\" is destroyed with {} tiles still mapped from it", label, mapped
        );
        core.aliasing().forgetHeap(heap);
        forgetHeap(core, heap);
        core.destroy(heap);
    }
} // namespace rojoRHI::core

#ifndef NDEBUG
namespace rojoRHI::core {
    ResolvedAddr resolveAddr(DeviceCore& core, const CommandListCore& list, Addr addr)
    {
        if (addr.lo == 0 && addr.hi == 0)
        {
            return ResolvedAddr{};
        }
        const DecodedAddr decoded = decodeAddr(core, addr);
        const auto live = core.pool<Buffer>().liveAt(decoded.slot);
        ROJORHI_VU(
            live && decoded.offset < live->record->size,
            "VU-rojo-buffer-0009",
            "the address {{{:#x}, {:#x}}} does not name a byte inside a live buffer",
            addr.lo,
            addr.hi
        );
        if (!live)
        {
            return ResolvedAddr{};
        }
        // The claiming frame changes under the pool's lock when a list claims or adopts the page, so it is read under
        // that lock too.
        uint64_t arenaFrame = 0;
        core.pool<Buffer>().update(live->handle, [&](const BufferRecord& record) { arenaFrame = record.arenaFrame; });
        ROJORHI_VU(
            arenaFrame == 0 || arenaFrame == list.frame,
            "VU-rojo-buffer-0020",
            "the address {{{:#x}, {:#x}}} is frame data of another frame, used on the list \"{}\" of frame {}",
            addr.lo,
            addr.hi,
            list.label,
            list.frame
        );
        return ResolvedAddr{ live->handle, live->record, decoded.offset };
    }
} // namespace rojoRHI::core
#endif
