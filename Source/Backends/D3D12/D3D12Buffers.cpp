//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Buffers.cpp
/// @brief Implements the D3D12 buffer and heap entries, frame-arena pages, memory-kind heap mapping and address lowering.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Resources.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "Core/Memory.h"
#include "Core/Records.h"
#include "D3D12Common.h"
#include "D3D12Device.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace rojoRHI {
    namespace {
        constexpr std::string_view kArenaLabel = "rojorhi.frame-arena";

        struct NativeBufferDesc
        {
            uint64_t size = 0;
            Memory memory = Memory::Gpu;
            bool writable = false;      // Unordered access and a raw UAV.
            bool views = false;         // A Readback buffer takes none.
            bool sparse = false;        // A reserved resource whose tiles are mapped later.
            ID3D12Heap* heap = nullptr; // Null for a committed or reserved buffer.
            uint64_t offset = 0;
            std::string_view label;
        };

        // The width is rounded up to a multiple of 4 so the raw views cover every byte.
        D3D12_RESOURCE_DESC1 resourceDesc(uint64_t size, bool writable)
        {
            D3D12_RESOURCE_DESC1 desc = {};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            desc.Width = (size + 3) & ~uint64_t{ 3 };
            desc.Height = 1;
            desc.DepthOrArraySize = 1;
            desc.MipLevels = 1;
            desc.Format = DXGI_FORMAT_UNKNOWN;
            desc.SampleDesc.Count = 1;
            desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            desc.Flags = writable ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
            return desc;
        }

        D3D12_HEAP_PROPERTIES heapProperties(const DeviceImpl& impl, Memory memory)
        {
            D3D12_HEAP_PROPERTIES properties = {};
            properties.Type = d3d12::heapType(memory, impl.features.gpuUploadHeap);
            return properties;
        }

        // The runtime answers UINT64_MAX bytes for a description it refuses, which the core's checks rule out: it is
        // logged and aborts, in every build.
        PlacementRequirements bufferRequirements(const DeviceImpl& impl, const D3D12_RESOURCE_DESC1& desc)
        {
            const D3D12_RESOURCE_ALLOCATION_INFO info = impl.device()->GetResourceAllocationInfo3(0, 1, &desc, nullptr, nullptr, nullptr);
            if (info.SizeInBytes == UINT64_MAX)
            {
                ROJORHI_LOG_FATAL("ID3D12Device12::GetResourceAllocationInfo3 refused a buffer of {} bytes", desc.Width);
                std::abort();
            }
            return PlacementRequirements{ info.SizeInBytes, info.Alignment };
        }

        // An Upload buffer may have been written anywhere, a Readback buffer nowhere.
        void unmap(ID3D12Resource* resource, Memory memory)
        {
            const D3D12_RANGE none = { 0, 0 };
            resource->Unmap(0, memory == Memory::Readback ? &none : nullptr);
        }

        // The caller has cleared the payload's directory entry, if it was published.
        void discardPayload(DeviceImpl& impl, d3d12::BufferPayload* payload, Memory memory)
        {
            if (payload->viewCount > 0)
            {
                d3d12::releaseRawViews(impl, payload->viewIndex, payload->viewCount);
            }
            if (payload->host != nullptr)
            {
                unmap(payload->resource, memory);
            }
            payload->resource->Release();
            delete payload;
        }

        // On failure, returns the failing call's error with nothing left behind.
        Result<d3d12::BufferPayload*> createPayload(DeviceImpl& impl, const NativeBufferDesc& desc, std::span<const std::byte> initial)
        {
            const D3D12_RESOURCE_DESC1 native = resourceDesc(desc.size, desc.writable);
            d3d12::Com<ID3D12Resource> resource;
            if (desc.heap != nullptr)
            {
                const HRESULT created = impl.device()->CreatePlacedResource2(
                    desc.heap, desc.offset, &native, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, 0, nullptr, IID_PPV_ARGS(resource.put())
                );
                if (FAILED(created))
                {
                    const std::string what =
                        std::format("ID3D12Device10::CreatePlacedResource2 of buffer \"{}\" ({} bytes at heap offset {})", desc.label, desc.size, desc.offset);
                    return std::unexpected(d3d12::failure(impl, created, what));
                }
            }
            else if (desc.sparse)
            {
                Result<d3d12::Com<ID3D12Resource>> reserved = d3d12::createReservedBuffer(impl, native, desc.label);
                if (!reserved)
                {
                    return std::unexpected(std::move(reserved.error()));
                }
                resource = std::move(*reserved);
            }
            else
            {
                const D3D12_HEAP_PROPERTIES properties = heapProperties(impl, desc.memory);
                const HRESULT created = impl.device()->CreateCommittedResource3(
                    &properties, D3D12_HEAP_FLAG_NONE, &native, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(resource.put())
                );
                if (FAILED(created))
                {
                    const std::string what = std::format("ID3D12Device10::CreateCommittedResource3 of buffer \"{}\" ({} bytes)", desc.label, desc.size);
                    return std::unexpected(d3d12::failure(impl, created, what));
                }
            }
            d3d12::setName(resource.get(), desc.label);
            std::byte* host = nullptr;
            if (desc.memory != Memory::Gpu)
            {
                // An Upload buffer is only written by the CPU; a Readback buffer may be read anywhere.
                const D3D12_RANGE none = { 0, 0 };
                void* mapped = nullptr;
                const HRESULT result = resource->Map(0, desc.memory == Memory::Upload ? &none : nullptr, &mapped);
                core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
                if (FAILED(result))
                {
                    return std::unexpected(d3d12::failure(impl, result, std::format("ID3D12Resource::Map of buffer \"{}\"", desc.label)));
                }
                host = static_cast<std::byte*>(mapped);
            }
            if (!initial.empty())
            {
                // Readback buffers take no initial data, so it is Upload memory, written through the mapping, or Gpu memory.
                if (desc.memory == Memory::Upload)
                {
                    std::memcpy(host, initial.data(), initial.size());
                }
                else if (Result<void> uploaded = impl.stager.uploadBuffer(impl, resource.get(), initial); !uploaded)
                {
                    return std::unexpected(std::move(uploaded.error()));
                }
            }
            uint32_t viewIndex = 0;
            uint32_t viewCount = 0;
            if (desc.views)
            {
                const Result<uint32_t> views = d3d12::createRawViews(impl, resource.get(), native.Width, desc.writable);
                if (!views)
                {
                    if (host != nullptr)
                    {
                        unmap(resource.get(), desc.memory);
                    }
                    return std::unexpected(views.error());
                }
                viewIndex = *views;
                viewCount = desc.writable ? 2u : 1u;
            }
            const D3D12_GPU_VIRTUAL_ADDRESS base = resource->GetGPUVirtualAddress();
            auto* payload = new d3d12::BufferPayload{ resource.detach(), base, desc.size, 0, viewIndex, viewCount, host };
            core::DeviceCounts::add(impl.core.counts().cpuAllocations);
            return payload;
        }

        // Published before the handle is returned, so an address of the buffer decodes at once. A buffer with no raw
        // view is not published.
        void publish(DeviceImpl& impl, d3d12::BufferPayload* payload, Buffer buffer)
        {
            payload->bufferBits = buffer.bits;
            if (payload->viewCount > 0)
            {
                impl.directory.publish(payload->viewIndex, payload);
            }
        }

        const d3d12::BufferPayload& payloadOf(const core::BufferRecord& record)
        {
            return *static_cast<const d3d12::BufferPayload*>(record.native);
        }
    } // namespace

    namespace d3d12 {
        void retireBuffer(void* context, core::BufferRecord& record)
        {
            auto* payload = static_cast<BufferPayload*>(record.native);
            if (payload == nullptr)
            {
                return;
            }
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            // The entry goes before its views return to the allocator, so no later buffer's index finds this payload.
            if (payload->viewCount > 0)
            {
                impl.directory.clear(payload->viewIndex);
            }
            discardPayload(impl, payload, record.memory);
            record.native = nullptr;
        }

        void retireHeap(void*, core::HeapRecord& record)
        {
            auto* heap = static_cast<ID3D12Heap*>(record.native);
            if (heap == nullptr)
            {
                return;
            }
            heap->Release();
            record.native = nullptr;
        }

        Result<core::ArenaPage> createArenaPage(void* context, uint64_t size)
        {
            core::DeviceCore& core = *static_cast<core::DeviceCore*>(context);
            DeviceImpl& impl = *static_cast<DeviceImpl*>(core.retireHooks().context);
            const BufferDesc desc{ .size = size, .memory = Memory::Upload, .usage = BufferUsage::IndirectArgs, .label = kArenaLabel };
            core::BufferRecord record = core::prepareBuffer(core, desc, {}, {}, {});
            // The page's raw view is taken here, inside the arena's claim, the only point where the core locks in
            // Release recording (a DLSS upscale also takes the process-wide NGX lock across its evaluation, and native
            // validation may lock); only a claim that creates a page reaches here. The view allocator's lock, the
            // buffer pool's and the directory's are each released before the next is taken. The view allocator and the
            // directory are leaves, so the order stays acyclic (d3d12-backend.md, "Threading and lock order").
            const NativeBufferDesc native{ .size = size, .memory = Memory::Upload, .writable = false, .views = true, .label = record.label };
            Result<BufferPayload*> payload = createPayload(impl, native, {});
            if (!payload)
            {
                return std::unexpected(std::move(payload.error()));
            }
            record.native = *payload;
            Result<Buffer> page = core::addFrameArenaPage(core, std::move(record));
            if (!page)
            {
                discardPayload(impl, *payload, Memory::Upload);
                return std::unexpected(std::move(page.error()));
            }
            publish(impl, *payload, *page);
            // An address of frame data is the page's raw-view index and an offset, not a GPU address, so the page has none.
            return core::ArenaPage{ .buffer = *page, .host = (*payload)->host, .size = size, .address = 0 };
        }
    } // namespace d3d12

    Result<Buffer> Device::createBuffer(const BufferDesc& desc, std::span<const std::byte> initial, Placement placement) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const bool placed = placement.heap.bits != 0;
        const bool writable = (desc.usage & BufferUsage::ShaderWrite) != BufferUsage::None;
        PlacementRequirements requirements;
        if (placed)
        {
            // The runtime never sees a description the core rejects.
            core::checkBufferDesc(impl.core, desc);
            requirements = bufferRequirements(impl, resourceDesc(desc.size, writable));
        }
        core::BufferRecord record = core::prepareBuffer(impl.core, desc, initial, placement, requirements);
        const NativeBufferDesc native{
            .size = desc.size,
            .memory = desc.memory,
            .writable = writable,
            .views = desc.memory != Memory::Readback,
            .sparse = (desc.usage & BufferUsage::Sparse) != BufferUsage::None,
            .heap = placed ? static_cast<ID3D12Heap*>(core::checkedHeap(impl.core, placement.heap).native) : nullptr,
            .offset = placed ? placement.offset : 0,
            .label = record.label,
        };
        Result<d3d12::BufferPayload*> payload = createPayload(impl, native, initial);
        if (!payload)
        {
            return std::unexpected(std::move(payload.error()));
        }
        record.native = *payload;
        Result<Buffer> handle = core::addBuffer(impl.core, std::move(record));
        if (!handle)
        {
            discardPayload(impl, *payload, desc.memory);
            return handle;
        }
        // The pool's record owns the payload now; the retire hook frees it.
        publish(impl, *payload, *handle);
        return handle;
    }

    Result<Heap> Device::createHeap(const HeapDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::HeapRecord record = core::prepareHeap(desc);
        // A Gpu heap takes multisample textures, which need the larger alignment.
        const uint64_t alignment = desc.memory == Memory::Gpu ? D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT : D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        if (desc.size > UINT64_MAX - (alignment - 1))
        {
            return std::unexpected(Error{ ErrorCategory::OutOfMemory, std::format("no device memory for {} bytes of heap \"{}\"", desc.size, record.label) });
        }
        D3D12_HEAP_DESC native = {};
        native.SizeInBytes = (desc.size + alignment - 1) / alignment * alignment;
        native.Properties = heapProperties(impl, desc.memory);
        native.Alignment = alignment;
        native.Flags = D3D12_HEAP_FLAG_ALLOW_ALL_BUFFERS_AND_TEXTURES;
        d3d12::Com<ID3D12Heap> heap;
        const HRESULT created = impl.device()->CreateHeap(&native, IID_PPV_ARGS(heap.put()));
        if (FAILED(created))
        {
            const std::string what = std::format("ID3D12Device::CreateHeap of heap \"{}\" ({} bytes)", record.label, native.SizeInBytes);
            return std::unexpected(d3d12::failure(impl, created, what));
        }
        d3d12::setName(heap.get(), record.label);
        record.size = native.SizeInBytes;
        record.native = heap.get();
        const Heap handle = impl.core.pool<Heap>().allocate(std::move(record));
        if (handle.bits == 0)
        {
            // The record was not taken, so the heap's one reference is still `heap`'s and goes with it.
            return std::unexpected(core::tableFull("heap", impl.core.pool<Heap>().capacity()));
        }
        // The record owns the reference now; the heap's retirement releases it.
        (void)heap.detach();
        return handle;
    }

    PlacementRequirements Device::placementRequirements(const BufferDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::checkBufferRequirementsQuery(impl.core, desc);
        return bufferRequirements(impl, resourceDesc(desc.size, (desc.usage & BufferUsage::ShaderWrite) != BufferUsage::None));
    }

    Addr Device::address(Buffer buffer, uint64_t offset) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const core::BufferRecord& record = core::checkedBuffer(impl.core, buffer);
        core::checkBufferAddress(record, offset, d3d12::kMaxAddrOffset);
        return d3d12::encodeAddr(payloadOf(record), offset);
    }

    std::byte* Device::cpuPointer(Buffer buffer) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const core::BufferRecord& record = core::checkedBuffer(impl.core, buffer);
        core::checkCpuAccess(record);
        return payloadOf(record).host;
    }

    void Device::destroy(Buffer buffer) noexcept
    {
        core::destroyBuffer(DeviceImpl::of(*this).core, buffer);
    }

    void Device::destroy(Heap heap) noexcept
    {
        core::destroyHeap(DeviceImpl::of(*this).core, heap);
    }
} // namespace rojoRHI

