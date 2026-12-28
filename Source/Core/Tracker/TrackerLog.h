//----------------------------------------------------------------------------------------------------------------------
/// @file TrackerLog.h
/// @brief Declares the log of tracker events a command list keeps, the uses and barriers it logs, and the recording hooks that append to it.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Tracker/TrackerState.h"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <variant>
#include <vector>

namespace rojoRHI::core {
    using LayoutSet = uint16_t;

    constexpr LayoutSet layoutSet(std::initializer_list<Layout> layouts)
    {
        LayoutSet set = 0;
        for (const Layout layout : layouts)
        {
            set = static_cast<LayoutSet>(set | (1u << static_cast<uint32_t>(layout)));
        }
        return set;
    }

    constexpr bool holds(LayoutSet set, Layout layout)
    {
        return (set & (1u << static_cast<uint32_t>(layout))) != 0;
    }

    // The entry's rule, reported ahead of the general ones. A texture use reports it when its subresources are in no layout
    // of its set; an indirect read reports it when no barrier since the last write of its bytes on the queue has a
    // destination that includes `IndirectArgs`.
    enum class UseRule : uint8_t
    {
        None,                // A buffer use other than an indirect read: buffers have no layout.
        Sync0004,            // A declared shader access (VU-rojo-sync-0004).
        Cmd0007,             // A color attachment without `readInPass` or a resolve target at `beginRenderPass` (VU-rojo-cmd-0007).
        Cmd0081,             // A color attachment with `readInPass` at `beginRenderPass` (VU-rojo-cmd-0081).
        Cmd0010,             // A depth-stencil attachment at `beginRenderPass` (VU-rojo-cmd-0010).
        Cmd0054,             // Either texture of `copyTexture` (VU-rojo-cmd-0054).
        Cmd0067,             // The destination of `copyBufferToTexture` (VU-rojo-cmd-0067).
        Cmd0069,             // The source of `copyTextureToBuffer` (VU-rojo-cmd-0069).
        Cmd0072,             // The range of `clearTexture` (VU-rojo-cmd-0072).
        Upscale0016,         // An input or the output of `upscale` (VU-rojo-upscale-0016).
        Indirect0005Records, // The records `drawIndirect` reads (VU-rojo-indirect-0005).
        Indirect0005Count,   // The count `drawIndirect` reads (VU-rojo-indirect-0005).
        Indirect0011Records, // The records `drawIndexedIndirect` reads (VU-rojo-indirect-0011).
        Indirect0011Count,   // The count `drawIndexedIndirect` reads (VU-rojo-indirect-0011).
        Indirect0017Records, // The records `drawMeshTasksIndirect` reads (VU-rojo-indirect-0017).
        Indirect0017Count,   // The count `drawMeshTasksIndirect` reads (VU-rojo-indirect-0017).
        Indirect0020Records  // The record `dispatchIndirect` reads (VU-rojo-indirect-0020).
    };

    // A row of chapter 09's "Accesses commands make", an upscaler use of chapter 12 or a declared access of chapter 14.
    // Exactly one of `buffer` and `texture` is not null.
    struct UseEvent
    {
        Buffer buffer = {};
        uint64_t offset = 0;
        uint64_t size = kWholeSize;
        Texture texture = {};
        SubresourceRange range;
        Stage stage = Stage::None;
        Access access = Access::None;
        LayoutSet layouts = 0;
        UseRule rule = UseRule::None;
        // A copy's texels in each subresource of `range`, which the sparse mapping rule judges per tile; empty for whole
        // subresources.
        std::optional<TexelBox> box;
    };

    using TrackerEvent = std::variant<UseEvent, GlobalBarrier, BufferBarrier, TextureBarrier>;

    constexpr UseEvent textureUse(Texture texture, const SubresourceRange& range, Stage stage, Access access, LayoutSet layouts, UseRule rule)
    {
        return UseEvent{ .texture = texture, .range = range, .stage = stage, .access = access, .layouts = layouts, .rule = rule };
    }

    constexpr UseEvent regionUse(Texture texture, const TextureRegion& region, Access access, LayoutSet layouts, UseRule rule)
    {
        const SubresourceRange range{ .baseMip = region.mip, .mipCount = 1, .baseLayer = region.layer, .layerCount = region.layers };
        UseEvent use = textureUse(texture, range, Stage::Copy, access, layouts, rule);
        use.box = TexelBox{ .offset = region.offset, .extent = region.extent };
        return use;
    }

