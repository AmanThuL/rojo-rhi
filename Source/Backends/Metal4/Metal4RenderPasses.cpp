//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4RenderPasses.cpp
/// @brief Implements Metal 4 render passes: the pass is recorded and timed, and its single render encoder opens lazily and ends.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Device.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/HandlePool.h"
#include "Core/Recording.h"
#include "Metal4Recording.h"
#include "Metal4Resources.h"

#include <Foundation/Foundation.hpp>
#include <Metal/Metal.hpp>

#include <bit>
#include <cstddef>
#include <cstdint>

namespace rojoRHI {
    namespace {
        MTL::LoadAction loadAction(LoadOp load)
        {
            switch (load)
            {
            case LoadOp::Load: return MTL::LoadActionLoad;
            case LoadOp::Clear: return MTL::LoadActionClear;
            case LoadOp::DontCare: break;
            }
            return MTL::LoadActionDontCare;
        }

        MTL::StoreAction storeAction(StoreOp store, bool resolves)
        {
            if (resolves)
            {
                return store == StoreOp::Store ? MTL::StoreActionStoreAndMultisampleResolve : MTL::StoreActionMultisampleResolve;
            }
            return store == StoreOp::Store ? MTL::StoreActionStore : MTL::StoreActionDontCare;
        }

        // Sets only what `held` does not hold, and records it.
        void setPlace(MTL::RenderPassAttachmentDescriptor* attachment, metal4::HeldAttachment& held, const MTL::Texture* texture, uint32_t mip, uint32_t layer)
        {
            if (held.texture != texture)
            {
                attachment->setTexture(texture);
                held.texture = texture;
            }
            if (held.mip != mip)
            {
                attachment->setLevel(mip);
                held.mip = mip;
            }
            if (held.layer != layer)
            {
                // A cube face is a slice, as it is a RojoRHI layer.
                attachment->setSlice(layer);
                held.layer = layer;
            }
        }

        // The caller sets the clear value next and then marks the actions known.
        void setActions(MTL::RenderPassAttachmentDescriptor* attachment, metal4::HeldAttachment& held, MTL::LoadAction load, MTL::StoreAction store)
        {
            if (!held.actionsKnown || held.load != load)
            {
                attachment->setLoadAction(load);
                held.load = load;
            }
            if (!held.actionsKnown || held.store != store)
            {
                attachment->setStoreAction(store);
                held.store = store;
            }
        }

        // Bitwise, so a negative zero or a NaN payload is a value of its own, as the texel a clear writes is.
        bool sameBits(double a, double b)
        {
            return std::bit_cast<uint64_t>(a) == std::bit_cast<uint64_t>(b);
        }

        bool sameClear(const MTL::ClearColor& a, const MTL::ClearColor& b)
        {
            return sameBits(a.red, b.red) && sameBits(a.green, b.green) && sameBits(a.blue, b.blue) && sameBits(a.alpha, b.alpha);
        }

        void emptyTexture(MTL::RenderPassAttachmentDescriptor* attachment, metal4::HeldAttachment& held)
        {
            if (held.texture != nullptr)
            {
                attachment->setTexture(nullptr);
                held.texture = nullptr;
            }
        }