namespace rojoRHI::d3d12 {
    D3D12_HEAP_TYPE heapType(Memory memory, bool gpuUploadHeap)
    {
        switch (memory)
        {
        case Memory::Gpu: return D3D12_HEAP_TYPE_DEFAULT;
        case Memory::Upload: return gpuUploadHeap ? D3D12_HEAP_TYPE_GPU_UPLOAD : D3D12_HEAP_TYPE_UPLOAD;
        case Memory::Readback: return D3D12_HEAP_TYPE_READBACK;
        }
        return D3D12_HEAP_TYPE_DEFAULT;
    }
} // namespace rojoRHI::d3d12

namespace rojoRHI {
    // The D3D12 encoding of an Addr is defined here, in the inline helpers of D3D12Resources.h, and in the D3D12 branch
    // of the shader module alone: `lo` is the view-heap index of the buffer's raw SRV, whose raw UAV, when it has one,
    // sits at `lo + 1`, and `hi` is the byte offset into the buffer. No other file of the backend encodes or offsets an
    // address; the indirect entries of D3D12Draws.cpp read its two words directly, `lo` to find the argument buffer and
    // `hi` as the offset `ExecuteIndirect` takes.
    namespace d3d12 {
        Addr encodeAddr(const BufferPayload& payload, uint64_t offset)
        {
            ROJORHI_INTERNAL_ASSERT(payload.viewCount > 0, "an address of a buffer with no raw view");
            ROJORHI_INTERNAL_ASSERT(offset < kMaxAddrOffset, "an address offset past maxAddrOffset");
            return encodeAddr(payload.viewIndex, offset);
        }

