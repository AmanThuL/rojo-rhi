//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4CommandList.cpp
/// @brief Implements the Metal 4 public command list entries, the list's handle and arena pages of `Metal4Device.h`, and the native objects a list owns.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Device.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "Core/Memory.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "Metal4Recording.h"
#include "Metal4Resources.h"

#include <Foundation/Foundation.hpp>
#include <Metal/Metal.hpp>
#include <atomic>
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

    namespace metal4 {
        Result<core::ArenaPage> createArenaPage(void* context, uint64_t size)
        {
            core::DeviceCore& core = *static_cast<core::DeviceCore*>(context);
            DeviceImpl& impl = *static_cast<DeviceImpl*>(core.retireHooks().context);
            const AutoreleasePool pool;
            const BufferDesc desc{ .size = size, .memory = Memory::Upload, .usage = BufferUsage::IndirectArgs, .label = "rojorhi.frameArena.page" };
            core::BufferRecord record = core::prepareBuffer(core, desc, {}, {}, {});
            MTL::Buffer* buffer = impl.device->newBuffer(size, resourceOptions(Memory::Upload));
            if (buffer == nullptr)
            {
                return std::unexpected(Error{ ErrorCategory::OutOfMemory, std::format("no device memory for {} bytes of a frame arena page", size) });
            }
            buffer->setLabel(makeString(record.label));
            std::unique_ptr<BufferPayload> payload = makeBufferPayload(core, buffer);
            record.native = payload.get();
            Result<Buffer> page = core::addFrameArenaPage(core, std::move(record));
            if (!page)
            {
                buffer->release();
                return std::unexpected(std::move(page.error()));
            }
            // The pool's record owns the payload now; the retire hook frees it.
            BufferPayload* owned = payload.release();
            // The claim holds the arena's lock and the buffer pool's creation, and nothing that waits on native work: the page
            // joins the device residency set at the next commit, which any submission or staged copy makes before a list that
            // uses the page can run. `Residency::add` would wait behind a `commit` in flight.
            impl.residency.addDeferred(buffer, owned->residencyJoin);
#ifndef NDEBUG
            // Only Debug checks decode addresses, so only Debug builds keep the address map.
            impl.addresses.insert(owned->address, size, core::HandlePool<Buffer, core::BufferRecord>::slotIndex(*page), buffer);
#endif
            // The page keeps its GPU address, so an upload adds its offset to it and sends the page no message.
            return core::ArenaPage{ .buffer = *page, .host = static_cast<std::byte*>(buffer->contents()), .size = size, .address = owned->address };
        }
    } // namespace metal4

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
        ListPool& pool = impl.listPools[impl.core.frameNumber() % impl.core.framesInFlight()];
        CommandListImpl* list = nullptr;
        std::string refused;
        {
            std::lock_guard lock(pool.mutex);
            if (pool.used == pool.lists.size())
            {
                auto created = std::make_unique<CommandListImpl>();
                core::DeviceCounts::add(impl.core.counts().cpuAllocations);
                // The list's objects are its own for good: the pool keeps the list, and the slot's reuse resets its allocator.
                const uint64_t zeroRecord = impl.zeroRecord->gpuAddress();
                if (Result<void> made = created->state.create(
                        impl.device, impl.viewTable->gpuAddress(), impl.samplerTable->gpuAddress(), zeroRecord, impl.commandPools, impl.markers
                    );
                    !made)
                {
                    refused = std::move(made.error().message);
                }
                else
                {
                    created->draw.zeroRecord = zeroRecord;
                    created->draw.tableDrawRecord = zeroRecord;
                    core::DeviceCounts::add(impl.core.counts().nativeCreateCalls, 4);
                    pool.lists.push_back(std::move(created));
                }
            }
            if (refused.empty())
            {
                list = pool.lists[pool.used++].get();
            }
        }
        if (!refused.empty())
        {
            // After the pool's lock: the fatal message reaches the application's callback, which may take a lock of its own
            // that a thread waiting on this pool holds.
            ROJORHI_LOG_FATAL("acquireCommandList on device \"{}\": {}", impl.core.label(), refused);
            std::abort();
        }
        core::beginList(list->core, impl.core, type, label);
        metal4::ListState& state = list->state;
        // A list that never ended, which only a Release build lets through, leaves its encoder behind; one that ended with
        // scopes open leaves their strings and timestamp pairs.
        list->encoders.release();
        if (type == QueueType::Graphics)
        {
            QueueImpl& graphics = impl.queues[static_cast<size_t>(QueueType::Graphics)];
            list->encoders.setCarry(graphics.carryFenced.load(std::memory_order_acquire) ? graphics.carry : nullptr, &graphics.kernelsRan);
        }
        else
        {
            list->encoders.setCarry(nullptr, nullptr);
        }
        // A stage no encoder of the queue runs names no work in a barrier: a graphics queue runs compute and render encoders, a
        // compute queue compute encoders, and a copy queue only the blits of its copies.
        MTL::Stages queueStages = metal4::kComputeStages | metal4::kRenderStages;
        if (type == QueueType::Compute)
        {
            queueStages = metal4::kComputeStages;
        }
        else if (type == QueueType::Copy)
        {
            queueStages = MTL::StageBlit;
        }
        list->encoders.setQueueStages(queueStages);
        list->draw.reset();
        // The table keeps the draw record the list's last recording left at `buffer(3)`: a direct draw binds the zero
        // record only where the table holds another and the pipeline reads drawId (`bindZeroRecord`), so a list that
        // draws nothing directly writes none.
        for (NS::String* scopeLabel : state.scopeLabels)
        {
            scopeLabel->release();
        }
        state.scopeLabels.clear();
        state.scopeTimestamps.clear();
        state.groupCursor = 0;
        if (state.label == nullptr || state.labelText != list->core.label)
        {
            if (state.label != nullptr)
            {
                state.label->release();
            }
            // Made with alloc and init, so not autoreleased: a new label opens no pool to be made. It stays for encoder labels.
            state.label = NS::String::alloc()->init(list->core.label.c_str(), NS::UTF8StringEncoding);
            state.labelText = list->core.label;
            state.labelSet = false;
        }
        state.commandBuffer->beginCommandBuffer(state.allocator);
        core::noteNativeCall(list->core);
        // The command buffer keeps its label across recordings, so a list acquired again with the same label sends none.
        if (!state.labelSet)
        {
            {
                // The driver reads a short label through an autoreleased copy.
                const metal4::AutoreleasePool pool;
                state.commandBuffer->setLabel(state.label);
            }
            core::noteNativeCall(list->core);
            state.labelSet = true;
        }
        return CommandListImpl::wrap(list);
    }

    void CommandList::end() noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        // The core's checks run before any native call.
        core::endList(list.core);
        // The driver autoreleases objects while it closes the open encoder and ends the buffer.
        const metal4::AutoreleasePool pool;
        // A barrier still pending orders the work of later lists on the queue: the open encoder carries it when it covers its
        // sources, and a trailing encoder emits what it did not carry.
        list.encoders.finish(list.core);
        // The list may wait in its pool long after its textures are destroyed; its descriptor must not keep them alive.
        list.draw.forgetTextures();
        metal4::emitTrailing(list.core, list.state, list.encoders.barriers(), list.encoders.carryFence());
        list.state.commandBuffer->endCommandBuffer();
        core::noteNativeCall(list.core);
    }

    Addr CommandList::uploadFrameData(std::span<const std::byte> bytes, uint32_t alignment) noexcept
    {
        core::CommandListCore& list = CommandListImpl::of(*this).core;
        // Only a list with no page, or with too little room left for the aligned request, takes the arena's
        // lock to claim a page; a first bump that fits the list's kept page adopts it with no arena lock.
        const core::ArenaAllocation place = core::allocateFrameData(*list.device, list, bytes, alignment, metal4::createArenaPage, list.device);
        std::memcpy(place.memory, bytes.data(), bytes.size());
        return Addr{ static_cast<uint32_t>(place.address), static_cast<uint32_t>(place.address >> 32) };
    }

    void CommandList::declareAccessChecked(std::span<const ResourceAccess> accesses) noexcept
    {
        // A record for the validation tracker only: no native call.
        core::declareAccess(CommandListImpl::of(*this).core, accesses);
    }
} // namespace rojoRHI

