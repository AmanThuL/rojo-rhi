//----------------------------------------------------------------------------------------------------------------------
/// @file Recording.h
/// @brief Declares a command list's recording state, scopes and access declarations, and the checks of its copies, passes, draws, dispatches and barriers.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/ScopeLog.h"
#include "Core/Tracker/TrackerLog.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI::core {
    enum class ListState : uint8_t
    {
        Recording,
        Ended,
        Submitted
    };

#ifndef NDEBUG
    // The pass and pipeline state only the Debug-tier checks and the tracker read, so a Release list holds and writes
    // neither.
    struct PassState
    {
        std::vector<Format> colors;
        Format depthFormat = Format::Undefined; // `Undefined` for none.
        uint32_t samples = 1;                   // Of every attachment except a resolve target.
        Rect2D area;
        bool viewportSet = false;         // Since the pass began.
        bool scissorSet = false;          // Since the pass began.
        uint32_t readInPassMask = 0;      // Bit `i` is set when color attachment `i` has `readInPass`.
        uint32_t writtenSinceBarrier = 0; // Bit `i` is set when a draw since the last colorReadBarrier can write attachment `i`; validating devices only.
        uint32_t readSinceBarrier = 0;    // Bit `i` is set when a draw since the last colorReadBarrier reads attachment `i`; validating devices only.
        bool hadColorReadBarrier = false; // Whether the open pass has recorded a colorReadBarrier; validating devices only.
    };

    struct BoundPipeline
    {
        bool bound = false;
        PipelineKind kind = PipelineKind::Graphics;
        uint32_t stages = 0;                                 // Bit `1 << ShaderStage` per stage the pipeline has.
        PrimitiveClass primitive = PrimitiveClass::Triangle; // Of a vertex pipeline.
        bool depthBias = false;
        uint32_t blendMask = 0;   // Bit `i` is set when color target `i` blends.
        uint32_t colorReads = 0;  // Bit `i` is set when the fragment entry reads color attachment `i`.
        uint32_t colorWrites = 0; // Bit `i` is set when color target `i`'s writeMask is not `None`.
        bool depthWrite = false;
        bool stencilWrite = false; // Some stencil operation is not `Keep`.
    };
#endif

    // The fields that hold no container and no string: `beginList` resets them all with one assignment of
    // `ListFields{}`. A field that owns memory belongs in `CommandListCore`, which clears each of its own by name.
    struct ListFields
    {
        DeviceCore* device = nullptr;
        QueueType type = QueueType::Graphics;
        uint64_t frame = 0;
        Addr root = {};         // Null until `setRoot`.
        Buffer rootBuffer = {}; // Written in Debug on a validating device only.
        ListState state = ListState::Recording;
        bool passOpen = false;
#ifndef NDEBUG
        BoundPipeline pipeline; // Cleared by `beginRenderPass` and `endRenderPass`.
#endif
        size_t passScopeBase = 0; // Open scopes when the open pass began.
        ArenaPage page;           // Null until the first bump into the arena.
        // The list's last scope label copied into this frame's arena, shared by a scope of the same text.
        std::string_view scopeCopy;
        uint64_t pageUsedBytes = 0; // The page-relative bump cursor.
        uint64_t limit = 0;         // Bytes of `page` an `Addr` reaches.
        RecordCounts counts;        // Folded into the device at submission.
    };

    // A backend's `CommandListImpl` embeds one. Each field declared here owns memory a recycled list keeps, and
    // `beginList` clears it by name, so a field added here is added there too; the kept page alone outlives `beginList`.
    struct CommandListCore : ListFields
    {
#ifndef NDEBUG
        PassState pass; // Meaningful while `passOpen`.
#endif
        std::vector<bool> scopes; // Innermost last: true when the scope began inside a render pass.
        std::string label;
        std::vector<ScopeRecord> scopeLog;           // In begin order, for `Device::scopeTimings`.
        std::string scopeCopySource;                 // The text of `scopeCopy`, in ordinary memory, to compare against.
        std::vector<ResourceAccess> pendingAccesses; // Not yet consumed by a draw or dispatch; validating devices only.
        TrackerLog trackerLog;                       // Validating devices only, in Debug.
        // The standard page this pooled list keeps in its frame slot, by value, and the limit an `Addr` reaches on it.
        // Every backend pools lists by frame slot, so the list records in that slot each time; its first bump of a
        // recording adopts the page with no claim.
        ArenaPage keptPage;
        uint64_t keptLimit = 0;
#ifndef NDEBUG
        uint32_t keptSlot = 0;
#endif
    };

    // The tracker names each event's command by this count. Every recording entry the tracker may see calls it right
    // after `checkRecording`. Nothing in Release.
    inline void noteCommand([[maybe_unused]] CommandListCore& list)
    {
#ifndef NDEBUG
        ++list.trackerLog.command;
#endif
    }

    // A plain counter on the list: no lock, no atomic. Only a backend calls it, at each native call it records.
    inline void noteNativeCall(CommandListCore& list)
    {
        ++list.counts.nativeRecordCalls;
    }

    // Each backend defines it.
    CommandListCore& coreOf(CommandList list);

    // A backend calls it first in `Device::acquireCommandList`.
    void checkAcquire(const DeviceCore& core);

    // Resets every field while keeping the capacity of its containers. The pending accesses and the tracker log, which only
    // Debug-tier code writes, are cleared in Debug builds only, where the list is also counted as unsubmitted for
    // VU-rojo-device-0005.
    void beginList(CommandListCore& list, DeviceCore& core, QueueType type, std::string_view label);

