//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanLists.cpp
/// @brief Implements the Vulkan command list pools, which grow when a frame slot runs out, and command list acquisition; `VulkanRecording.h` declares them.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanRecording.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"
#include "VulkanResources.h"

#include <array>
#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace rojoRHI {
    namespace {
        template<typename T> uint64_t handleBits(T handle)
        {
            return reinterpret_cast<uint64_t>(handle);
        }
    } // namespace

    namespace vulkan {
        namespace {
            constexpr std::array<std::string_view, 3> kTypeNames = { "graphics", "compute", "copy" };

            void createNative(DeviceImpl& impl, CommandListImpl& list, uint32_t slot, QueueType type, uint32_t ordinal)
            {
                const QueueImpl& queue = impl.queues[static_cast<size_t>(type)];
                const std::string name = std::format("rojorhi.list.{}.{}.{}", slot, kTypeNames[static_cast<size_t>(type)], ordinal);
                ListNative& native = list.native;
                native.device = &impl;
                VkCommandPoolCreateInfo pool{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
                pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
                pool.queueFamilyIndex = queue.slot.family;
                requireSuccess(impl.vkd.vkCreateCommandPool(impl.device, &pool, nullptr, &native.pool), "vkCreateCommandPool for {}", name);
                core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
                setName(impl.vki, impl.device, VK_OBJECT_TYPE_COMMAND_POOL, handleBits(native.pool), name);
                VkCommandBufferAllocateInfo allocate{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
                allocate.commandPool = native.pool;
                allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                allocate.commandBufferCount = 1;
                requireSuccess(impl.vkd.vkAllocateCommandBuffers(impl.device, &allocate, &native.commands), "vkAllocateCommandBuffers for {}", name);
                core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
                setName(impl.vki, impl.device, VK_OBJECT_TYPE_COMMAND_BUFFER, handleBits(native.commands), name);
                native.type = type;
                native.slot = slot;
                native.ordinal = ordinal;
                native.familyFlags = queue.slot.familyFlags;
                native.name = name;
                native.label = name;
            }
        } // namespace

        CommandListImpl& ListPools::acquire(DeviceImpl& impl, uint32_t slot, QueueType type)
        {
            ROJORHI_INTERNAL_ASSERT(slot < m_slots.size(), "a frame slot beyond the three a device may use has no list pool");
            const size_t index = static_cast<size_t>(type);
            ROJORHI_INTERNAL_ASSERT(index < m_slots[slot].size(), "a QueueType outside the enumerators has no list pool");
            ListPool& pool = m_slots[slot][index];
            std::lock_guard lock(pool.mutex);
            if (pool.used == pool.lists.size())
            {
                auto created = std::make_unique<CommandListImpl>();
                core::DeviceCounts::add(impl.core.counts().cpuAllocations);
                createNative(impl, *created, slot, type, static_cast<uint32_t>(pool.lists.size()));
                pool.lists.push_back(std::move(created));
            }
            return *pool.lists[pool.used++];
        }

        void ListPools::reset(DeviceImpl& impl, uint32_t slot)
        {
            ROJORHI_INTERNAL_ASSERT(slot < m_slots.size(), "a frame slot beyond the three a device may use has no list pool");
            for (ListPool& pool : m_slots[slot])
            {
                std::lock_guard lock(pool.mutex);
                // The frame wait before the slot's reuse proved every list the slot handed out complete on the GPU, the
                // compute and copy lists the frame joined included (VU-rojo-device-0006).
                for (size_t i = 0; i < pool.used; ++i)
                {
                    ListNative& native = pool.lists[i]->native;
                    requireSuccess(impl.vkd.vkResetCommandPool(impl.device, native.pool, 0), "vkResetCommandPool at the reuse of a frame slot");
#if defined(ROJORHI_VULKAN_SETS)
                    native.colorReadSets.reset(impl);
#endif
                    native.swapchainBarrierStages = 0;
                    core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
                }
                pool.used = 0;
            }
        }

        void ListPools::destroyAll(DeviceImpl& impl)
        {
            for (std::array<ListPool, 3>& slot : m_slots)
            {
                for (ListPool& pool : slot)
                {
                    std::lock_guard lock(pool.mutex);
                    for (const std::unique_ptr<CommandListImpl>& list : pool.lists)
                    {
                        // Destroying the pool frees its command buffer.
                        impl.vkd.vkDestroyCommandPool(impl.device, list->native.pool, nullptr);
                        list->native.timestamps.destroy(impl);
#if defined(ROJORHI_VULKAN_SETS)
                        list->native.colorReadSets.destroy(impl);
#endif
                    }
                    pool.lists.clear();
                    pool.used = 0;
                }
            }
        }

        CommandListImpl& ListPools::at(uint32_t slot, QueueType type, uint32_t ordinal)
        {
            ROJORHI_INTERNAL_ASSERT(slot < m_slots.size(), "a frame slot beyond the three a device may use has no list pool");
            const size_t index = static_cast<size_t>(type);
            ROJORHI_INTERNAL_ASSERT(index < m_slots[slot].size(), "a QueueType outside the enumerators has no list pool");
            ListPool& pool = m_slots[slot][index];
            std::lock_guard lock(pool.mutex);
            ROJORHI_INTERNAL_ASSERT(ordinal < pool.lists.size(), "a list ordinal its frame slot's pool never made");
            return *pool.lists[ordinal];
        }

        std::vector<const CommandListImpl*> ListPools::all()
        {
            std::vector<const CommandListImpl*> found;
            for (auto& slot : m_slots)
            {
                for (ListPool& pool : slot)
                {
                    const std::lock_guard lock(pool.mutex);
                    for (const auto& list : pool.lists)
                    {
                        found.push_back(list.get());
                    }
                }
            }
            return found;
        }

        DeviceImpl& deviceOf(const CommandListImpl& list)
        {
            return *list.native.device;
        }

        VkDeviceAddress addressIn(const core::CommandListCore& list, Buffer buffer, uint64_t offset)
        {
            // The payload is fixed from creation to retirement, so it is read with acquire loads and no lock.
            return bufferPayload(*list.device, buffer)->address + offset;
        }
    } // namespace vulkan

    CommandListImpl& CommandListImpl::of(CommandList list)
    {
        core::checkObject(list.m_impl, "CommandList");
        return *list.m_impl;
    }

    CommandList CommandListImpl::wrap(CommandListImpl* impl)
    {
        CommandList list;
        list.m_impl = impl;
        return list;
    }

    CommandList Device::acquireCommandList(QueueType type, std::string_view label) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::checkAcquire(impl.core);
        const uint32_t slot = static_cast<uint32_t>(impl.core.frameNumber() % impl.core.framesInFlight());
        CommandListImpl& list = impl.lists.acquire(impl, slot, type);
        core::beginList(list.core, impl.core, type, label);
        vulkan::ListNative& native = list.native;
        // The pool is the list's own and was reset when the slot was reused, so no other list records into it.
        VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vulkan::requireSuccess(impl.vkd.vkBeginCommandBuffer(native.commands, &begin), "vkBeginCommandBuffer in Device::acquireCommandList");
        core::noteNativeCall(list.core);
        vulkan::beginSubmitTiming(list);
        native.timestamps.reset(impl);
        native.bound = {};
        native.indexBuffer = {};
        native.indexType = IndexType::UInt16;
        native.pushedRoot = 0;
        native.pushedDrawRecord = 0;
        native.pushedDrawStride = 0;
        native.pushed = false;
        native.swapchainBarrierStages = 0;
#if defined(ROJORHI_VULKAN_SETS)
        native.passColorReadSet = VK_NULL_HANDLE;
        native.passColorReadSetBound = false;
        native.descriptorWrites = 0;
#endif
        // A `Copy` list dispatches and draws nothing, so it binds no heap.
        if (type != QueueType::Copy)
        {
#if defined(ROJORHI_VULKAN_SETS)
            vulkan::bindGlobalSet(impl, list, type);
#else
            vulkan::bindDescriptorHeaps(impl, list);
#endif
        }
        // The command buffer keeps its name across recordings, so a list acquired again with the same label sends none.
        if (native.label != list.core.label && impl.vki.vkSetDebugUtilsObjectNameEXT != nullptr)
        {
            vulkan::setName(impl.vki, impl.device, VK_OBJECT_TYPE_COMMAND_BUFFER, handleBits(native.commands), list.core.label);
            core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
            native.label = list.core.label;
        }
        return CommandListImpl::wrap(&list);
    }
} // namespace rojoRHI
