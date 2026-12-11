//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Draws.cpp
/// @brief Implements the Metal 4 root recording, direct draw and dispatch entries, and the indirect command buffers of counted draws.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Device.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "Core/Recording.h"
#include "Metal4Pipelines.h"
#include "Metal4Recording.h"
#include "Metal4Resources.h"

#include <Foundation/Foundation.hpp>
#include <Metal/Metal.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace rojoRHI {
    namespace {
        // A direct draw's drawId is 0, and its shaders read the root recorded last. One compare when the table already holds
        // the zero record, one when it holds the root, and one test when the encoder holds the table. A pipeline that reads
        // no drawId leaves the table's record, which a later reading draw replaces, and one that uses no reserved buffer
        // binds no table.
        void bindZeroRecord(CommandListImpl& list)
        {
            const metal4::DrawState& draw = list.draw;
            if (draw.pipeline->usesTable)
            {
                list.encoders.bindTable(list.core, list.state);
            }
            if (draw.root != draw.tableRoot)
            {
                metal4::applyRoot(list, draw.root);
            }
            if (draw.tableDrawRecord != draw.zeroRecord && draw.pipeline->readsDrawId) [[unlikely]]
            {
                metal4::applyDrawRecord(list, draw.zeroRecord);
            }
        }

        // Out of line, so the common draw, one instance and no pool, stays small enough for link-time optimization to
        // inline.
        [[gnu::noinline]] void sendDraw(CommandListImpl& list, MTL4::RenderCommandEncoder* encoder, uint32_t vertices, uint32_t instances, uint32_t firstVertex)
        {
            // The Metal validation layer autoreleases in a draw it checks, so the draw holds a pool, as a kernel dispatch does.
            const metal4::CommandPool pool(list.state.commandPools);
            if (instances == 1)
            {
                encoder->drawPrimitives(list.draw.topology, firstVertex, vertices);
            }
            else
            {
                encoder->drawPrimitives(list.draw.topology, firstVertex, vertices, instances);
            }
        }

        // The shortest form that says the same with base instance 0. Out of line, as `sendDraw` is.
        [[gnu::noinline]] void sendIndexed(
            CommandListImpl& list,
            MTL4::RenderCommandEncoder* encoder,
            MTL::IndexType type,
            uint32_t count,
            uint64_t address,
            uint64_t length,
            uint32_t instances,
            int32_t baseVertex
        )
        {
            // The validation layer autoreleases in a draw it checks.
            const metal4::CommandPool pool(list.state.commandPools);
            if (baseVertex != 0)
            {
                encoder->drawIndexedPrimitives(list.draw.topology, count, type, address, length, instances, baseVertex, 0);
            }
            else if (instances == 1)
            {
                encoder->drawIndexedPrimitives(list.draw.topology, count, type, address, length);
            }
            else
            {
                encoder->drawIndexedPrimitives(list.draw.topology, count, type, address, length, instances);
            }
        }
    } // namespace

    void CommandList::setRoot(Addr root) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::setRoot(list.core, root);
        const uint64_t address = uint64_t{ root.lo } | uint64_t{ root.hi } << 32;
        // The table takes it at the first draw or dispatch that reads it (`bindZeroRecord`, `applyRoot`), as it takes its bind,
        // so an encoder that only executes writes none. A counted draw's commands bind the root recorded before it
        // themselves, and a counted draw of one record keeps it in its prefix entry.
        list.draw.root = address;
    }

    void CommandList::draw(uint32_t vertices, uint32_t instances, uint32_t firstVertex, [[maybe_unused]] uint32_t firstInstance) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::draw(list.core, vertices, instances);
        if (vertices == 0 || instances == 0)
        {
            return;
        }
        MTL4::RenderCommandEncoder* encoder = metal4::ensureRender(list);
        // rojoRHI::drawId reads 0 from the zero record, after the prefix the open replayed.
        bindZeroRecord(list);
        // Base instance 0, since firstInstance is invisible to shaders. The shortest form that says so is sent: one instance,
        // else the instance count, with base instance 0 either way.
        if (instances == 1 && !list.state.commandPools) [[likely]]
        {
            encoder->drawPrimitives(list.draw.topology, firstVertex, vertices);
        }
        else
        {
            sendDraw(list, encoder, vertices, instances, firstVertex);
        }
        core::noteNativeCall(list.core);
        list.encoders.markWork();
        list.encoders.markRan(MTL::StageVertex | MTL::StageFragment);
    }

    void CommandList::drawIndexed(
        Buffer indices, IndexType type, uint32_t count, uint32_t instances, uint32_t firstIndex, int32_t baseVertex, [[maybe_unused]] uint32_t firstInstance
    ) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawIndexed(list.core, indices, type, count, instances, firstIndex);
        if (count == 0 || instances == 0)
        {
            return;
        }
        MTL4::RenderCommandEncoder* encoder = metal4::ensureRender(list);
        bindZeroRecord(list);
        // A record's payload is fixed from creation to retirement, so it is read with one load and no lock, and it
        // holds the buffer's GPU address and length, so the draw sends the buffer no message.
        const metal4::BufferPayload& buffer = *metal4::bufferPayload(*list.core.device, indices);
        const uint64_t offset = uint64_t{ firstIndex } * (type == IndexType::UInt16 ? 2 : 4);
        const MTL::IndexType native = metal4::indexType(type);
        // One instance and base vertex 0 with no pool is the common draw, sent here in the short form; any other goes out of
        // line.
        if (instances == 1 && baseVertex == 0 && !list.state.commandPools) [[likely]]
        {
            encoder->drawIndexedPrimitives(list.draw.topology, count, native, buffer.address + offset, buffer.length - offset);
        }
        else
        {
            sendIndexed(list, encoder, native, count, buffer.address + offset, buffer.length - offset, instances, baseVertex);
        }
        core::noteNativeCall(list.core);
        list.encoders.markWork();
        list.encoders.markRan(MTL::StageVertex | MTL::StageFragment);
    }

    void CommandList::drawMeshTasks(uint32_t x, uint32_t y, uint32_t z) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawMeshTasks(list.core, x, y, z);
        if (x == 0 || y == 0 || z == 0)
        {
            return;
        }
        MTL4::RenderCommandEncoder* encoder = metal4::ensureRender(list);
        // A direct draw's drawId is 0: the task and mesh entries read it from the zero record.
        bindZeroRecord(list);
        const metal4::PipelineState& pipeline = *list.draw.pipeline;
        {
            // The validation layer autoreleases in a draw it checks.
            const metal4::CommandPool pool(list.state.commandPools);
            encoder->drawMeshThreadgroups(MTL::Size(x, y, z), pipeline.objectThreads, pipeline.meshThreads);
        }
        core::noteNativeCall(list.core);
        list.encoders.markWork();
        const bool task = pipeline.objectThreads.width != 0;
        list.encoders.markRan(MTL::StageMesh | MTL::StageFragment | (task ? MTL::StageObject : MTL::Stages{ 0 }));
    }
} // namespace rojoRHI

