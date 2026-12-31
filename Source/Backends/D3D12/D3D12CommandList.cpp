//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12CommandList.cpp
/// @brief Implements D3D12 command list acquisition, `end`, frame data, lazy root and declared accesses, list pools and state restore after vendor work.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Recording.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "D3D12Common.h"
#include "D3D12Device.h"
#include "D3D12Resources.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI {
    namespace core {
        CommandListCore& coreOf(CommandList list)
        {
            return CommandListImpl::of(list).core;
        }
    } // namespace core

    CommandList Device::acquireCommandList(QueueType type, std::string_view label) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::checkAcquire(impl.core);
        const uint32_t slot = static_cast<uint32_t>(impl.core.frameNumber() % impl.core.framesInFlight());
        CommandListImpl& list = impl.lists.acquire(impl, slot, type);
        core::beginList(list.core, impl.core, type, label);
        d3d12::ListState& state = list.state;
        // The allocator is the list's own and was reset when the slot was reused, so no other list records into it.
        d3d12::requireSucceeded(impl, state.list->Reset(state.allocator.get(), nullptr), "ID3D12GraphicsCommandList::Reset in Device::acquireCommandList");
        core::noteNativeCall(list.core);
        d3d12::beginSubmitTiming(list);
        state.timestamps.reset();
        state.binding = {};
        state.upload = {};
        state.indirect = {};
        // Reset leaves the native list's dynamic state unknown, so the list's first pass writes every starting value. The
        // pass description and the barrier scratch are kept: they describe native commands, not the list's state.
        state.dynamic = {};
        if (state.type == QueueType::Compute && state.swapchainInlineCount != 0) [[unlikely]]
        {
            state.swapchainInlineCount = 0;
            state.swapchainBarriers.overflow.clear();
        }
        // Acquisition sends no heaps and no root signature, so a list that only copies, uploads or fills sends neither.
        // The heaps go before the first root signature that indexes them, set by the first graphics `setPipeline` or
        // the first dispatch, and before a storage clear's shader-visible view; the fill kernel's root signature
        // indexes no heap.
        state.binding.graphicsSignatureOwed = type == QueueType::Graphics;
        // The native list keeps its name across recordings, so a list acquired again with the same label sends none.
        if (state.label != list.core.label)
        {
            d3d12::widen(list.core.label, state.scratch);
            d3d12::requireSucceeded(impl, state.list->SetName(state.scratch.c_str()), "ID3D12Object::SetName in Device::acquireCommandList");
            core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
            state.label = list.core.label;
        }
        return CommandListImpl::wrap(&list);
    }

    void CommandList::end() noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::endList(list.core);
        d3d12::endSubmitTiming(list);
        d3d12::resolveTimestamps(list);
        d3d12::requireSucceeded(d3d12::deviceOf(list), list.state.list->Close(), "ID3D12GraphicsCommandList::Close in CommandList::end");
        core::noteNativeCall(list.core);
    }

    Addr CommandList::uploadFrameData(std::span<const std::byte> bytes, uint32_t alignment) noexcept
    {
        CommandListImpl& impl = CommandListImpl::of(*this);
        core::CommandListCore& list = impl.core;
        // Only a list with no page, or with too little room left for the aligned request, takes the arena's
        // lock to claim a page; a first bump that fits the list's kept page adopts it with no arena lock.
        const core::ArenaAllocation place = core::allocateFrameData(*list.device, list, bytes, alignment, d3d12::createArenaPage, list.device);
        d3d12::copySmall(place.memory, bytes.data(), bytes.size());
        d3d12::LastUpload& last = impl.state.upload;
        if (place.page.bits != last.page.bits) [[unlikely]]
        {
            // The page's payload is fixed while the page lives, so it is read with acquire loads and no lock, once per page.
            const auto* payload = static_cast<const d3d12::BufferPayload*>(list.device->pool<Buffer>().native(place.page));
            last.page = place.page;
            last.viewIndex = payload->viewIndex;
            last.base = payload->base;
        }
        // The core kept the offset below maxAddrOffset.
        return d3d12::encodeAddr(last.viewIndex, place.offset);
    }

    void CommandList::setRoot(Addr root) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::setRoot(list.core, root);
        // The address is bound lazily: the next draw binds it on the graphics side and the next dispatch on the compute side.
        // A root in the page of the list's last upload, as `pushRoot` binds, needs no lookup in the heap directory: the
        // page's raw-view index names it, and its base plus the offset is what the directory would give.
        d3d12::Binding& binding = list.state.binding;
        const d3d12::LastUpload& last = list.state.upload;
        binding.root =
            d3d12::addrInBuffer(root, last.viewIndex) ? d3d12::gpuAddress(last.base, root) : d3d12::rootAddress(d3d12::deviceOf(list).directory, root);
        binding.graphicsDirty |= d3d12::kGraphicsRootDirty;
        binding.computeRootDirty = true;
    }

    void CommandList::declareAccessChecked(std::span<const ResourceAccess> accesses) noexcept
    {
        // A record for the validation tracker only: no native call.
        core::declareAccess(CommandListImpl::of(*this).core, accesses);
    }
} // namespace rojoRHI