namespace rojoRHI::metal4 {
    namespace {
        // The four reserved buffer bindings.
        constexpr NS::UInteger kTableBindings = 4;

        constexpr NS::UInteger kViewTableBinding = 1;

        constexpr NS::UInteger kSamplerTableBinding = 2;

        // The zero record until a draw binds another.
        constexpr NS::UInteger kDrawRecordBinding = 3;

        constexpr NS::UInteger kKernelBufferBindings = 2;

        constexpr NS::UInteger kKernelTextureBindings = 1;
    } // namespace

    Result<void> ListState::create(
        MTL::Device* device, uint64_t viewTableAddress, uint64_t samplerTableAddress, uint64_t zeroRecordAddress, bool perCommandPools, bool emitMarkers
    )
    {
        commandPools = perCommandPools;
        markers = emitMarkers;
        // The tables' labels and the errors are autoreleased.
        const AutoreleasePool pool;
        allocator = device->newCommandAllocator();
        if (allocator == nullptr)
        {
            return std::unexpected(Error{ ErrorCategory::OutOfMemory, "the command allocator of a command list was not created" });
        }
        commandBuffer = device->newCommandBuffer();
        if (commandBuffer == nullptr)
        {
            release();
            return std::unexpected(Error{ ErrorCategory::OutOfMemory, "the command buffer of a command list was not created" });
        }
        MTL4::ArgumentTableDescriptor* descriptor = MTL4::ArgumentTableDescriptor::alloc()->init();
        descriptor->setMaxBufferBindCount(kTableBindings);
        descriptor->setInitializeBindings(true);
        descriptor->setLabel(makeString("rojorhi.list.table"));
        NS::Error* error = nullptr;
        table = device->newArgumentTable(descriptor, &error);
        descriptor->release();
        if (table == nullptr)
        {
            const std::string reason = describe(error);
            release();
            return std::unexpected(Error{ ErrorCategory::DriverFailure, std::format("the argument table of a command list was not created: {}", reason) });
        }
        table->setAddress(viewTableAddress, kViewTableBinding);
        table->setAddress(samplerTableAddress, kSamplerTableBinding);
        table->setAddress(zeroRecordAddress, kDrawRecordBinding);
        MTL4::ArgumentTableDescriptor* kernelDescriptor = MTL4::ArgumentTableDescriptor::alloc()->init();
        kernelDescriptor->setMaxBufferBindCount(kKernelBufferBindings);
        kernelDescriptor->setMaxTextureBindCount(kKernelTextureBindings);
        kernelDescriptor->setInitializeBindings(true);
        kernelDescriptor->setLabel(makeString("rojorhi.list.kernelTable"));
        error = nullptr;
        kernelTable = device->newArgumentTable(kernelDescriptor, &error);
        kernelDescriptor->release();
        if (kernelTable == nullptr)
        {
            const std::string reason = describe(error);
            release();
            return std::unexpected(Error{ ErrorCategory::DriverFailure, std::format("the kernel table of a command list was not created: {}", reason) });
        }
        return {};
    }

