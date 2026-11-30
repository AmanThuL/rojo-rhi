//----------------------------------------------------------------------------------------------------------------------
/// @file NativeHandles.cpp
/// @brief Implements the read-only native lookups the benchmark harness's correctness recorder reads.
//----------------------------------------------------------------------------------------------------------------------
#include "NativeHandles.h"

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/FrameArena.h"
#include "Core/HandlePool.h"
#include "Metal4Buffers.h"
#include "Metal4Device.h"
#include "Metal4Icb.h"
#include "Metal4Timestamps.h"

#include <Metal/Metal.hpp>

#include <memory>
#include <mutex>
#include <vector>

namespace rojoRHI::metal4 {
    namespace {
        // The record's native object, or null for a handle that is null, destroyed or of another type.
        template<typename Handle> void* liveNative(Device device, Handle handle)
        {
            const auto found = DeviceImpl::of(device).core.pool<Handle>().lookup(handle);
            return found.status == core::LookupStatus::Ok ? found.record->native : nullptr;
        }
    } // namespace

    MTL::Buffer* nativeBuffer(Device device, Buffer buffer)
    {
        const auto* payload = static_cast<const BufferPayload*>(liveNative(device, buffer));
        return payload != nullptr ? payload->buffer : nullptr;
    }

    MTL::Texture* nativeTexture(Device device, Texture texture)
    {
        return static_cast<MTL::Texture*>(liveNative(device, texture));
    }

    MTL::Heap* nativeHeap(Device device, Heap heap)
    {
        return static_cast<MTL::Heap*>(liveNative(device, heap));
    }

    MTL4::CommandQueue* nativeQueue(Device device, QueueType type)
    {
        return DeviceImpl::of(device).queues[static_cast<size_t>(type)].native;
    }

    std::vector<MTL::Buffer*> nativeArenaPages(Device device)
    {
        std::vector<MTL::Buffer*> found;
        for (const Buffer page : DeviceImpl::of(device).core.arena().pageBuffers())
        {
            if (MTL::Buffer* buffer = nativeBuffer(device, page))
            {
                found.push_back(buffer);
            }
        }
        return found;
    }

    std::vector<MTL4::CounterHeap*> nativeTimestampHeaps(Device device)
    {
        const Timestamps& timestamps = DeviceImpl::of(device).timestamps;
        std::vector<MTL4::CounterHeap*> found;
        for (uint32_t slot = 0; slot < Timestamps::kSlots; ++slot)
        {
            for (uint32_t number = 0; number < Timestamps::kSlotHeaps; ++number)
            {
                if (MTL4::CounterHeap* heap = timestamps.heap(slot, number))
                {
                    found.push_back(heap);
                }
            }
        }
        return found;
    }

    std::vector<MTL4::CommandBuffer*> nativeCommandLists(Device device)
    {
        std::vector<MTL4::CommandBuffer*> found;
        for (ListPool& pool : DeviceImpl::of(device).listPools)
        {
            const std::lock_guard lock(pool.mutex);
            for (const std::unique_ptr<CommandListImpl>& list : pool.lists)
            {
                found.push_back(list->state.commandBuffer);
            }
        }
        return found;
    }

    std::vector<const MTL::IndirectCommandBuffer*> nativeIndirectCommandBuffers(Device device)
    {
        std::vector<const MTL::IndirectCommandBuffer*> found;
        for (ListPool& pool : DeviceImpl::of(device).listPools)
        {
            const std::lock_guard lock(pool.mutex);
            for (const std::unique_ptr<CommandListImpl>& list : pool.lists)
            {
                const IcbPool& icbs = list->draw.icbs;
                for (size_t kind = 0; kind < kIcbKinds; ++kind)
                {
                    for (size_t index = 0; index < icbs.slots(static_cast<IcbKind>(kind)); ++index)
                    {
                        found.push_back(icbs.buffer(static_cast<IcbKind>(kind), index));
                    }
                }
            }
        }
        return found;
    }
} // namespace rojoRHI::metal4