        // A value the attachment descriptor already holds is not set again, so a pass like the list's last sets only
        // its textures, and after `end` also a resolving color's store action. The caller holds an autorelease pool,
        // because the attachment getters may autorelease.
        void configure(metal4::DrawState& draw)
        {
            MTL4::RenderPassDescriptor* descriptor = draw.descriptor;
            const auto count = static_cast<uint32_t>(draw.colors.size());
            while (draw.colorAttachments.size() < count)
            {
                const auto index = static_cast<NS::UInteger>(draw.colorAttachments.size());
                draw.colorAttachments.push_back(descriptor->colorAttachments()->object(index)->retain());
                draw.colorHeld.emplace_back();
            }
            for (uint32_t i = 0; i < count; ++i)
            {
                const metal4::PassColor& color = draw.colors[i];
                MTL::RenderPassColorAttachmentDescriptor* attachment = draw.colorAttachments[i];
                metal4::HeldAttachment& held = draw.colorHeld[i];
                if (held.texture != color.texture)
                {
                    held.unsignedInteger = core::isUnsignedInteger(metal4::formatOf(color.texture->pixelFormat()));
                }
                setPlace(attachment, held, color.texture, color.mip, color.layer);
                const bool known = held.actionsKnown;
                setActions(attachment, held, loadAction(color.load), storeAction(color.store, color.resolve != nullptr));
                const MTL::ClearColor clear = metal4::clearColorOf(held.unsignedInteger, color.load, color.clear, color.clearUint);
                if (!known || !sameClear(held.clearColor, clear))
                {
                    attachment->setClearColor(clear);
                    held.clearColor = clear;
                }
                held.actionsKnown = true;
                if (held.resolve != color.resolve)
                {
                    attachment->setResolveTexture(color.resolve);
                    held.resolve = color.resolve;
                }
            }
            for (uint32_t i = count; i < draw.descriptorColors; ++i)
            {
                metal4::clearColorAttachment(draw.colorAttachments[i], draw.colorHeld[i]);
            }
            draw.descriptorColors = count;
            const metal4::PassDepth& pass = draw.depth;
            MTL::RenderPassDepthAttachmentDescriptor* depth = draw.depthAttachment;
            metal4::HeldAttachment& depthHeld = draw.depthHeld;
            if (pass.texture != nullptr)
            {
                setPlace(depth, depthHeld, pass.texture, pass.mip, pass.layer);
                const bool known = depthHeld.actionsKnown;
                setActions(depth, depthHeld, loadAction(pass.load), storeAction(pass.store, false));
                if (!known || !sameBits(depthHeld.clearDepth, pass.clearDepth))
                {
                    depth->setClearDepth(pass.clearDepth);
                    depthHeld.clearDepth = pass.clearDepth;
                }
                depthHeld.actionsKnown = true;
            }
            else
            {
                emptyTexture(depth, depthHeld);
            }
            MTL::RenderPassStencilAttachmentDescriptor* stencil = draw.stencilAttachment;
            metal4::HeldAttachment& stencilHeld = draw.stencilHeld;
            if (pass.stencil)
            {
                setPlace(stencil, stencilHeld, pass.texture, pass.mip, pass.layer);
                const bool known = stencilHeld.actionsKnown;
                setActions(stencil, stencilHeld, loadAction(pass.stencilLoad), storeAction(pass.stencilStore, false));
                if (!known || stencilHeld.clearStencil != pass.clearStencil)
                {
                    stencil->setClearStencil(pass.clearStencil);
                    stencilHeld.clearStencil = pass.clearStencil;
                }
                stencilHeld.actionsKnown = true;
            }
            else
            {
                emptyTexture(stencil, stencilHeld);
            }
        }
    } // namespace

    namespace metal4 {
        MTL4::RenderCommandEncoder* openRender(CommandListImpl& list)
        {
            if (MTL4::RenderCommandEncoder* encoder = list.encoders.renderEncoder(); encoder != nullptr)
            {
                flushQueued(list, encoder);
                return encoder;
            }
            DrawState& draw = list.draw;
            ListState& state = list.state;
            ROJORHI_INTERNAL_ASSERT(draw.passOpen, "a render encoder opens with no render pass open");
            // A list has one open encoder, so a compute encoder open inside the pass ends first.
            list.encoders.close(list.core);
            MTL4::RenderCommandEncoder* encoder = nullptr;
            {
                // The attachment getters may autorelease, and the encoder factory does: one pool covers both.
                const AutoreleasePool pool;
                if (draw.descriptor == nullptr)
                {
                    draw.descriptor = MTL4::RenderPassDescriptor::alloc()->init();
                    draw.depthAttachment = draw.descriptor->depthAttachment()->retain();
                    draw.stencilAttachment = draw.descriptor->stencilAttachment()->retain();
                }
                configure(draw);
                encoder = list.encoders.openPass(list.core, state, draw.descriptor);
            }
            // The pass's render encoder writes its begin timestamp after its opening calls and before any command; the
            // kernels of leading counted draws that ran ahead of it are not timed, since their encoder may overlap earlier
            // work.
            writePassBegin(list, encoder);
            // A new encoder holds Metal's defaults.
            draw.held = {};
            // The state and leading counted draws recorded while the encoder was closed, in order.
            replayPrefix(list);
            return encoder;
        }

