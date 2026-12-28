//----------------------------------------------------------------------------------------------------------------------
/// @file TrackerLog.cpp
/// @brief Implements the recording hooks that append a command list's uses and barriers to its tracker log.
//----------------------------------------------------------------------------------------------------------------------

#include "Core/Tracker/TrackerLog.h"

#include "Base/Assert.h"
#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/Recording.h"
#include "Core/Tracker/References.h"

#include <variant>

namespace rojoRHI::core {
    namespace {
        // A load that clears or discards, or a store that discards, writes. Stencil operations count only for a format with
        // stencil, as chapter 07 ignores them otherwise; a draw's writes are `logDraw`'s to add.
        [[maybe_unused]] bool depthWrites(const DepthAttachment& depth, Format format)
        {
            const bool depthWrite = depth.load != LoadOp::Load || depth.store == StoreOp::DontCare;
            const bool stencilWrite = hasStencilPlane(format) && (depth.stencilLoad != LoadOp::Load || depth.stencilStore == StoreOp::DontCare);
            return depthWrite || stencilWrite;
        }

        [[maybe_unused]] SubresourceRange subresource(uint32_t mip, uint32_t layer)
        {
            return SubresourceRange{ .baseMip = mip, .mipCount = 1, .baseLayer = layer, .layerCount = 1 };
        }

        [[maybe_unused]] void logAttachment(CommandListCore& list, const UseEvent& use)
        {
            list.trackerLog.passUses.push_back(static_cast<uint32_t>(list.trackerLog.events.size()));
            logUseChecked(list, use);
        }
    } // namespace

    void logUseChecked([[maybe_unused]] CommandListCore& list, [[maybe_unused]] const UseEvent& use)
    {
#ifndef NDEBUG
        if (!list.device->validation())
        {
            return;
        }
        // An indirect read names its buffer by an address, which the command counted already; every other use names a handle.
        if (use.rule < UseRule::Indirect0005Records)
        {
            noteReference(list, RefKind::Handle, use.buffer);
            noteReference(list, RefKind::Handle, use.texture);
        }
        if (use.buffer.bits != 0 && use.size == 0)
        {
            return;
        }
        list.trackerLog.events.emplace_back(use);
        list.trackerLog.commands.push_back(list.trackerLog.command);
#endif
    }

    void logBarriersChecked(
        [[maybe_unused]] CommandListCore& list,
        [[maybe_unused]] std::span<const GlobalBarrier> globals,
        [[maybe_unused]] std::span<const BufferBarrier> buffers,
        [[maybe_unused]] std::span<const TextureBarrier> textures
    )
    {
#ifndef NDEBUG
        if (!list.device->validation())
        {
            return;
        }
        for (const BufferBarrier& barrier : buffers)
        {
            noteReference(list, RefKind::Handle, barrier.buffer);
        }
        for (const TextureBarrier& barrier : textures)
        {
            noteReference(list, RefKind::Handle, barrier.texture);
        }
        std::vector<TrackerEvent>& events = list.trackerLog.events;
        events.insert(events.end(), globals.begin(), globals.end());
        events.insert(events.end(), buffers.begin(), buffers.end());
        events.insert(events.end(), textures.begin(), textures.end());
        list.trackerLog.commands.resize(events.size(), list.trackerLog.command);
#endif
    }