#ifndef NDEBUG
    // Every field to its default, the color formats keeping their capacity.
    void resetPass(PassState& pass);
#endif

    // VU-rojo-cmd-0063: the one check every recording entry but `end` calls first, except `allocateFrameData`, which
    // checks the upload's own rules before it.
    void checkRecording(const CommandListCore& list);

    void endList(CommandListCore& list);

    // A backend calls it first in `Queue::submit`.
    void submitLists(DeviceCore& core, QueueType type, std::span<const CommandList> lists);

    struct ArenaAllocation
    {
        Buffer page;
        // A byte offset from the page's start, aligned to the smaller of the requested alignment and kArenaPageAlignment.
        // On a page at address zero, the offset has the requested alignment.
        uint64_t offset;
        std::byte* memory; // The page's host mapping plus `offset`.
        uint64_t address;  // The page's GPU address plus `offset`, aligned to the requested alignment.
    };

    // Stamps the page's record with the list's frame for VU-rojo-buffer-0020 in Debug, and sets the list's limit to the
    // smaller of the page's size and `Limits::maxAddrOffset`. The claim is the only point where the core locks in
    // Release recording (creating a page also takes the buffer pool's lock), so it stays out of line. A list with no
    // kept page keeps a standard page it claims.
    void claimArenaPage(DeviceCore& core, CommandListCore& list, uint64_t size, ArenaPageSource source, void* context);

    // Backends guarantee this alignment for an arena page's GPU address. An offset aligned to this or a smaller power
    // of two gives a GPU address with the same alignment. The host mapping may have any alignment.
    inline constexpr uint32_t kArenaPageAlignment = 256;

    // Zero before the list has a page.
    inline uint64_t pageUsedBytes(const CommandListCore& list)
    {
        return list.pageUsedBytes;
    }

    // The slow path of `bumpArenaPage`, out of line. A list's first bump of a recording adopts its kept page, if it has
    // one and the bump fits it, with no arena lock (a Debug build takes the buffer pool's to stamp the page's frame);
    // stamping there and not at acquisition keeps VU-rojo-buffer-0020 seeing what a claim shows. An upload larger than
    // the limit allows lands at offset zero of a new page, past that page's limit, so the next upload claims again.
    ArenaAllocation bumpArenaPageSlow(DeviceCore& core, CommandListCore& list, uint64_t size, uint32_t alignment, ArenaPageSource source, void* context);

    // Only claiming takes a lock, and in Debug adopting a kept page; a bump that ends below the list's limit, at an
    // alignment up to `kArenaPageAlignment`, is inline and makes no call. It checks nothing: `allocateFrameData`, the
    // scope recorder and the backends' kernel parameters and copies call it after their own checks.
    inline ArenaAllocation bumpArenaPage(DeviceCore& core, CommandListCore& list, uint64_t size, uint32_t alignment, ArenaPageSource source, void* context)
    {
        const uint64_t mask = uint64_t{ alignment } - 1;
        const uint64_t offset = (list.pageUsedBytes + mask) & ~mask;
        const uint64_t end = offset + size;
        if (alignment > kArenaPageAlignment || end >= list.limit) [[unlikely]]
        {
            return bumpArenaPageSlow(core, list, size, alignment, source, context);
        }
        list.pageUsedBytes = end;
        return ArenaAllocation{ list.page.buffer, offset, list.page.host + offset, list.page.address + offset };
    }

    // The checks of `allocateFrameData`, in Debug builds only.
    void checkFrameDataChecked(const DeviceCore& core, const CommandListCore& list, std::span<const std::byte> bytes, uint32_t alignment);

    // The upload's own rules come before VU-rojo-cmd-0063 on purpose: a list used after its frame ended is a submitted
    // list, and the closed frame (VU-rojo-buffer-0017) is what the caller got wrong. The backend copies `bytes` to `memory`
    // and encodes the address. Inline, so a Release upload into a page with room makes no call.
    inline ArenaAllocation allocateFrameData(
        DeviceCore& core, CommandListCore& list, std::span<const std::byte> bytes, uint32_t alignment, ArenaPageSource source, void* context
    )
    {
#ifndef NDEBUG
        checkFrameDataChecked(core, list, bytes, alignment);
#endif
        ++list.counts.frameDataUploads;
        list.counts.frameArenaBytes += bytes.size();
        return bumpArenaPage(core, list, bytes.size(), alignment, source, context);
    }

    void checkSameDevice(const DeviceCore& owner, const DeviceCore& other, std::string_view kind);
} // namespace rojoRHI::core