        void applyDrawRecord(CommandListImpl& list, uint64_t address)
        {
            DrawState& draw = list.draw;
            if (draw.tableDrawRecord == address)
            {
                return;
            }
            // The encoders take the table's bindings as they stand at each draw, so the write needs no encoder.
            list.state.table->setAddress(address, 3);
            core::noteNativeCall(list.core);
            draw.tableDrawRecord = address;
        }

        void replayCounted(CommandListImpl& list, const PrefixCommand& command)
        {
            static_assert(sizeof(DrawIndirectArgs) == 20 && sizeof(DrawIndexedIndirectArgs) == 24 && sizeof(DrawMeshTasksIndirectArgs) == 16);
            MTL4::RenderCommandEncoder* encoder = list.encoders.renderEncoder();
            const bool mesh = command.kind == PrefixKind::MeshExecute || command.kind == PrefixKind::MeshIndirect;
            if (command.kind == PrefixKind::MeshIndirect)
            {
                // The task and mesh entries read drawId from the caller's record; the native record holds no drawId.
                if (command.mesh.pipeline->usesTable)
                {
                    list.encoders.bindTable(list.core, list.state);
                }
                if (command.mesh.root != 0)
                {
                    applyRoot(list, command.mesh.root);
                }
                for (uint32_t i = 0; i < command.mesh.count; ++i)
                {
                    if (command.mesh.pipeline->readsDrawId)
                    {
                        applyDrawRecord(list, command.mesh.record + uint64_t{ i } * sizeof(DrawMeshTasksIndirectArgs));
                    }
                    {
                        // The validation layer autoreleases in a draw it checks, so each draw holds a pool.
                        const CommandPool pool(list.state.commandPools);
                        encoder->drawMeshThreadgroups(
                            command.mesh.native + uint64_t{ i } * sizeof(MTL::DispatchThreadgroupsIndirectArguments),
                            command.mesh.pipeline->objectThreads,
                            command.mesh.pipeline->meshThreads
                        );
                    }
                    core::noteNativeCall(list.core);
                }
            }
            else if (command.kind == PrefixKind::DrawIndirect || command.kind == PrefixKind::IndexedIndirect)
            {
                const bool indexed = command.kind == PrefixKind::IndexedIndirect;
                const uint64_t recordStride = indexed ? sizeof(DrawIndexedIndirectArgs) : sizeof(DrawIndirectArgs);
                if (command.indirect.usesTable)
                {
                    list.encoders.bindTable(list.core, list.state);
                }
                if (command.indirect.root != 0)
                {
                    applyRoot(list, command.indirect.root);
                }
                for (uint32_t i = 0; i < command.indirect.count; ++i)
                {
                    if (command.indirect.drawRecord != 0)
                    {
                        applyDrawRecord(list, command.indirect.drawRecord + uint64_t{ i } * recordStride);
                    }
                    {
                        // The validation layer autoreleases in a draw it checks, so each draw holds a pool.
                        const CommandPool pool(list.state.commandPools);
                        if (indexed)
                        {
                            encoder->drawIndexedPrimitives(
                                command.indirect.primitive,
                                command.indirect.indexType,
                                command.indirect.indices,
                                command.indirect.indexLength,
                                command.indirect.record + uint64_t{ i } * sizeof(MTL::DrawIndexedPrimitivesIndirectArguments)
                            );
                        }
                        else
                        {
                            encoder->drawPrimitives(
                                command.indirect.primitive, command.indirect.record + uint64_t{ i } * sizeof(MTL::DrawPrimitivesIndirectArguments)
                            );
                        }
                    }
                    core::noteNativeCall(list.core);
                }
            }
            else
            {
                ROJORHI_INTERNAL_ASSERT(
                    command.kind == PrefixKind::Execute || command.kind == PrefixKind::MeshExecute, "a prefix entry that is no counted draw is replayed as one"
                );
                // The validation layer autoreleases in a draw it checks, so each counted draw holds a pool, as a direct draw does.
                const CommandPool pool(list.state.commandPools);
                // The setup wrote the range: the records below the count, which the preceding barrier made visible.
                encoder->executeCommandsInBuffer(command.execute.buffer, command.execute.range);
                core::noteNativeCall(list.core);
            }
            list.encoders.markWork();
            // A mesh draw's barrier held back the object and mesh stages, which the draw spends whether or not its pipeline has
            // a task entry.
            list.encoders.markRan(mesh ? MTL::StageObject | MTL::StageMesh | MTL::StageFragment : MTL::StageVertex | MTL::StageFragment);
        }
    } // namespace metal4

