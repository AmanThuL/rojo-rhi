//----------------------------------------------------------------------------------------------------------------------
/// @file Memory.h
/// @brief Declares the checks of the buffer, heap, placement and sparse rules, the tile shape queries and mapping operations, and the resolution of an address.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "Core/Records.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

namespace rojoRHI::core {
    // The one site of the description rules that creation and the placement query share.
    void checkBufferDesc(const DeviceCore& core, const BufferDesc& desc);

    // A placed buffer's heap and placement are checked against `requirements`, which the backend computes only then.
    BufferRecord prepareBuffer(
        DeviceCore& core, const BufferDesc& desc, std::span<const std::byte> initial, const Placement& placement, const PlacementRequirements& requirements
    );

    // A full native table is `OutOfMemory`, with nothing counted or tracked, and the caller keeps `record.native`.
    Result<Buffer> addBuffer(DeviceCore& core, BufferRecord record);

    // The tracker does not follow a page: the CPU writes frame data and the GPU only reads it within its frame. On
    // `OutOfMemory` the caller keeps `record.native`.
    Result<Buffer> addFrameArenaPage(DeviceCore& core, BufferRecord record);

    void destroyBuffer(DeviceCore& core, Buffer buffer);

    void checkBufferAddress(uint64_t size, Memory memory, std::string_view label, uint64_t offset, uint64_t maxAddrOffset);

    void checkCpuAccess(Memory memory, std::string_view label);

    // `read` copies the backend's address payload under the buffer pool's lock and applies no offset; the checks run after
    // the lock is released, since a failing one calls the message callback. Nothing only for a handle that is not live,
    // which only a Release build reaches.
    template<typename Read>
    auto readBufferAddress(DeviceCore& core, Buffer buffer, [[maybe_unused]] uint64_t offset, [[maybe_unused]] uint64_t maxAddrOffset, Read&& read)
    {
        using RawResult = std::invoke_result_t<Read&, const BufferRecord&>;
        using Value = std::remove_cv_t<RawResult>;
        static_assert(!std::is_reference_v<RawResult> && !std::is_pointer_v<Value>, "a buffer address read must copy a value out of the record");
        struct Snapshot
        {
            bool live = false;
            Value value = {};
#ifndef NDEBUG
            uint64_t size = 0;
            Memory memory = Memory::Gpu;
            std::string label;
#endif
        };
        const Snapshot snapshot = core.pool<Buffer>().checkedRead(buffer, Snapshot{}, [&](const BufferRecord& record) {
            Snapshot copy;
            copy.live = true;
#ifndef NDEBUG
            copy.size = record.size;
            copy.memory = record.memory;
            copy.label = record.label;
#endif
            copy.value = read(record);
            return copy;
        });
#ifndef NDEBUG
        checkBufferAddress(snapshot.size, snapshot.memory, snapshot.label, offset, maxAddrOffset);
#endif
        return snapshot.live ? std::optional<Value>(snapshot.value) : std::nullopt;
    }

    // Reads the mapped pointer under the buffer pool's lock only for CPU-visible memory, then runs the check after
    // releasing the lock. Returns nullptr in Release when the handle is not live.
    template<typename Read> std::byte* readBufferCpuPointer(DeviceCore& core, Buffer buffer, Read&& read)
    {
        static_assert(std::is_same_v<std::invoke_result_t<Read&, const BufferRecord&>, std::byte*>, "a CPU pointer read must return std::byte*");
        struct Snapshot
        {
            std::byte* pointer = nullptr;
#ifndef NDEBUG
            Memory memory = Memory::Gpu;
            std::string label;
#endif
        };
        const Snapshot snapshot = core.pool<Buffer>().checkedRead(buffer, Snapshot{}, [&](const BufferRecord& record) {
            Snapshot copy;
#ifndef NDEBUG
            copy.memory = record.memory;
            copy.label = record.label;
#endif
            if (record.memory != Memory::Gpu)
            {
                copy.pointer = read(record);
            }
            return copy;
        });
#ifndef NDEBUG
        checkCpuAccess(snapshot.memory, snapshot.label);
#endif
        return snapshot.pointer;
    }

    void checkCopySource(const BufferRecord& record);

    void checkCopyDestination(const BufferRecord& record);

    void checkAddrOffset(uint64_t offset, uint64_t maxAddrOffset);
} // namespace rojoRHI::core

namespace rojoRHI::core {
    struct PlacedResource
    {
        Memory memory = Memory::Gpu; // Always Gpu for a texture.
        bool texture = false;
        bool sparse = false;
        bool transient = false;
    };

    HeapRecord prepareHeap(const HeapDesc& desc);

    HeapRecord& checkedHeap(DeviceCore& core, Heap heap);

    void checkBufferRequirementsQuery(const DeviceCore& core, const BufferDesc& desc);

    // The one site of the placement rules, shared by buffers and textures. `placement.heap` is not null.
    void checkPlacement(const HeapRecord& heap, const Placement& placement, const PlacementRequirements& requirements, const PlacedResource& resource);

    void addPlacedResource(DeviceCore& core, Heap heap);

    void removePlacedResource(DeviceCore& core, Heap heap);

    void destroyHeap(DeviceCore& core, Heap heap);
} // namespace rojoRHI::core

namespace rojoRHI::core {
    struct DecodedAddr
    {
        uint32_t slot;
        uint64_t offset;
    };

    // Each backend defines it, as it does `coreOf`. An address outside every live buffer decodes to slot 0, which names no
    // buffer. An address carries no generation: one into a destroyed buffer whose slot was reused resolves to the new buffer.
    DecodedAddr decodeAddr(DeviceCore& core, Addr addr);

    struct ResolvedAddr
    {
        Buffer buffer = {};
        const BufferRecord* record = nullptr;
        uint64_t offset = 0;
    };

#ifndef NDEBUG
    // The one site of VU-rojo-buffer-0009 and VU-rojo-buffer-0020; a null address resolves to a null buffer unchecked. It takes
    // the buffer pool's lock, which Release recording takes only when a page claim creates a page, so it exists in
    // Debug builds only and a Release build cannot call it. VU-rojo-buffer-0020 misses an address into a page a later
    // frame claimed again, and any address reached through root data, memory or a shader.
    ResolvedAddr resolveAddr(DeviceCore& core, const CommandListCore& list, Addr addr);
#endif
} // namespace rojoRHI::core

namespace rojoRHI::core {
    // Chapter 13's fixed tile for Metal 4 and D3D12, for every sparse resource.
    inline constexpr uint32_t kTileBytes = 65536;

    // Unchecked; `tileShape` is the checked entry. `record.tiles` when the backend measured one at creation, otherwise
    // computed from the extents registered with `DeviceCore::setTileExtents`.
    TileShape textureTileShape(const DeviceCore& core, const TextureRecord& record);

    TileShape bufferTileShape();

    TileShape tileShape(DeviceCore& core, Texture texture);

    TileShape tileShape(DeviceCore& core, Buffer buffer);

    // Debug checks every element first, each reporting its own rule; a validating device's tracker then judges the
    // changes against other queues (VU-rojo-sparse-0013). It counts no native call; the backend counts its own.
    void mapTiles(DeviceCore& core, QueueType queue, std::span<const TileMapping> mappings);

    void releaseTiles(DeviceCore& core, const TileMap& tiles);
} // namespace rojoRHI::core
