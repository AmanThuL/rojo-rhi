//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Draws.cpp
/// @brief Implements the D3D12 direct and indirect draw entries, index-buffer binding, dispatch entries and the compute flush.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Device.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "Core/Recording.h"
#include "D3D12Common.h"
#include "D3D12Pipelines.h"
#include "D3D12Recording.h"
#include "D3D12Resources.h"

#include <algorithm>
#include <cstdint>

namespace rojoRHI {
    namespace d3d12 {
        namespace {
            // From offset 0: the indices of `type` that fit in the buffer and in the view's 32-bit size.
            D3D12_INDEX_BUFFER_VIEW indexView(const BufferPayload& buffer, IndexType type)
            {
                const uint32_t indexSize = type == IndexType::UInt16 ? 2 : 4;
                const auto size = static_cast<uint32_t>(std::min<uint64_t>(buffer.size, UINT32_MAX));
                D3D12_INDEX_BUFFER_VIEW view = {};
                view.BufferLocation = buffer.base;
                view.SizeInBytes = size - size % indexSize;
                view.Format = type == IndexType::UInt16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
                return view;
            }
        } // namespace

        void applyIndexBuffer(CommandListImpl& list, Buffer indices, IndexType type)
        {
            DynamicState& dynamic = list.state.dynamic;
            if (indices == dynamic.indexHandle && type == dynamic.indexType)
            {
                return;
            }
            // A record's payload is fixed from creation to retirement, so it is read with acquire loads and no lock.
            const auto& buffer = *static_cast<const BufferPayload*>(list.core.device->pool<Buffer>().native(indices));
            const D3D12_INDEX_BUFFER_VIEW view = indexView(buffer, type);
            dynamic.indexHandle = indices;
            dynamic.indexType = type;
            D3D12_INDEX_BUFFER_VIEW& held = dynamic.indexBuffer;
            if (held.BufferLocation == view.BufferLocation && held.SizeInBytes == view.SizeInBytes && held.Format == view.Format)
            {
                return;
            }
            list.state.list->IASetIndexBuffer(&view);
            core::noteNativeCall(list.core);
            held = view;
        }
    } // namespace d3d12

    namespace {
        // Also writes 0 to the draw-record constant b1, which `rojoRHI::drawId` reads for a direct draw, when the native
        // list holds no value there, after a root signature was set; after an indirect draw the runtime has set it to 0.
        void prepareDirect(CommandListImpl& list)
        {
            d3d12::flushGraphics(list, d3d12::kDirectDrawDirty);
        }
    } // namespace

    void CommandList::draw(uint32_t vertices, uint32_t instances, uint32_t firstVertex, uint32_t firstInstance) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::draw(list.core, vertices, instances);
        if (vertices == 0 || instances == 0)
        {
            return;
        }
        prepareDirect(list);
        // SV_InstanceID excludes the start instance, so firstInstance is invisible to shaders, as chapter 05 requires.
        list.state.list->DrawInstanced(vertices, instances, firstVertex, firstInstance);
        core::noteNativeCall(list.core);
    }

    void CommandList::drawIndexed(
        Buffer indices, IndexType type, uint32_t count, uint32_t instances, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance
    ) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawIndexed(list.core, indices, type, count, instances, firstIndex);
        if (count == 0 || instances == 0)
        {
            return;
        }
        prepareDirect(list);
        // The view covers the whole buffer, so draws of one buffer share it and firstIndex is the draw's start index.
        d3d12::applyIndexBuffer(list, indices, type);
        list.state.list->DrawIndexedInstanced(count, instances, firstIndex, baseVertex, firstInstance);
        core::noteNativeCall(list.core);
    }

    void CommandList::drawMeshTasks(uint32_t x, uint32_t y, uint32_t z) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawMeshTasks(list.core, x, y, z);
        if (x == 0 || y == 0 || z == 0)
        {
            return;
        }
        // The task and mesh entries read drawId from b1 as the vertex stage does.
        prepareDirect(list);
        list.state.list->DispatchMesh(x, y, z);
        core::noteNativeCall(list.core);
    }
} // namespace rojoRHI

namespace rojoRHI {
    namespace {
        // Exactly `maxCount` records when `count` is null, else the uint32 at `count`, at most `maxCount`, as
        // ExecuteIndirect does. The signature writes each record's drawId to b1, and afterwards the runtime sets that
        // root constant to 0 ("State leakage", DirectX-Specs IndirectDrawing, ae2cc81d), the value a direct draw needs,
        // so the slot is set and the next direct draw writes nothing there.
        void execute(CommandListImpl& list, ID3D12CommandSignature* signature, Addr args, uint32_t maxCount, Addr count)
        {
            // A buffer's payload is published before its handle is returned, so the directory finds it with acquire loads,
            // and the list keeps what it found for the next command of the same buffers. The null address names the reserved
            // view-heap slot 0, where the directory finds no buffer.
            d3d12::IndirectBuffers& last = list.state.indirect;
            if (args.lo != last.recordsIndex || last.records == nullptr)
            {
                last.records = d3d12::deviceOf(list).directory.find(args.lo);
                last.recordsIndex = args.lo;
            }
            if (count.lo != last.countIndex)
            {
                last.count = d3d12::deviceOf(list).directory.find(count.lo);
                last.countIndex = count.lo;
            }
            const d3d12::BufferPayload* records = last.records;
            ROJORHI_INTERNAL_ASSERT(records != nullptr, "the records of an indirect draw name no live buffer");
            const d3d12::BufferPayload* counted = last.count;
            ID3D12Resource* const countResource = counted == nullptr ? nullptr : counted->resource;
            const uint64_t countOffset = counted == nullptr ? 0u : count.hi;
            list.state.list->ExecuteIndirect(signature, maxCount, records->resource, args.hi, countResource, countOffset);
            core::noteNativeCall(list.core);
            list.state.binding.graphicsDirty &= ~d3d12::kDrawIdDirty;
        }
    } // namespace