namespace rojoRHI {
    void CommandList::dispatch(uint32_t x, uint32_t y, uint32_t z) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::dispatch(list.core, x, y, z);
        if (x == 0 || y == 0 || z == 0)
        {
            return;
        }
        MTL4::ComputeCommandEncoder* encoder = metal4::applyComputePipeline(list);
        // Its shaders read the root recorded last, which the table takes here.
        if (list.draw.root != list.draw.tableRoot)
        {
            metal4::applyRoot(list, list.draw.root);
        }
        {
            // The Metal validation layer autoreleases in a dispatch it checks, so the dispatch holds a pool under it.
            const metal4::CommandPool pool(list.state.commandPools);
            encoder->dispatchThreadgroups(MTL::Size(x, y, z), list.draw.compute->computeThreads);
        }
        core::noteNativeCall(list.core);
        list.encoders.markWork();
    }

    void CommandList::dispatchIndirect(Addr args) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::dispatchIndirect(list.core, args);
        MTL4::ComputeCommandEncoder* encoder = metal4::applyComputePipeline(list);
        // Its shaders read the root recorded last, which the table takes here.
        if (list.draw.root != list.draw.tableRoot)
        {
            metal4::applyRoot(list, list.draw.root);
        }
        {
            // The validation layer autoreleases in a dispatch it checks.
            const metal4::CommandPool pool(list.state.commandPools);
            encoder->dispatchThreadgroups(uint64_t{ args.lo } | uint64_t{ args.hi } << 32, list.draw.compute->computeThreads);
        }
        core::noteNativeCall(list.core);
        list.encoders.markWork();
    }
} // namespace rojoRHI

namespace rojoRHI::metal4 {
    namespace {
        constexpr std::array<std::string_view, kIcbKinds> kIcbLabels{ "rojorhi.list.icb.draw", "rojorhi.list.icb.indexed", "rojorhi.list.icb.mesh" };

        constexpr std::array<MTL::IndirectCommandType, kIcbKinds> kCommandTypes{ MTL::IndirectCommandTypeDraw,
                                                                                 MTL::IndirectCommandTypeDrawIndexed,
                                                                                 MTL::IndirectCommandTypeDrawMeshThreadgroups };

        constexpr NS::UInteger kBufferBindings = 4;

