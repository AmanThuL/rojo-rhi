//----------------------------------------------------------------------------------------------------------------------
/// @file NativeHandles.cpp
/// @brief Implements the read-only native lookups the benchmark harness's correctness recorder reads.
//----------------------------------------------------------------------------------------------------------------------
#include "NativeHandles.h"

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/FrameArena.h"
#include "Core/HandlePool.h"
#include "D3D12Addr.h"
#include "D3D12Common.h"
#include "D3D12Device.h"
#include "D3D12ListState.h"
#include "D3D12SubmitTiming.h"
#include "D3D12Textures.h"

#include <memory>
#include <vector>

namespace rojoRHI::d3d12 {
    namespace {
        // The record's native object, or null for a handle that is null, destroyed or of another type.
        template<typename Handle> void* liveNative(Device device, Handle handle)
        {
            const auto found = DeviceImpl::of(device).core.pool<Handle>().lookup(handle);
            return found.status == core::LookupStatus::Ok ? found.record->native : nullptr;
        }
    } // namespace

    ID3D12Resource* nativeBuffer(Device device, Buffer buffer)
    {
        const auto* payload = static_cast<const BufferPayload*>(liveNative(device, buffer));
        return payload != nullptr ? payload->resource : nullptr;
    }

    ID3D12Resource* nativeTexture(Device device, Texture texture)
    {
        const auto* payload = static_cast<const TexturePayload*>(liveNative(device, texture));
        return payload != nullptr ? payload->resource : nullptr;
    }

    ID3D12Heap* nativeHeap(Device device, Heap heap)
    {
        return static_cast<ID3D12Heap*>(liveNative(device, heap));
    }

    ID3D12CommandQueue* nativeQueue(Device device, QueueType type)
    {
        return DeviceImpl::of(device).queues[static_cast<size_t>(type)].native.get();
    }

    std::vector<ID3D12Resource*> nativeOwnBuffers(Device device, OwnBufferRole role)
    {
        DeviceImpl& impl = DeviceImpl::of(device);
        std::vector<ID3D12Resource*> found;
        if (role == OwnBufferRole::ArenaPage)
        {
            for (const Buffer page : impl.core.arena().pageBuffers())
            {
                if (ID3D12Resource* resource = nativeBuffer(device, page))
                {
                    found.push_back(resource);
                }
            }
            return found;
        }
        // The submission timestamps of every attachment the device keeps, then each list's scope timestamps.
        for (const QueueImpl& queue : impl.queues)
        {
            for (const std::unique_ptr<SubmitTimingState>& timing : queue.timings)
            {
                if (timing->readback)
                {
                    found.push_back(timing->readback.get());
                }
            }
        }
        for (const CommandListImpl* list : impl.lists.all())
        {
            for (const ListTimestamps::Heap& heap : list->state.timestamps.heaps)
            {
                if (heap.readback)
                {
                    found.push_back(heap.readback.get());
                }
            }
        }
        return found;
    }

    std::vector<ID3D12GraphicsCommandList*> nativeCommandLists(Device device)
    {
        std::vector<ID3D12GraphicsCommandList*> found;
        for (const CommandListImpl* list : DeviceImpl::of(device).lists.all())
        {
            found.push_back(list->state.list.get());
        }
        return found;
    }
} // namespace rojoRHI::d3d12