    constexpr UseEvent bufferUse(Buffer buffer, uint64_t offset, uint64_t size, Stage stage, Access access, UseRule rule = UseRule::None)
    {
        return UseEvent{ .buffer = buffer, .offset = offset, .size = size, .stage = stage, .access = access, .rule = rule };
    }
} // namespace rojoRHI::core

namespace rojoRHI::core {
    struct CommandListCore;

    // A draw or dispatch that ran. One that declared no access logs no event of its own, so the tracker sees it only here.
    struct WorkRecord
    {
        uint64_t command = 0;
        bool dispatch = false;
        bool declared = false;
    };

    // Only a list of a device created with validation appends to it, and only in a Debug build; `Queue::submit` replays it.
    struct TrackerLog
    {
        std::vector<TrackerEvent> events;
        // The command of each event, at the same index. Every entry that logs counts its own command first, so the uses of one
        // command, and the records of one barrier call, share a value and no other event does.
        std::vector<uint64_t> commands;
        uint64_t command = 0;
        // The attachment uses of the open render pass, whose accesses its draws complete; empty outside a pass.
        std::vector<uint32_t> passUses;
        // Each referenced object once, holding a count in its record that submission or recycling removes.
        std::unordered_set<uint64_t> rootRefs;
        std::unordered_set<uint64_t> addrRefs;
        std::unordered_set<uint64_t> otherRefs;
        // The swapchain images in `otherRefs`, which replay checks are still the swapchain's (VU-rojo-present-0019). Releasing
        // the counts keeps it; `beginList` clears it with the rest of the log, so a recycled list names no earlier image.
        std::vector<Texture> images;
#ifndef NDEBUG
        // In recording order; it leaves `events` and `commands` as they are. Advice exists in a Debug build only.
        std::vector<WorkRecord> work;
        // Replay collects it under the tracker's lock and `releaseSubmitted` emits it after the lock is released.
        std::vector<std::string> advice;
#endif
    };

    void logUseChecked(CommandListCore& list, const UseEvent& use);

    void logBarriersChecked(
        CommandListCore& list, std::span<const GlobalBarrier> globals, std::span<const BufferBarrier> buffers, std::span<const TextureBarrier> textures
    );

    void logPassChecked(CommandListCore& list, const RenderPassDesc& desc);

    void endPassLogChecked(CommandListCore& list);

    // A buffer use of no bytes is not logged. Inline, so a Release build compiles the call to nothing; a device without
    // validation logs nothing. The other hooks below are inline for the same reason.
    inline void logUse([[maybe_unused]] CommandListCore& list, [[maybe_unused]] const UseEvent& use)
    {
#ifndef NDEBUG
        logUseChecked(list, use);
#endif
    }

    // The globals, then the buffer barriers, then the texture barriers.
    inline void logBarriers(
        [[maybe_unused]] CommandListCore& list,
        [[maybe_unused]] std::span<const GlobalBarrier> globals,
        [[maybe_unused]] std::span<const BufferBarrier> buffers,
        [[maybe_unused]] std::span<const TextureBarrier> textures
    )
    {
#ifndef NDEBUG
        logBarriersChecked(list, globals, buffers, textures);
#endif
    }

    // Runs after `beginPass` sets the pass state. Each attachment use holds its load and store accesses; `logDraw` adds the
    // draws'.
    inline void logPass([[maybe_unused]] CommandListCore& list, [[maybe_unused]] const RenderPassDesc& desc)
    {
#ifndef NDEBUG
        logPassChecked(list, desc);
#endif
    }

    void noteDrawOrderChecked(CommandListCore& list);

    // Checks VU-rojo-cmd-0085 to 0087 and updates the open pass's color-read and write masks. Called for every draw,
    // zero-count draws included, because the ordering rules hold regardless of draw counts.
    inline void noteDrawOrder([[maybe_unused]] CommandListCore& list)
    {
#ifndef NDEBUG
        noteDrawOrderChecked(list);
#endif
    }

    void logDrawChecked(CommandListCore& list);

    // Adds a blended color target's read and the depth and stencil writes. It reads the pipeline `bindPipeline` cached on the
    // list, so it takes no lock.
    inline void logDraw([[maybe_unused]] CommandListCore& list)
    {
#ifndef NDEBUG
        logDrawChecked(list);
#endif
    }

    inline void endPassLog([[maybe_unused]] CommandListCore& list)
    {
#ifndef NDEBUG
        endPassLogChecked(list);
#endif
    }
} // namespace rojoRHI::core
