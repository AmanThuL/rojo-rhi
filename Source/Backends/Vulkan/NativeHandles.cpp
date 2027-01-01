//----------------------------------------------------------------------------------------------------------------------
/// @file NativeHandles.cpp
/// @brief Implements the Vulkan backend's read-only native lookups.
//----------------------------------------------------------------------------------------------------------------------
#include "NativeHandles.h"

#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "VulkanDevice.h"
#include "VulkanResources.h"

#include <cstring>
#include <mutex>
#include <utility>

namespace rojoRHI::vulkan {
    namespace {
        // Read the payload before releasing the pool lock. The callback leaves the record untouched.
        template<typename Payload, typename Handle, typename Read> auto readLive(DeviceImpl& impl, Handle handle, Read read)
        {
            decltype(read(std::declval<const Payload&>())) native = VK_NULL_HANDLE;
            impl.core.pool<Handle>().update(handle, [&](const auto& record) {
                if (const auto* payload = static_cast<const Payload*>(record.native))
                {
                    native = read(*payload);
                }
            });
            return native;
        }

        NativeBufferInfo describeBuffer(const DeviceImpl& impl, const NativeBuffer& buffer, VkBufferUsageFlags2 extraUsage = 0)
        {
            return { buffer.buffer,
                     VkBufferUsageFlags2{ bufferCreateInfo(buffer.size).usage } | extraUsage,
                     impl.memory.properties().memoryTypes[buffer.memory.type].propertyFlags,
                     buffer.size
#if defined(ROJORHI_VULKAN_SETS)
                     ,
                     buffer.offset
#endif
            };
        }
    } // namespace

    VkBuffer nativeBuffer(Device device, Buffer buffer, NativeBufferInfo* info)
    {
        DeviceImpl& impl = DeviceImpl::of(device);
        return readLive<NativeBuffer>(impl, buffer, [&](const NativeBuffer& payload) {
            if (info != nullptr)
            {
                *info = describeBuffer(impl, payload);
            }
            return payload.buffer;
        });
    }

    VkImage nativeTexture(Device device, Texture texture, NativeTextureInfo* info)
    {
        DeviceImpl& impl = DeviceImpl::of(device);
        VkImage image = VK_NULL_HANDLE;
        impl.core.pool<Texture>().update(texture, [&](const core::TextureRecord& record) {
            const auto* payload = static_cast<const NativeTexture*>(record.native);
            if (payload == nullptr)
            {
                return;
            }
            image = payload->image;
            if (info != nullptr && !payload->swapchainImage)
            {
                const TextureDesc desc{ .type = record.type,
                                        .format = record.format,
                                        .extent = record.extent,
                                        .mips = record.mips,
                                        .layers = record.layers,
                                        .samples = record.samples,
                                        .usage = record.usage };
                VkImageViewUsageCreateInfo viewUsage;
                const VkImageViewCreateInfo view = attachmentViewInfo(*payload, 0, 0, payload->aspect, viewUsage);
                *info = { imageCreateDesc(desc).info,
                          impl.memory.properties().memoryTypes[payload->memory.type].propertyFlags,
                          payload->memory.size,
                          payload->attachmentViewCount,
                          view.viewType,
                          payload->aspect };
            }
        });
        return image;
    }

    VkDeviceMemory nativeHeap(Device device, Heap heap)
    {
        return readLive<HeapPayload>(DeviceImpl::of(device), heap, [](const HeapPayload& payload) { return payload.memory.memory; });
    }

    VkQueue nativeQueue(Device device, QueueType type, NativeQueueInfo* info)
    {
        const DeviceImpl& impl = DeviceImpl::of(device);
        const size_t index = static_cast<size_t>(type);
        if (index >= impl.queues.size())
        {
            return VK_NULL_HANDLE;
        }
        const QueueImpl& queue = impl.queues[index];
        if (info != nullptr)
        {
            *info = { queue.slot.family, queue.slot.index, queue.slot.familyFlags };
        }
        return queue.native;
    }

    VkSemaphore nativeFrameSemaphore(Device device)
    {
        return DeviceImpl::of(device).frames.semaphore();
    }

    std::vector<NativeBufferInfo> nativeOwnBuffers(Device device, OwnBufferRole role)
    {
        DeviceImpl& impl = DeviceImpl::of(device);
        switch (role)
        {
        case OwnBufferRole::ArenaPage: {
            std::vector<NativeBufferInfo> found;
            for (const Buffer page : impl.core.arena().pageBuffers())
            {
                NativeBufferInfo info;
                if (nativeBuffer(device, page, &info) != VK_NULL_HANDLE)
                {
                    found.push_back(info);
                }
            }
            return found;
        }
#if defined(ROJORHI_VULKAN_SETS)
        // A `sets` build's descriptors are in a set, not in buffers.
        case OwnBufferRole::ResourceHeap:
        case OwnBufferRole::SamplerHeap: return {};
#else
        case OwnBufferRole::ResourceHeap: return { describeBuffer(impl, impl.heaps.resource, VK_BUFFER_USAGE_2_DESCRIPTOR_HEAP_BIT_EXT) };
        case OwnBufferRole::SamplerHeap: return { describeBuffer(impl, impl.heaps.sampler, VK_BUFFER_USAGE_2_DESCRIPTOR_HEAP_BIT_EXT) };
#endif
        case OwnBufferRole::ZeroRecord: return { describeBuffer(impl, impl.zeroRecord) };
        }
        return {};
    }

    std::vector<NativeTimestampPool> nativeTimestampPools(Device device, TimestampPoolRole role)
    {
        DeviceImpl& impl = DeviceImpl::of(device);
        std::vector<NativeTimestampPool> found;
        if (role == TimestampPoolRole::Scope)
        {
            for (const CommandListImpl* list : impl.lists.all())
            {
                const uint32_t count = list->native.timestamps.poolQueries();
                for (const VkQueryPool pool : list->native.timestamps.pools)
                {
                    found.push_back({ pool, count });
                }
            }
            return found;
        }
        for (const QueueImpl& queue : impl.queues)
        {
            for (const auto& timing : queue.timings)
            {
                const std::lock_guard lock(timing->queryBlocksMutex);
                for (const auto& block : timing->queryBlocks)
                {
                    found.push_back({ block->pool, SubmitTimingState::kPairs * 2 });
                }
            }
        }
        return found;
    }

    std::vector<NativeCommandList> nativeCommandLists(Device device)
    {
        std::vector<NativeCommandList> found;
        for (const CommandListImpl* list : DeviceImpl::of(device).lists.all())
        {
            found.push_back({ list->native.commands, list->native.type });
        }
        return found;
    }

    std::optional<std::array<uint8_t, 8>> deviceLuid(Device device)
    {
        const DeviceImpl& impl = DeviceImpl::of(device);
        VkPhysicalDeviceIDProperties id{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
        VkPhysicalDeviceProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id };
        impl.vki.vkGetPhysicalDeviceProperties2(impl.physical, &properties);
        if (id.deviceLUIDValid != VK_TRUE)
        {
            return std::nullopt;
        }
        static_assert(VK_LUID_SIZE == 8);
        std::array<uint8_t, 8> luid{};
        std::memcpy(luid.data(), id.deviceLUID, luid.size());
        return luid;
    }
} // namespace rojoRHI::vulkan