        // Commands take the pipeline and all render state from the encoder that runs them. Each binds its own record,
        // which a command that inherits buffers cannot, so it inherits none and binds all four reserved buffers on the
        // stages it runs. The caller holds an autorelease pool.
        MTL::IndirectCommandBuffer* newIcb(MTL::Device* device, IcbKind kind, uint32_t capacity)
        {
            MTL::IndirectCommandBufferDescriptor* descriptor = MTL::IndirectCommandBufferDescriptor::alloc()->init();
            descriptor->setCommandTypes(kCommandTypes[static_cast<size_t>(kind)]);
            const bool mesh = kind == IcbKind::Mesh;
            descriptor->setInheritPipelineState(true);
            descriptor->setInheritBuffers(false);
            descriptor->setInheritCullMode(true);
            descriptor->setInheritDepthBias(true);
            descriptor->setInheritDepthClipMode(true);
            descriptor->setInheritDepthStencilState(true);
            descriptor->setInheritFrontFacingWinding(true);
            descriptor->setInheritTriangleFillMode(true);
            descriptor->setMaxVertexBufferBindCount(mesh ? 0 : kBufferBindings);
            descriptor->setMaxFragmentBufferBindCount(kBufferBindings);
            if (mesh)
            {
                descriptor->setMaxObjectBufferBindCount(kBufferBindings);
                descriptor->setMaxMeshBufferBindCount(kBufferBindings);
            }
            MTL::IndirectCommandBuffer* buffer = device->newIndirectCommandBuffer(descriptor, capacity, MTL::ResourceStorageModePrivate);
            descriptor->release();
            if (buffer != nullptr)
            {
                buffer->setLabel(makeString(kIcbLabels[static_cast<size_t>(kind)]));
            }
            return buffer;
        }
    } // namespace

    const IcbSlot& IcbPool::take(MTL::Device* device, core::DeviceCore& core, IcbKind kind, uint32_t maxCount)
    {
        std::vector<IcbSlot>& slots = m_slots[static_cast<size_t>(kind)];
        uint32_t& cursor = m_cursor[static_cast<size_t>(kind)];
        if (cursor < slots.size() && slots[cursor].capacity >= maxCount)
        {
            return slots[cursor++];
        }
        // The growth path, which a list that records the same counted draws again never takes. The factory and the label
        // autorelease.
        const AutoreleasePool pool;
        const uint32_t capacity = std::bit_ceil(std::max(maxCount, kIcbMinimumCommands));
        MTL::IndirectCommandBuffer* buffer = newIcb(device, kind, capacity);
        if (buffer == nullptr)
        {
            ROJORHI_LOG_FATAL("an indirect command buffer {} of {} commands was not created", kIcbLabels[static_cast<size_t>(kind)], capacity);
            std::abort();
        }
        core::DeviceCounts::add(core.counts().nativeCreateCalls);
        if (cursor < slots.size())
        {
            // The slot's last use retired before the list was acquired again. A buffer that never reached the set, from a
            // recording never submitted, goes at once; one in the set leaves it at the hand-over.
            MTL::IndirectCommandBuffer* replaced = slots[cursor].buffer;
            if (const auto joining = std::find(m_joining.begin(), m_joining.end(), replaced); joining != m_joining.end())
            {
                m_joining.erase(joining);
                replaced->release();
            }
            else
            {
                m_leaving.push_back(replaced);
            }
            slots[cursor] = IcbSlot{ buffer, buffer->gpuResourceID(), capacity };
        }
        else
        {
            slots.push_back(IcbSlot{ buffer, buffer->gpuResourceID(), capacity });
        }
        m_joining.push_back(buffer);
        return slots[cursor++];
    }

    void IcbPool::handOverChanges(Residency& residency)
    {
        for (const MTL::IndirectCommandBuffer* buffer : m_joining)
        {
            residency.add(buffer);
        }
        m_joining.clear();
        if (!m_leaving.empty())
        {
            // A release may autorelease, and a submission holds no pool of its own.
            const AutoreleasePool pool;
            for (MTL::IndirectCommandBuffer* buffer : m_leaving)
            {
                residency.remove(buffer);
                buffer->release();
            }
            m_leaving.clear();
        }
    }

    void IcbPool::reset()
    {
        m_cursor = {};
    }

    void IcbPool::release(Residency& residency)
    {
        for (std::vector<IcbSlot>& slots : m_slots)
        {
            for (const IcbSlot& slot : slots)
            {
                if (std::find(m_joining.begin(), m_joining.end(), slot.buffer) == m_joining.end())
                {
                    residency.remove(slot.buffer);
                }
                slot.buffer->release();
            }
            slots.clear();
        }
        for (MTL::IndirectCommandBuffer* buffer : m_leaving)
        {
            residency.remove(buffer);
            buffer->release();
        }
        m_joining.clear();
        m_leaving.clear();
        m_cursor = {};
    }
} // namespace rojoRHI::metal4