namespace rojoRHI::core {
    void copyBuffer(CommandListCore& list, Buffer src, uint64_t srcOffset, Buffer dst, uint64_t dstOffset, uint64_t size);

    void copyBufferToTexture(CommandListCore& list, Buffer src, const BufferTextureLayout& layout, Texture dst, const TextureRegion& region);

    void copyTextureToBuffer(CommandListCore& list, Texture src, const TextureRegion& region, Buffer dst, const BufferTextureLayout& layout);

    void copyTexture(CommandListCore& list, Texture src, const TextureRegion& srcRegion, Texture dst, const TextureRegion& dstRegion);

    void fillBuffer(CommandListCore& list, Buffer dst, uint64_t offset, uint64_t size);

    void clearTexture(CommandListCore& list, Texture texture, const SubresourceRange& range, const ClearValue& value);
} // namespace rojoRHI::core

namespace rojoRHI::core {
    void setRoot(CommandListCore& list, Addr root);

    // A direct draw or dispatch with a zero count makes no use for the validation tracker.
    void draw(CommandListCore& list, uint32_t vertices, uint32_t instances);

    void drawIndexed(CommandListCore& list, Buffer indices, IndexType type, uint32_t count, uint32_t instances, uint32_t firstIndex);

    // Whether `x * y * z` is at most `maxTotal`. Three 32-bit counts can need 96 bits, so the product is never formed.
    constexpr bool groupTotalWithin(uint32_t x, uint32_t y, uint32_t z, uint32_t maxTotal)
    {
        return z == 0 || uint64_t{ x } * y <= maxTotal / z;
    }

    void drawMeshTasks(CommandListCore& list, uint32_t x, uint32_t y, uint32_t z);

    void dispatch(CommandListCore& list, uint32_t x, uint32_t y, uint32_t z);

    void drawIndirect(CommandListCore& list, Addr args, uint32_t maxCount, Addr count);

    void drawIndexedIndirect(CommandListCore& list, Buffer indices, Addr args, uint32_t maxCount, Addr count);

    void drawMeshTasksIndirect(CommandListCore& list, Addr args, uint32_t maxCount, Addr count);

    void dispatchIndirect(CommandListCore& list, Addr args);
} // namespace rojoRHI::core

namespace rojoRHI::core {
    // Dynamic state starts unset and no pipeline is bound; the pass is a scope labeled `desc.label`, or
    // `rojorhi.pass.unnamed`.
    void beginPass(CommandListCore& list, const RenderPassDesc& desc);

    // Unbinds the pipeline.
    void endPass(CommandListCore& list);

    // Orders color attachment writes against fragment reads inside the open render pass.
    void colorReadBarrier(CommandListCore& list);

    // An empty label records `rojorhi.scope.unnamed`.
    void beginScope(CommandListCore& list, std::string_view label);

    // The scope must have begun on the same side of the pass boundary.
    void endScope(CommandListCore& list);

    void bindPipeline(CommandListCore& list, Pipeline pipeline);

    void setViewport(CommandListCore& list, const Viewport& viewport);

    void setScissor(CommandListCore& list, const Rect2D& rect);

    void setStencilReference(CommandListCore& list);

    void setBlendConstants(CommandListCore& list);

    void setPrimitiveTopology(CommandListCore& list, PrimitiveTopology topology);

    void setDepthBias(CommandListCore& list);
} // namespace rojoRHI::core

namespace rojoRHI::core {
    // Checks only the rules that need no resource state; the rules that follow resource state are the tracker's.
    void barrier(
        CommandListCore& list, std::span<const GlobalBarrier> globals, std::span<const BufferBarrier> buffers, std::span<const TextureBarrier> textures
    );
} // namespace rojoRHI::core

namespace rojoRHI::core {
    // Does nothing on a device without validation; Release checks nothing and takes no lock.
    void declareAccess(CommandListCore& list, std::span<const ResourceAccess> accesses);

    void consumeAccessesChecked(CommandListCore& list, bool dispatch, bool work);

    void checkNoPendingAccessesChecked(const CommandListCore& list);

    // Each declaration becomes a tracker use of the command unless `work` is false (a zero count); the pending set empties
    // either way. Inline, so Release compiles the call away.
    inline void consumeAccesses([[maybe_unused]] CommandListCore& list, [[maybe_unused]] bool dispatch, [[maybe_unused]] bool work)
    {
#ifndef NDEBUG
        consumeAccessesChecked(list, dispatch, work);
#endif
    }

    inline void checkNoPendingAccesses([[maybe_unused]] const CommandListCore& list)
    {
#ifndef NDEBUG
        checkNoPendingAccessesChecked(list);
#endif
    }
} // namespace rojoRHI::core

namespace rojoRHI::core {
    // With scope timings, a non-empty `label` is bumped into the list's frame-arena page unless it equals the list's
    // last copy this frame, and claims a page only when the list has no page with room; without them the caller's
    // text is kept, read only inside the recording entry. `defaultLabel` must outlive the frame. Checks nothing.
    void recordScope(CommandListCore& list, std::string_view label, std::string_view defaultLabel, uint32_t depth);
} // namespace rojoRHI::core