        void HeapDirectory::create(uint32_t capacity)
        {
            m_table = std::make_unique<core::NativeTable>(capacity);
        }

        void HeapDirectory::publish(uint32_t index, const BufferPayload* payload)
        {
            std::lock_guard lock(m_mutex);
            // The table stores untyped pointers; `find` hands the payload back as const.
            m_table->publish(index, const_cast<BufferPayload*>(payload));
        }

        void HeapDirectory::clear(uint32_t index)
        {
            std::lock_guard lock(m_mutex);
            m_table->publish(index, nullptr);
        }

        const BufferPayload* HeapDirectory::find(uint32_t index) const
        {
            // The table wraps an index past its directory, so an index past the heap is refused here instead.
            return index < m_table->capacity() ? static_cast<const BufferPayload*>(m_table->load(index)) : nullptr;
        }

        D3D12_GPU_VIRTUAL_ADDRESS rootAddress(const HeapDirectory& directory, Addr addr)
        {
            const BufferPayload* payload = directory.find(addr.lo);
            return payload == nullptr ? 0 : payload->base + addr.hi;
        }
    } // namespace d3d12

    namespace core {
        DecodedAddr decodeAddr(DeviceCore& core, Addr addr)
        {
            const DeviceImpl& impl = *static_cast<const DeviceImpl*>(core.retireHooks().context);
            const d3d12::BufferPayload* payload = impl.directory.find(addr.lo);
            if (payload == nullptr)
            {
                // Slot 0 names no buffer, so resolveAddr reports an address outside every live buffer.
                return DecodedAddr{ 0, 0 };
            }
            Buffer buffer;
            buffer.bits = payload->bufferBits;
            return DecodedAddr{ HandlePool<Buffer, BufferRecord>::slotIndex(buffer), addr.hi };
        }
    } // namespace core

    Addr operator+(Addr base, uint64_t offset) noexcept
    {
        // The byte offset lives in `hi`; the offset is checked alone first so the sum cannot wrap.
        core::checkAddrOffset(offset, d3d12::kMaxAddrOffset);
        const uint64_t sum = static_cast<uint64_t>(base.hi) + offset;
        core::checkAddrOffset(sum, d3d12::kMaxAddrOffset);
        return Addr{ base.lo, static_cast<uint32_t>(sum) };
    }
} // namespace rojoRHI