    void CommandList::drawIndirect(Addr args, uint32_t maxCount, Addr count) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawIndirect(list.core, args, maxCount, count);
        // A maxCount of 0 breaks a rule only Debug checks; a Release build records nothing for it.
        if (maxCount == 0)
        {
            return;
        }
        d3d12::flushGraphics(list, d3d12::kIndirectDrawDirty);
        execute(list, d3d12::deviceOf(list).roots.draw(), args, maxCount, count);
    }

    void CommandList::drawIndexedIndirect(Buffer indices, IndexType type, Addr args, uint32_t maxCount, Addr count) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawIndexedIndirect(list.core, indices, args, maxCount, count);
        if (maxCount == 0)
        {
            return;
        }
        d3d12::flushGraphics(list, d3d12::kIndirectDrawDirty);
        // The records choose their first index and base vertex, so they read the same whole-buffer view a direct draw sets.
        d3d12::applyIndexBuffer(list, indices, type);
        execute(list, d3d12::deviceOf(list).roots.drawIndexed(), args, maxCount, count);
    }

    void CommandList::drawMeshTasksIndirect(Addr args, uint32_t maxCount, Addr count) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawMeshTasksIndirect(list.core, args, maxCount, count);
        if (maxCount == 0)
        {
            return;
        }
        // The task and mesh entries read drawId from b1 as the vertex stage does, so the signature writes it here too.
        d3d12::flushGraphics(list, d3d12::kIndirectDrawDirty);
        execute(list, d3d12::deviceOf(list).roots.mesh(), args, maxCount, count);
    }
} // namespace rojoRHI

namespace rojoRHI {
    namespace d3d12 {
        void flushCompute(CommandListImpl& list)
        {
            ListState& state = list.state;
            Binding& binding = state.binding;
            ROJORHI_INTERNAL_ASSERT(binding.pipeline != nullptr, "a dispatch is recorded with no compute pipeline bound");
            if (binding.computeRoot != ComputeRoot::Global)
            {
                // The list has none yet, or a backend kernel or vendor work left its own; setting the global one drops every
                // root argument, so the root is bound again below. It indexes the heaps directly, so they go first.
                if (!binding.heapsSet)
                {
                    setHeaps(list);
                }
                state.list->SetComputeRootSignature(deviceOf(list).roots.global());
                core::noteNativeCall(list.core);
                binding.computeRoot = ComputeRoot::Global;
                binding.computeRootDirty = true;
            }
            ID3D12PipelineState* const pso = binding.pipeline->pso;
            if (binding.computePipeline != pso)
            {
                state.list->SetPipelineState(pso);
                core::noteNativeCall(list.core);
                binding.computePipeline = pso;
                binding.graphicsPipeline = nullptr;
                binding.graphicsDirty |= kGraphicsPipelineDirty;
            }
            if (binding.computeRootDirty)
            {
                // A list with no root yet binds none: its shaders read no root block.
                if (binding.root != 0)
                {
                    state.list->SetComputeRootShaderResourceView(0, binding.root);
                    core::noteNativeCall(list.core);
                }
                binding.computeRootDirty = false;
            }
        }
    } // namespace d3d12

    void CommandList::dispatch(uint32_t x, uint32_t y, uint32_t z) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::dispatch(list.core, x, y, z);
        if (x == 0 || y == 0 || z == 0)
        {
            return;
        }
        d3d12::flushCompute(list);
        list.state.list->Dispatch(x, y, z);
        core::noteNativeCall(list.core);
    }

    void CommandList::dispatchIndirect(Addr args) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::dispatchIndirect(list.core, args);
        d3d12::flushCompute(list);
        // The buffer's payload is published before its handle is returned, so the directory finds it with acquire loads.
        DeviceImpl& impl = d3d12::deviceOf(list);
        const d3d12::BufferPayload* buffer = impl.directory.find(args.lo);
        ROJORHI_INTERNAL_ASSERT(buffer != nullptr, "the arguments of an indirect dispatch name no live buffer");
        list.state.list->ExecuteIndirect(impl.roots.dispatch(), 1, buffer->resource, args.hi, nullptr, 0);
        core::noteNativeCall(list.core);
    }
} // namespace rojoRHI
