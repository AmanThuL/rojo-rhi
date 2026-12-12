//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Indirect.cpp
/// @brief Implements the indirect draw entries for the Metal 4 backend: a lone record is drawn natively, a kernel encodes or writes the rest.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Device.h"

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "Core/Recording.h"
#include "Metal4Pipelines.h"
#include "Metal4Recording.h"
#include "Metal4Resources.h"

#include <Metal/Metal.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rojoRHI {
    namespace {
        constexpr uint32_t kReservationAlignment = 16;

        constexpr uint64_t kIcbIdOffset = sizeof(metal4::DrawParams);

        constexpr uint64_t kRangeOffset = kIcbIdOffset + 16;

        constexpr uint64_t kRecordOffset = sizeof(metal4::DrawParams);

        static_assert(kRangeOffset + sizeof(MTL::IndirectCommandBufferExecutionRange) <= metal4::kDrawReservation);
        static_assert(kRecordOffset + sizeof(MTL::DrawIndexedPrimitivesIndirectArguments) <= metal4::kDrawReservation);
        // A run of writer kernels finds each draw's parameters one reservation after the last's in the page.
        static_assert(metal4::kDrawReservation % kReservationAlignment == 0 && metal4::kMeshReservation % kReservationAlignment == 0);

        static_assert(metal4::kMeshRangeOffset + sizeof(MTL::IndirectCommandBufferExecutionRange) <= metal4::kMeshReservation);
        static_assert(metal4::kMeshOutputOffset + sizeof(MTL::DispatchThreadgroupsIndirectArguments) <= metal4::kMeshReservation);

        // Metal reads the indirect command buffer, the range and a native record before vertex shading.
        constexpr MTL::Stages kDrawReads = MTL::StageVertex;

        // Before object shading, or mesh shading without a task entry.
        constexpr MTL::Stages kMeshReads = MTL::StageObject | MTL::StageMesh;

        struct Counted
        {
            metal4::IcbKind kind;
            uint64_t records;
            uint32_t maxCount;
            uint64_t count; // 0 for none.
            Buffer indices;
            MTL::IndexType indexType;
        };

        struct Reservation
        {
            std::byte* memory;
            uint64_t address;
        };

        uint64_t addressOf(Addr address)
        {
            return uint64_t{ address.lo } | uint64_t{ address.hi } << 32;
        }

        // Only a list with no page, or with too little room left for the aligned request, takes the arena's lock to
        // claim a page (a first bump that fits the list's kept page adopts it with no arena lock), here for a use
        // beside frame data and a scope's label: a backend's own kernel parameters. They are no frame data, so they
        // count as no upload.
        Reservation reserve(CommandListImpl& list, uint64_t bytes)
        {
            core::DeviceCore& device = *list.core.device;
            const core::ArenaAllocation place = core::bumpArenaPage(device, list.core, bytes, kReservationAlignment, device.arenaSource(), &device);
            return Reservation{ place.memory, place.address };
        }

        // The kernels of a pass's leading counted draws share one compute encoder, which binds the kernel table once. A
        // writer kernel (`stride` nonzero) joins the open run, so consecutive writers `stride` apart run as one
        // dispatch when the run ends. A backend barrier from the dispatch stage to `reads` joins the pending barrier,
        // which the render encoder emits when it opens; after a `split` it also orders the ended encoder's
        // fragment-stage stores before the resumed encoder's loads.
        void runKernel(
            CommandListImpl& list,
            const MTL::ComputePipelineState* kernel,
            uint64_t params,
            MTL::Size groups,
            MTL::Size threads,
            uint64_t stride,
            MTL::Stages reads,
            bool split
        )
        {
            // The encoder runs only kernels, which bind the kernel table, so it binds no list table. It writes no timestamp: its
            // opening barrier waits for nothing, so it may overlap earlier work, and the pass's begin timestamp goes on the
            // pass's first render encoder instead.
            MTL4::ComputeCommandEncoder* encoder = list.encoders.compute(list.core, list.state, MTL::StageDispatch, true);
            if (stride != 0)
            {
                list.encoders.queueKernel(list.core, list.state, kernel, params, stride);
            }
            else
            {
                list.encoders.dispatchRun(list.core);
                metal4::bindKernelBatch(list.core, list.state, list.encoders, kernel);
                list.state.kernelTable->setAddress(params, 0);
                core::noteNativeCall(list.core);
                metal4::dispatchKernelBatch(list.core, list.state, encoder, groups, threads);
            }
            list.encoders.markWork();
            list.encoders.barriers().merge(MTL::StageDispatch, reads, MTL4::VisibilityOptionDevice);
            if (split)
            {
                // Metal 4 tracks no hazard between render encoders: the ended encoder's stores must finish before the resumed
                // encoder loads, which the barrier the resumed encoder emits at its open orders at no further call.
                list.encoders.barriers().merge(MTL::StageFragment, MTL::StageFragment, MTL4::VisibilityOptionDevice);
            }
        }

        MTL::Size encodeGroups(uint32_t maxCount)
        {
            return MTL::Size((maxCount + metal4::kDrawGroupThreads - 1) / metal4::kDrawGroupThreads, 1, 1);
        }

        // Its kernel runs on a compute encoder ahead of the render encoder that executes it, so an open render encoder
        // splits the pass first. Above `maxCount` 1 the kernel encodes the records below the count into an indirect
        // command buffer whose commands bind the root recorded before this call; at 1 it writes a native record, and
        // the draw binds the caller's record at `buffer(3)` when the pipeline reads drawId. The execute joins the
        // prefix, after the state recorded before it.
        void recordCounted(CommandListImpl& list, const Counted& counted)
        {
            const bool split = list.encoders.renderEncoder() != nullptr;
            metal4::splitPass(list);
            core::DeviceCore& device = *list.core.device;
            metal4::DrawState& draw = list.draw;
            // The retire hooks' context is the device that owns the core; its kernels and native device are fixed from its
            // creation to its destruction.
            const DeviceImpl& impl = *static_cast<const DeviceImpl*>(device.retireHooks().context);
            if (draw.viewTableAddress == 0)
            {
                draw.viewTableAddress = impl.viewTable->gpuAddress();
                draw.samplerTableAddress = impl.samplerTable->gpuAddress();
            }
            const Reservation place = reserve(list, metal4::kDrawReservation);
            const uint64_t base = place.address;
            const bool indexed = counted.kind == metal4::IcbKind::Indexed;
            // A record's payload is fixed from creation to retirement, so it is read with a lock-free lookup, and it
            // holds the index buffer's GPU address and length, so the draw sends the buffer no message.
            const metal4::BufferPayload* indices = indexed ? metal4::bufferPayload(device, counted.indices) : nullptr;
            metal4::DrawParams params{ .icb = 0,
                                       .records = counted.records,
                                       .count = counted.count,
                                       .output = 0,
                                       .indices = indexed ? indices->address : 0,
                                       .root = draw.root,
                                       .views = draw.viewTableAddress,
                                       .samplers = draw.samplerTableAddress,
                                       .maxCount = counted.maxCount,
                                       .primitive = static_cast<uint32_t>(draw.topology),
                                       .indexType = static_cast<uint32_t>(counted.indexType),
                                       .reserved = {} };
            metal4::PrefixCommand command{};
            const MTL::ComputePipelineState* kernel = nullptr;
            MTL::Size groups(1, 1, 1);
            MTL::Size threads(1, 1, 1);
            if (counted.maxCount > 1)
            {
                const metal4::IcbSlot& icb = draw.icbs.take(impl.device, device, counted.kind, counted.maxCount);
                std::memcpy(place.memory + kIcbIdOffset, &icb.id, sizeof(icb.id));
                params.icb = base + kIcbIdOffset;
                params.output = base + kRangeOffset;
                kernel = indexed ? impl.kernels.encodeIndexed : impl.kernels.encodeDraw;
                groups = encodeGroups(counted.maxCount);
                threads = MTL::Size(metal4::kDrawGroupThreads, 1, 1);
                command.kind = metal4::PrefixKind::Execute;
                command.execute = metal4::PrefixExecute{ .buffer = icb.buffer, .range = base + kRangeOffset };
            }
            else
            {
                params.output = base + kRecordOffset;
                kernel = indexed ? impl.kernels.writeIndexed : impl.kernels.writeDraw;
                command.kind = indexed ? metal4::PrefixKind::IndexedIndirect : metal4::PrefixKind::DrawIndirect;
                command.indirect = metal4::PrefixIndirect{ .drawRecord = draw.pipeline->readsDrawId ? counted.records : 0,
                                                           .record = base + kRecordOffset,
                                                           .primitive = draw.topology,
                                                           .indexType = counted.indexType,
                                                           .usesTable = draw.pipeline->usesTable,
                                                           .indices = params.indices,
                                                           .indexLength = indexed ? indices->length : 0,
                                                           .root = draw.root };
            }
            std::memcpy(place.memory, &params, sizeof(params));
            runKernel(list, kernel, base, groups, threads, counted.maxCount > 1 ? 0 : metal4::kDrawReservation, kDrawReads, split);
            // The execute observes the state recorded before it, so no later entry merges across it.
            draw.appendBarrierEntry(command);
        }

        // The bound pipeline gives the threadgroup sizes.
        void recordCountedMesh(CommandListImpl& list, uint64_t records, uint32_t maxCount, uint64_t count)
        {
            const bool split = list.encoders.renderEncoder() != nullptr;
            metal4::splitPass(list);
            core::DeviceCore& device = *list.core.device;
            metal4::DrawState& draw = list.draw;
            // The retire hooks' context is the device that owns the core; its kernels, native device and tables are fixed from
            // its creation to its destruction.
            const DeviceImpl& impl = *static_cast<const DeviceImpl*>(device.retireHooks().context);
            if (draw.viewTableAddress == 0)
            {
                draw.viewTableAddress = impl.viewTable->gpuAddress();
                draw.samplerTableAddress = impl.samplerTable->gpuAddress();
            }
            const metal4::PipelineState& pipeline = *draw.pipeline;
            const Reservation place = reserve(list, metal4::kMeshReservation);
            const uint64_t base = place.address;
            metal4::MeshParams params{ .icb = 0,
                                       .records = records,
                                       .count = count,
                                       .output = base + metal4::kMeshOutputOffset,
                                       .root = draw.root,
                                       .views = draw.viewTableAddress,
                                       .samplers = draw.samplerTableAddress,
                                       .maxCount = maxCount,
                                       .objectThreads = { static_cast<uint32_t>(pipeline.objectThreads.width),
                                                          static_cast<uint32_t>(pipeline.objectThreads.height),
                                                          static_cast<uint32_t>(pipeline.objectThreads.depth) },
                                       .meshThreads = { static_cast<uint32_t>(pipeline.meshThreads.width),
                                                        static_cast<uint32_t>(pipeline.meshThreads.height),
                                                        static_cast<uint32_t>(pipeline.meshThreads.depth) },
                                       .reserved = {} };
            metal4::PrefixCommand command{};
            const MTL::ComputePipelineState* kernel = impl.kernels.writeMesh;
            MTL::Size groups(1, 1, 1);
            MTL::Size threads(1, 1, 1);
            if (maxCount > 1)
            {
                const metal4::IcbSlot& icb = draw.icbs.take(impl.device, device, metal4::IcbKind::Mesh, maxCount);
                std::memcpy(place.memory + metal4::kMeshOutputOffset, &icb.id, sizeof(icb.id));
                params.icb = base + metal4::kMeshOutputOffset;
                params.output = base + metal4::kMeshRangeOffset;
                kernel = impl.kernels.encodeMesh;
                groups = encodeGroups(maxCount);
                threads = MTL::Size(metal4::kDrawGroupThreads, 1, 1);
                command.kind = metal4::PrefixKind::MeshExecute;
                command.execute = metal4::PrefixExecute{ .buffer = icb.buffer, .range = base + metal4::kMeshRangeOffset };
            }
            else
            {
                command.kind = metal4::PrefixKind::MeshIndirect;
                command.mesh = metal4::PrefixMesh{ .record = records, .native = base + metal4::kMeshOutputOffset, .pipeline = &pipeline, .root = draw.root };
            }
            std::memcpy(place.memory, &params, sizeof(params));
            runKernel(list, kernel, base, groups, threads, maxCount > 1 ? 0 : metal4::kMeshReservation, kMeshReads, split);
            // The execute observes the state recorded before it, so no later entry merges across it.
            draw.appendBarrierEntry(command);
        }

        // Needs no kernel: the record is bound at `buffer(3)` when the pipeline reads drawId and drawn natively from
        // its group counts at offset 4.
        void drawLoneMesh(CommandListImpl& list, uint64_t record)
        {
            MTL4::RenderCommandEncoder* encoder = metal4::ensureRender(list);
            const metal4::PipelineState& pipeline = *list.draw.pipeline;
            if (pipeline.usesTable)
            {
                list.encoders.bindTable(list.core, list.state);
            }
            metal4::applyRoot(list, list.draw.root);
            if (pipeline.readsDrawId)
            {
                metal4::applyDrawRecord(list, record);
            }
            {
                // The validation layer autoreleases in a draw it checks.
                const metal4::CommandPool pool(list.state.commandPools);
                encoder->drawMeshThreadgroups(record + offsetof(DrawMeshTasksIndirectArgs, x), pipeline.objectThreads, pipeline.meshThreads);
            }
            core::noteNativeCall(list.core);
            list.encoders.markWork();
            const bool task = pipeline.objectThreads.width != 0;
            list.encoders.markRan(MTL::StageMesh | MTL::StageFragment | (task ? MTL::StageObject : MTL::Stages{ 0 }));
        }

        // Needs no kernel: the record is bound at `buffer(3)` when the pipeline reads drawId and drawn natively from
        // its fields at offset 4, whose last, `firstInstance`, becomes the base instance, which
        // `rojoRHI::instanceIndex` subtracts.
        void drawLone(CommandListImpl& list, uint64_t record, const metal4::BufferPayload* indices, MTL::IndexType type)
        {
            MTL4::RenderCommandEncoder* encoder = metal4::ensureRender(list);
            if (list.draw.pipeline->usesTable)
            {
                list.encoders.bindTable(list.core, list.state);
            }
            metal4::applyRoot(list, list.draw.root);
            if (list.draw.pipeline->readsDrawId)
            {
                metal4::applyDrawRecord(list, record);
            }
            {
                // The validation layer autoreleases in a draw it checks.
                const metal4::CommandPool pool(list.state.commandPools);
                if (indices != nullptr)
                {
                    encoder->drawIndexedPrimitives(
                        list.draw.topology, type, indices->address, indices->length, record + offsetof(DrawIndexedIndirectArgs, indexCount)
                    );
                }
                else
                {
                    encoder->drawPrimitives(list.draw.topology, record + offsetof(DrawIndirectArgs, vertexCount));
                }
            }
            core::noteNativeCall(list.core);
            list.encoders.markWork();
            list.encoders.markRan(MTL::StageVertex | MTL::StageFragment);
        }

        bool lone(uint32_t maxCount, Addr count)
        {
            return maxCount == 1 && count.lo == 0 && count.hi == 0;
        }
    } // namespace

    void CommandList::drawIndirect(Addr args, uint32_t maxCount, Addr count) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawIndirect(list.core, args, maxCount, count);
        // A lone record with no count is drawn natively; the others are counted.
        if (lone(maxCount, count))
        {
            drawLone(list, addressOf(args), nullptr, MTL::IndexTypeUInt16);
            return;
        }
        recordCounted(
            list,
            Counted{ .kind = metal4::IcbKind::Draw,
                     .records = addressOf(args),
                     .maxCount = maxCount,
                     .count = addressOf(count),
                     .indices = {},
                     .indexType = MTL::IndexTypeUInt16 }
        );
    }

    void CommandList::drawIndexedIndirect(Buffer indices, IndexType type, Addr args, uint32_t maxCount, Addr count) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawIndexedIndirect(list.core, indices, args, maxCount, count);
        if (lone(maxCount, count))
        {
            // A record's payload is fixed from creation to retirement, so it is read with a lock-free lookup.
            drawLone(list, addressOf(args), metal4::bufferPayload(*list.core.device, indices), metal4::indexType(type));
            return;
        }
        recordCounted(
            list,
            Counted{ .kind = metal4::IcbKind::Indexed,
                     .records = addressOf(args),
                     .maxCount = maxCount,
                     .count = addressOf(count),
                     .indices = indices,
                     .indexType = metal4::indexType(type) }
        );
    }

    void CommandList::drawMeshTasksIndirect(Addr args, uint32_t maxCount, Addr count) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawMeshTasksIndirect(list.core, args, maxCount, count);
        // Every indirect mesh draw is counted except a lone record with no count, which Metal draws natively.
        if (lone(maxCount, count))
        {
            drawLoneMesh(list, addressOf(args));
            return;
        }
        recordCountedMesh(list, addressOf(args), maxCount, addressOf(count));
    }
} // namespace rojoRHI