    void ListState::release()
    {
        for (auto it = scopeLabels.rbegin(); it != scopeLabels.rend(); ++it)
        {
            (*it)->release();
        }
        scopeLabels.clear();
        scopeTimestamps.clear();
        for (GroupLabel& group : groupLabels)
        {
            group.string->release();
        }
        groupLabels.clear();
        groupCursor = 0;
        if (label != nullptr)
        {
            label->release();
            label = nullptr;
        }
        labelText.clear();
        labelSet = false;
        if (kernelTable != nullptr)
        {
            kernelTable->release();
            kernelTable = nullptr;
        }
        if (table != nullptr)
        {
            table->release();
            table = nullptr;
        }
        if (commandBuffer != nullptr)
        {
            commandBuffer->release();
            commandBuffer = nullptr;
        }
        if (allocator != nullptr)
        {
            allocator->release();
            allocator = nullptr;
        }
    }

    NS::String* ListState::makeGroupLabel(std::string_view label, const char* fallback)
    {
        const size_t index = groupCursor++;
        if (index < groupLabels.size() && groupLabels[index].text == label)
        {
            return groupLabels[index].string->retain();
        }
        scratch.assign(label);
        NS::String* string = NS::String::alloc()->init(scratch.c_str(), NS::UTF8StringEncoding);
        if (string == nullptr)
        {
            string = NS::String::alloc()->init(fallback, NS::UTF8StringEncoding);
        }
        if (index < groupLabels.size())
        {
            groupLabels[index].string->release();
            groupLabels[index] = GroupLabel{ .text = std::string(label), .string = string };
        }
        else
        {
            groupLabels.push_back(GroupLabel{ .text = std::string(label), .string = string });
        }
        return string->retain();
    }
} // namespace rojoRHI::metal4