    void logPassChecked([[maybe_unused]] CommandListCore& list, [[maybe_unused]] const RenderPassDesc& desc)
    {
#ifndef NDEBUG
        if (!list.device->validation())
        {
            return;
        }
        constexpr LayoutSet kColor = layoutSet({ Layout::ColorAttachment });
        constexpr LayoutSet kRead = layoutSet({ Layout::AttachmentRead });
        for (const ColorAttachment& color : desc.colors)
        {
            const Access access = color.load == LoadOp::Load ? Access::ColorAttachmentRead | Access::ColorAttachmentWrite : Access::ColorAttachmentWrite;
            const LayoutSet layouts = color.readInPass ? kRead : kColor;
            const UseRule rule = color.readInPass ? UseRule::Cmd0081 : UseRule::Cmd0007;
            logAttachment(list, textureUse(color.texture, subresource(color.mip, color.layer), Stage::ColorAttachment, access, layouts, rule));
            if (color.resolve.bits != 0)
            {
                // A resolve writes mip 0 and layer 0 of its target (chapter 07).
                logAttachment(list, textureUse(color.resolve, subresource(0, 0), Stage::Resolve, Access::Resolve, kColor, UseRule::Cmd0007));
            }
        }
        if (desc.depth.texture.bits != 0)
        {
            const Access access =
                depthWrites(desc.depth, list.pass.depthFormat) ? Access::DepthStencilRead | Access::DepthStencilWrite : Access::DepthStencilRead;
            logAttachment(
                list,
                textureUse(
                    desc.depth.texture,
                    subresource(desc.depth.mip, desc.depth.layer),
                    Stage::DepthStencil,
                    access,
                    layoutSet({ Layout::DepthStencilWrite }),
                    UseRule::Cmd0010
                )
            );
        }
#endif
    }

    void noteDrawOrderChecked([[maybe_unused]] CommandListCore& list)
    {
#ifndef NDEBUG
        if (!list.device->validation() || !list.pipeline.bound)
        {
            return;
        }
        const uint32_t reads = list.pipeline.colorReads;
        const uint32_t writes = list.pipeline.colorWrites;
        ROJORHI_VU(
            (list.pass.writtenSinceBarrier & reads) == 0,
            "VU-rojo-cmd-0085",
            "a draw in the list \"{}\" reads color attachment mask {:#x}, overlapping mask {:#x} written since the last colorReadBarrier",
            list.label,
            reads,
            list.pass.writtenSinceBarrier
        );
        ROJORHI_VU(
            (list.pass.readSinceBarrier & writes) == 0,
            "VU-rojo-cmd-0086",
            "a draw in the list \"{}\" writes color attachment mask {:#x}, overlapping mask {:#x} read since the last colorReadBarrier",
            list.label,
            writes,
            list.pass.readSinceBarrier
        );
        ROJORHI_VU(
            reads == 0 || list.pass.hadColorReadBarrier,
            "VU-rojo-cmd-0087",
            "a draw in the list \"{}\" reads color attachment mask {:#x} with no colorReadBarrier recorded in the open pass",
            list.label,
            reads
        );
        list.pass.writtenSinceBarrier |= writes;
        list.pass.readSinceBarrier |= reads;
#endif
    }

    void logDrawChecked([[maybe_unused]] CommandListCore& list)
    {
#ifndef NDEBUG
        if (!list.device->validation() || !list.pipeline.bound)
        {
            return;
        }
        const uint32_t reads = list.pipeline.colorReads;
        uint32_t color = 0;
        for (const uint32_t position : list.trackerLog.passUses)
        {
            UseEvent& use = std::get<UseEvent>(list.trackerLog.events[position]);
            if (use.stage == Stage::ColorAttachment)
            {
                // The pipeline's color target `color` matches the attachment `color` (chapter 06); a resolve target is no attachment.
                if ((((list.pipeline.blendMask | reads) >> color) & 1u) != 0)
                {
                    use.access = use.access | Access::ColorAttachmentRead;
                }
                ++color;
            }
            else if (use.stage == Stage::DepthStencil && (list.pipeline.depthWrite || list.pipeline.stencilWrite))
            {
                use.access = use.access | Access::DepthStencilWrite;
            }
        }
#endif
    }

    void endPassLogChecked([[maybe_unused]] CommandListCore& list)
    {
#ifndef NDEBUG
        list.trackerLog.passUses.clear();
#endif
    }
} // namespace rojoRHI::core