namespace rojoRHI::d3d12 {
    namespace {
        constexpr std::array<D3D12_COMMAND_LIST_TYPE, 3> kListTypes = { D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                                        D3D12_COMMAND_LIST_TYPE_COMPUTE,
                                                                        D3D12_COMMAND_LIST_TYPE_COPY };

        constexpr std::array<std::string_view, 3> kTypeNames = { "graphics", "compute", "copy" };

        void createNative(DeviceImpl& impl, CommandListImpl& list, uint32_t slot, QueueType type, uint32_t ordinal)
        {
            const size_t index = static_cast<size_t>(type);
            const std::string name = std::format("rojorhi.list.{}.{}.{}", slot, kTypeNames[index], ordinal);
            ListState& state = list.state;
            requireSucceeded(
                impl,
                impl.device()->CreateCommandAllocator(kListTypes[index], IID_PPV_ARGS(state.allocator.put())),
                std::format("ID3D12Device::CreateCommandAllocator for {}", name)
            );
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            setName(state.allocator.get(), name);
            // A list made by CreateCommandList1 starts closed, so every acquisition, the first included, resets it.
            requireSucceeded(
                impl,
                impl.device()->CreateCommandList1(0, kListTypes[index], D3D12_COMMAND_LIST_FLAG_NONE, IID_PPV_ARGS(state.list.put())),
                std::format("ID3D12Device4::CreateCommandList1 for {}", name)
            );
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            setName(state.list.get(), name);
            state.type = type;
            state.frameSlot = slot;
            state.ordinal = ordinal;
            state.label = name;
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
            // The frame wait before the slot's reuse proved every list the slot handed out complete on the GPU.
            for (size_t i = 0; i < pool.used; ++i)
            {
                requireSucceeded(impl, pool.lists[i]->state.allocator->Reset(), "ID3D12CommandAllocator::Reset at the reuse of a frame slot");
                core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
            }
            pool.used = 0;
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

    std::vector<const CommandListImpl*> ListPools::all() const
    {
        std::vector<const CommandListImpl*> found;
        for (std::array<ListPool, 3>& slot : m_slots)
        {
            for (ListPool& pool : slot)
            {
                std::lock_guard lock(pool.mutex);
                for (const std::unique_ptr<CommandListImpl>& list : pool.lists)
                {
                    found.push_back(list.get());
                }
            }
        }
        return found;
    }

    DeviceImpl& deviceOf(const CommandListImpl& list)
    {
        return *static_cast<DeviceImpl*>(list.core.device->retireHooks().context);
    }

    void setHeaps(CommandListImpl& list)
    {
        const DeviceImpl& impl = deviceOf(list);
        ID3D12DescriptorHeap* const heaps[] = { impl.descriptors.views(), impl.descriptors.samplers() };
        list.state.list->SetDescriptorHeaps(2, heaps);
        core::noteNativeCall(list.core);
        list.state.binding.heapsSet = true;
    }

    void resumeAfterVendorWork(CommandListImpl& list)
    {
        ListState& state = list.state;
        // Shaders index both heaps directly, so the heaps are set before the root signatures the next commands set again.
        setHeaps(list);
        Binding& binding = state.binding;
        binding.graphicsSignatureOwed = true;
        binding.computeRoot = ComputeRoot::Foreign;
        binding.computeRootDirty = true;
        // One pipeline slot serves both sides, and neither holds a known pipeline now.
        binding.computePipeline = nullptr;
        binding.graphicsPipeline = nullptr;
        binding.graphicsDirty |= kGraphicsPipelineDirty | kGraphicsRootDirty | kDrawIdDirty;
        // Every draw after the vendor work follows a setPipeline in a later pass, which sets a topology the list does not hold.
        state.dynamic.topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    }
} // namespace rojoRHI::d3d12