    void CommandList::beginRenderPass(const RenderPassDesc& desc) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::beginPass(list.core, desc);
        // No encoder opens: the render encoder waits for the first command that needs it, so the compute encoder ends here.
        list.encoders.close(list.core);
        // The pass unbinds the pipeline, the compute one included.
        list.draw.compute = nullptr;
        // The pass's scope is a debug group on the command buffer, as a scope outside a pass is; its label, or the default
        // the core gave it, names the encoders inside the pass.
        metal4::ListState& state = list.state;
        if (state.markers)
        {
            NS::String* string = state.makeGroupLabel(list.core.scopeLog.back().label, "rojorhi.pass.unnamed");
            {
                const metal4::AutoreleasePool pool;
                state.commandBuffer->pushDebugGroup(string);
            }
            core::noteNativeCall(list.core);
            state.scopeLabels.push_back(string);
        }
        // The pair is claimed now and written on the pass's render encoder: the begin timestamp at its start, so the
        // pass's duration excludes the kernels of leading counted draws ahead of it. A command buffer's timestamp
        // between encoders would slow the render encoder's draws.
        const uint32_t pair = metal4::claimPair(list);
        // A record's payload is fixed from creation to retirement, so each texture is read with a lock-free lookup.
        const auto& textures = list.core.device->pool<Texture>();
        metal4::DrawState& draw = list.draw;
        draw.colors.clear();
        for (const ColorAttachment& attachment : desc.colors)
        {
            const auto* resolve = attachment.resolve.bits == 0 ? nullptr : static_cast<const MTL::Texture*>(textures.native(attachment.resolve));
            draw.colors.push_back(
                metal4::PassColor{ .texture = static_cast<const MTL::Texture*>(textures.native(attachment.texture)),
                                   .mip = attachment.mip,
                                   .layer = attachment.layer,
                                   .load = attachment.load,
                                   .store = attachment.store,
                                   .clear = attachment.clear,
                                   .clearUint = attachment.clearUint,
                                   .resolve = resolve }
            );
        }
        draw.depth = {};
        if (desc.depth.texture.bits != 0)
        {
            const DepthAttachment& depth = desc.depth;
            const auto* texture = static_cast<const MTL::Texture*>(textures.native(depth.texture));
            draw.depth = metal4::PassDepth{ .texture = texture,
                                            .mip = depth.mip,
                                            .layer = depth.layer,
                                            .load = depth.load,
                                            .store = depth.store,
                                            .clearDepth = depth.clearDepth,
                                            .stencil = core::hasStencilPlane(metal4::formatOf(texture->pixelFormat())),
                                            .stencilLoad = depth.stencilLoad,
                                            .stencilStore = depth.stencilStore,
                                            .clearStencil = depth.clearStencil };
        }
        draw.passOpen = true;
        draw.passBegin = pair;
    }

    void CommandList::endRenderPass() noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::endPass(list.core);
        // A pass that recorded nothing opens its encoder now, so its load and store actions run; that encoder writes both
        // timestamps.
        MTL4::RenderCommandEncoder* encoder = metal4::ensureRender(list);
        // The end timestamp goes on the pass's encoder, after the fragment stage of all its work.
        metal4::writeInPass(list, encoder, metal4::popPairEnd(list));
        // The pass's render encoder stays open, running no further command, so a barrier the list still owes at its end can
        // be carried on it; the next encoder, a scope boundary or `end` ends it.
        list.encoders.linger();
        metal4::ListState& state = list.state;
        if (state.markers)
        {
            state.commandBuffer->popDebugGroup();
            core::noteNativeCall(list.core);
            state.scopeLabels.back()->release();
            state.scopeLabels.pop_back();
        }
        list.draw.endPass();
    }

    void CommandList::colorReadBarrier() noexcept
    {
        // Metal orders fragments at a pixel in draw order and has no intra-pass barrier for the fragment stage.
        core::colorReadBarrier(CommandListImpl::of(*this).core);
    }
} // namespace rojoRHI
