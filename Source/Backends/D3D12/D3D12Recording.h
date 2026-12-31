//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Recording.h
/// @brief Declares the native state and pools of D3D12 command lists, enhanced-barrier lowering, scopes and timestamp queries.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Records.h"
#include "Core/ScopeLog.h"
#include "D3D12Common.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI::d3d12 {
    struct TexturePayload;

    enum class SingleBarrier : uint8_t
    {
        None, // The last batch held several records, or the list has recorded none.
        Global,
        Buffer,
        Texture,
    };

    // The list's own, so recording takes no lock; grown, never shrunk. They hold the last batch until the next clears
    // them and, when it was one record, that record: a batch that repeats it sends the arrays again unlowered, in a later
    // recording of the list too. A lowering reads only the list's queue type, which its pool fixes, and payloads, which
    // are fixed while their resources live, and a handle's bits name one resource for the pool's whole life.
    struct BarrierScratch
    {
        std::vector<D3D12_GLOBAL_BARRIER> globals;
        std::vector<D3D12_BUFFER_BARRIER> buffers;
        std::vector<D3D12_TEXTURE_BARRIER> textures;
        SingleBarrier single = SingleBarrier::None; // Kept across recordings.
        GlobalBarrier lastGlobal;
        BufferBarrier lastBuffer;
        TextureBarrier lastTexture;
        // Set when `single == SingleBarrier::Texture` names a swapchain image on a Compute list.
        TexturePayload* lastSwapchainPayload = nullptr;
    };

    struct SwapchainBarrierNote
    {
        TexturePayload* payload = nullptr;
        bool fromUndefined = false;
    };

    // Records each swapchain image barriered by a Compute list, in first-seen order, and whether its first barrier in the
    // list started from `Layout::Undefined`. Holds two entries inline, counted by `ListState::swapchainInlineCount`, and
    // spills any further entries to `overflow` so no image is dropped. Reset at each Compute acquisition.
    struct SwapchainBarrierNotes
    {
        static constexpr size_t kInlineCapacity = 2;

        std::array<SwapchainBarrierNote, kInlineCapacity> inlineEntries = {};
        std::vector<SwapchainBarrierNote> overflow;
    };

    enum class AccessTarget : uint8_t
    {
        Global,
        Buffer,         // A buffer with no raw UAV.
        WritableBuffer, // A `ShaderWrite` buffer, which the fill kernel writes through its raw UAV.
        Texture         // The side's layout decides how shader reads lower.
    };

    // The union of chapter 09's row for each bit, SYNC_DRAW | SYNC_EXECUTE_INDIRECT | SYNC_RESOLVE for every bit of
    // `AllGraphics`, SYNC_ALL for `All` and SYNC_NONE for none. `Copy` lowers as `copyStageSync(type)` does.
    D3D12_BARRIER_SYNC syncOf(Stage stages, QueueType type);

    // Copies, the fill kernel and clears on a Graphics list; copies, the fill kernel and unordered-access clears on a
    // Compute list; copies alone on a Copy list.
    D3D12_BARRIER_SYNC copyStageSync(QueueType type);

    // `layout` matters for a texture only: shader reads in `ShaderWrite` lower to unordered access, and a side in
    // `Undefined` names no access. A `CopyWrite` on a global barrier or a writable buffer adds unordered access for the
    // fill kernel.
    D3D12_BARRIER_ACCESS accessOf(Access access, AccessTarget target, Layout layout);

    // Drops the bits of `sync` compatible with no bit of `access`: the debug layer rejects a side whose sync names a
    // scope its access never runs in. A side with no access drops only the unordered-access clear's scope; SYNC_NONE
    // and SYNC_ALL stay, and a sync narrowed to nothing widens to SYNC_ALL.
    D3D12_BARRIER_SYNC narrowSync(D3D12_BARRIER_SYNC sync, D3D12_BARRIER_ACCESS access);

    // `ShaderRead` and `DepthStencilRead` lower to the generic LAYOUT_SHADER_RESOURCE, which direct and compute queues
    // share.
    D3D12_BARRIER_LAYOUT layoutOf(Layout layout);

    D3D12_BARRIER_SUBRESOURCE_RANGE rangeOf(const TexturePayload& payload, const SubresourceRange& range);
} // namespace rojoRHI::d3d12

namespace rojoRHI {
    struct CommandListImpl;
} // namespace rojoRHI

namespace rojoRHI::d3d12 {
    // The native begin of the scope the core recorded last on `list`: its PIX event with `label`, empty for the core's
    // default, widened into the list's scratch, when the device marks scopes, and the timestamp query that
    // begins the pair it claims, whose first index it pushes on the list's open pairs and encodes in the record. An
    // untimed scope pushes `core::kNoTimestamp`. Each native call counts once.
    void beginNativeScope(CommandListImpl& list, std::string_view label);

    // The native end of the innermost scope open on `list`: the timestamp query that ends its pair, when it is timed,
    // then the end of its PIX event, when the device marks scopes. Pops the pair; each native call counts once.
    void endNativeScope(CommandListImpl& list);
} // namespace rojoRHI::d3d12

namespace rojoRHI {
    struct CommandListImpl;
    struct DeviceImpl;
} // namespace rojoRHI

namespace rojoRHI::d3d12 {
    // Each queue's tick frequency is read at creation and fixed for the device's life. Only the scope-timing hook reads
    // and writes this state after creation.
    class Timestamps
    {
      public:
        // Reads each queue's tick frequency, the Copy queue's only when the device reports copy-queue timestamps.
        // Counts nothing.
        Result<void> create(DeviceImpl& impl);

        void release();

        // 0 when the queue writes none.
        double frequency(QueueType type) const;

        // A record without a timestamp, or an end before its begin, gives zero. The first queue of a retired frame that
        // reports an untimed scope logs one warning naming the frame and the reason; the frame's other queues log none.
        void resolve(DeviceImpl& impl, uint32_t slot, std::span<const core::ScopeRecord> records, std::span<ScopeTiming> report);

      private:
        std::array<double, 3> m_frequency = {}; // Indexed by `QueueType`; 0 for a queue that writes none.
        // One time base for each queue type's begin times, used under the scope log's lock.
        std::array<core::ScopeClock, 3> m_clocks;
        uint64_t m_warnedFrame = 0;
    };

    // The list's own, so recording takes no lock. Heaps of one size, each with a readback buffer it resolves into, are
    // made when a recording first needs one more and kept for later recordings. The size starts at `kHeapQueries`; a
    // recording that follows one which needed more than one heap releases them and makes one heap of the power of two
    // that holds every query that recording claimed, so a list that keeps its scopes from frame to frame resolves once
    // per recording. A scope's pair begins at the even index and ends at the odd one; a pair never straddles two heaps.
    struct ListTimestamps
    {
        static constexpr uint32_t kHeapQueries = 256;     // The first heap size: 128 scopes.
        static constexpr uint32_t kMaxQueries = 1u << 16; // Per recording; the scopes past them go untimed.
        static constexpr uint32_t kMaxOrdinal = 0xFFFF;   // The highest list ordinal a scope's timestamp encodes.

        struct Heap
        {
            Com<ID3D12QueryHeap> queries; // Of the copy-queue type on a Copy list.
            Com<ID3D12Resource> readback;
            const uint64_t* mapped = nullptr; // Mapped while the list lives.
        };

        // Decided at the recording's first claim from the device, the list's ordinal and its queue type, none of which
        // changes while the pooled list lives. An open gate is decided again at each recording, which also releases the
        // last recording's extra heaps; a closed one stays closed, so a list that times nothing claims nothing and
        // keeps no `open` entry for the rest of its life.
        enum class Gate : uint8_t
        {
            Unknown,
            Open,
            Closed,
        };

        std::vector<Heap> heaps;
        uint32_t next = 0;
        uint32_t previous = 0; // The queries the list's last recording claimed.
        // Each heap holds `1 << heapShift` queries: `kHeapQueries` until the list grows them.
        uint32_t heapShift = static_cast<uint32_t>(std::countr_zero(kHeapQueries));
        Gate gate = Gate::Unknown;  // Reset at each acquisition unless closed.
        std::vector<uint32_t> open; // Innermost last; `core::kNoTimestamp` for an untimed scope.

        uint32_t heapQueries() const
        {
            return 1u << heapShift;
        }

        // The heap that holds `query`, and the query's index in it.
        const Heap& heapOf(uint32_t query) const
        {
            return heaps[query >> heapShift];
        }

        uint32_t indexOf(uint32_t query) const
        {
            return query & (heapQueries() - 1);
        }

        // `core::kNoTimestamp` on a device created without `DeviceDesc::scopeTimings`, once the recording has claimed
        // `kMaxQueries` queries, when the list's ordinal exceeds `kMaxOrdinal`, or on a Copy list of a device without
        // copy-queue timestamps. A pair that needs one more heap makes it and its readback buffer, counting two
        // `nativeCreateCalls`, one `gpuAllocations` and the mapping's one `nativeHostCalls`; a refused creation logs
        // and aborts, in every build. A recording's first claim, after a recording that needed more than one heap,
        // releases the heaps first, counting two `nativeCreateCalls` each. Takes no lock.
        uint32_t claimPair(CommandListImpl& list);

        // At each acquisition, after the native list's `Reset`. The heaps stay. The frame wait before the slot's reuse
        // read the last recording's ticks, so the heaps are free to release from here on.
        void reset();

        // The pair's ticks; `std::nullopt` when the end precedes the begin. Reads the heaps of the recording that claimed
        // `pair`, which the next recording of the list may release.
        std::optional<core::ScopeTicks> ticks(uint32_t pair) const;
        // The pair's begin tick alone, for the queue's base; `std::nullopt` only when the heap is out of range.
        std::optional<uint64_t> begin(uint32_t pair) const;
    };

    // One `ResolveQueryData` per query heap the recording used, counted as one native call each; nothing without timed
    // scopes. `CommandList::end` calls it before `Close`.
    void resolveTimestamps(CommandListImpl& list);

    // `context` is the DeviceImpl.
    void scopeTimes(void* context, uint32_t slot, std::span<const core::ScopeRecord> records, std::span<ScopeTiming> report);
} // namespace rojoRHI::d3d12

namespace rojoRHI {
    struct CommandListImpl;
    struct DeviceImpl;
} // namespace rojoRHI

namespace rojoRHI::d3d12 {
    struct BufferPayload;
    struct PipelineState;
    struct SubmitTimingState;

    enum class ComputeRoot : uint8_t
    {
        None, // The first dispatch of a caller pipeline sets the global one.
        Global,
        Kernel,
        Foreign // Vendor work recorded on the list, such as an upscale.
    };

    // A handle's bits, slot, generation and tag, name one allocation for the pool's whole life: releasing a slot advances
    // its generation, and a slot whose generation reaches the limit is never reused. A payload is fixed from creation to
    // retirement. So a live handle names the payload cached for its bits, and an entry whose pipeline was destroyed
    // matches only that dead handle, never a live one. Kept across recordings, so a pooled list's first bind of a
    // pipeline it bound before reads no table. A hit reads no table either, so binding a destroyed pipeline, which
    // VU-rojo-cmd-0020 refuses in Debug and Release leaves unchecked, can read a retired payload, as a
    // list still recording after its frame retired (VU-rojo-device-0005) can.
    struct ResolvedPipelines
    {
        std::array<uint64_t, 2> handles = {}; // Newest first; 0 for an empty entry.
        std::array<const PipelineState*, 2> states = {};
    };

    // The reasons a draw has graphics state to send, one bit each of `Binding::graphicsDirty`, so a draw with nothing
    // to send tests one word. Each bit is set where its reason becomes true and cleared by the draw that settles it.
    // Another pipeline took the slot both sides share: a compute bind or dispatch, the fill kernel or vendor work.
    inline constexpr uint32_t kGraphicsPipelineDirty = 1u << 0;
    inline constexpr uint32_t kGraphicsRootDirty = 1u << 1;
    // The pass's starting stencil reference is owed and the bound pipeline reads it; `DynamicState` keeps what is owed
    // while a pipeline that reads nothing is bound, so its draws test no bit.
    inline constexpr uint32_t kStencilReferenceDirty = 1u << 2;
    inline constexpr uint32_t kBlendFactorDirty = 1u << 3; // As `kStencilReferenceDirty`, for the starting blend factor.
    // The draw-record constant b1 holds no value since the root signature was set: every slot of the root signature must
    // be set before a draw ("Using a Root Signature"), so the next direct draw writes 0 there whatever its pipeline reads.
    // An indirect draw settles it too: the runtime sets b1 to 0 after ExecuteIndirect.
    inline constexpr uint32_t kDrawIdDirty = 1u << 4;
    inline constexpr uint32_t kDirectDrawDirty = kGraphicsPipelineDirty | kGraphicsRootDirty | kStencilReferenceDirty | kBlendFactorDirty | kDrawIdDirty;
    // An indirect draw's command signature writes b1 itself, so its flush leaves b1 to ExecuteIndirect.
    inline constexpr uint32_t kIndirectDrawDirty = kDirectDrawDirty & ~kDrawIdDirty;

    // Kept lazily: `setRoot` stores the address and marks both sides dirty, and the next draw or dispatch binds it on
    // its side. Reset at each acquisition.
    struct Binding
    {
        D3D12_GPU_VIRTUAL_ADDRESS root = 0;
        uint32_t graphicsDirty = kDrawIdDirty;
        bool computeRootDirty = false;
        // The native list holds no global graphics root signature: a Graphics list from acquisition, any list after
        // vendor work. The next graphics `setPipeline` sets it, so a list that binds no graphics pipeline sends none.
        bool graphicsSignatureOwed = false;
        // The device's shader-visible heaps are set on the native list. The first command that reads them sets them, so
        // a list that only copies, uploads or fills sends no `SetDescriptorHeaps`.
        bool heapsSet = false;
        ComputeRoot computeRoot = ComputeRoot::None;
        ID3D12PipelineState* computePipeline = nullptr;
        ID3D12PipelineState* graphicsPipeline = nullptr;
        const PipelineState* pipeline = nullptr;

        bool dirty(uint32_t reasons) const
        {
            return (graphicsDirty & reasons) != 0;
        }
    };

    // What the native list of a Graphics list holds, so a pass's starting values, the setters, `setPipeline` and the
    // indexed draws send a native call only for a change; an empty optional is unknown. Reset at each acquisition,
    // since a native list's state across `Reset` is unknown; render passes leave it, so it carries from one pass to the
    // next.
    struct DynamicState
    {
        std::optional<uint8_t> stencilReference;
        std::optional<std::array<float, 4>> blendFactor;
        // The open pass's starting stencil reference, 0, is owed: the native list holds another or an unknown value and
        // no draw has read it since the pass began. A pass begins with no pipeline bound, so `setPipeline` marks
        // `kStencilReferenceDirty` for a pipeline that reads it, and that pipeline's first draw sends it;
        // `setStencilReference` settles it.
        bool stencilReferenceOwed = false;
        bool blendFactorOwed = false; // As `stencilReferenceOwed`, for the starting blend factor of zeros.
        // Constant, slope-scaled and clamp; zero at each pass. The native list holds them while the bound pipeline has
        // `depthBias`.
        std::array<float, 3> depthBias = {};
        std::optional<D3D12_VIEWPORT> viewport;
        std::optional<D3D12_RECT> scissor;
        // Undefined while unknown.
        D3D_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
        // A zero location while unknown, which no buffer has.
        D3D12_INDEX_BUFFER_VIEW indexBuffer = {};
        Buffer indexHandle; // Null while unknown.
        IndexType indexType = IndexType::UInt32;
    };

    // The arena page of the list's last upload, read from its payload once per page, so an upload writes nothing here
    // and a root anywhere in that page, as `pushRoot` binds, resolves without a lookup in the heap directory: an
    // address whose `lo` is the page's raw-view index names that page, which lives until the device is destroyed. Reset
    // at each acquisition.
    struct LastUpload
    {
        Buffer page;                        // Null until the list's first upload.
        uint32_t viewIndex = 0;             // The page's raw-view index, the `lo` of each of its addresses; 0 while none.
        D3D12_GPU_VIRTUAL_ADDRESS base = 0; // The page's GPU base address; 0 while none.
    };

    // Each by the view-heap index of its raw SRV.
    struct IndirectBuffers
    {
        uint32_t recordsIndex = 0; // 0, the reserved slot, while unknown.
        const BufferPayload* records = nullptr;
        uint32_t countIndex = 0; // 0 also for a null count.
        const BufferPayload* count = nullptr;
    };

    // The list's own, so recording allocates nothing and the resolve parameters `BeginRenderPass` points at stay where
    // they are until `EndRenderPass`. Rewritten at each pass that does not repeat the description it holds.
    struct PassStorage
    {
        // The first `targetCount` used.
        std::array<D3D12_RENDER_PASS_RENDER_TARGET_DESC, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> targets = {};
        // The first `resolveCount` used, in target order.
        std::array<D3D12_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> resolves = {};
        // Moves each resolve target to LAYOUT_RESOLVE_DEST before the pass; `EndRenderPass` reverses it in place, so
        // after the pass it holds the barrier back to LAYOUT_RENDER_TARGET.
        std::array<D3D12_TEXTURE_BARRIER, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> resolveBarriers = {};
        D3D12_RENDER_PASS_DEPTH_STENCIL_DESC depth = {};
        uint32_t targetCount = 0;
        uint32_t resolveCount = 0;
        bool hasDepth = false;
        // The caller's attachments the description was made from, so a pass that repeats them reuses it, in a later
        // recording of the list too: a handle's bits name one texture for the pool's whole life and its payload is fixed
        // while it lives, so equal attachments of live textures describe the same native pass.
        std::array<ColorAttachment, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> colors = {};
        DepthAttachment depthAttachment = {};
        // False until the list's first pass, and after a pass with a resolve, whose barriers `EndRenderPass` reverses in
        // place.
        bool reusable = false;
    };

    // Created when its frame slot's pool grows and kept while the pool hands the list out again. Everything recording
    // touches is the list's own, so recording takes no lock. The fields acquisition writes or reads come first, so a
    // recording starts on few cache lines.
    struct ListState
    {
        Com<ID3D12CommandAllocator> allocator; // Reset when its frame slot is reused.
        Com<ID3D12GraphicsCommandList9> list;  // Reset at each acquisition, closed by `CommandList::end`.
        // Receives the recording's first and last timestamps; null for none.
        SubmitTimingState* submitTiming = nullptr;
        uint64_t submitPair = 0;
        QueueType type = QueueType::Graphics;
        uint32_t frameSlot = 0;
        uint32_t ordinal = 0;
        // Number of inline entries in `swapchainBarriers` (nonzero whenever any image was noted, including when
        // `overflow` holds further entries). Kept beside `type` in the leading cache line so acquisition and Compute
        // submission read no later cache line on an ordinary list.
        uint32_t swapchainInlineCount = 0;
        Binding binding;
        // The payloads of the last two pipelines `setPipeline` bound, so a list that alternates two reads no table. Kept
        // across recordings, unlike `Binding`.
        ResolvedPipelines resolved;
        LastUpload upload;
        // So a repeated command finds them without the heap directory. Reset at each acquisition.
        IndirectBuffers indirect;
        DynamicState dynamic;
        ListTimestamps timestamps;
        std::string label;
        std::wstring scratch;
        // Kept across recordings: a scope with the label of the one before it widens nothing.
        std::wstring eventLabel;
        std::string eventSource;
        // Kept across recordings, as the pass description is: a batch of one record that repeats the list's last one,
        // in an earlier recording too, sends the lowering again.
        BarrierScratch barriers;
        PassStorage pass;
        SwapchainBarrierNotes swapchainBarriers;
    };

    // Those taken since the slot was reused come first; the rest wait to be reused.
    struct ListPool
    {
        std::mutex mutex; // Acquisition is free-threaded.
        std::vector<std::unique_ptr<CommandListImpl>> lists;
        size_t used = 0;
    };

    // A device's list pools, one per frame slot and `QueueType`; a device uses its first `framesInFlight` slots.
    class ListPools
    {
      public:
        // A list the pool grows by is one explicit allocation, counted in `cpuAllocations`, with its own allocator and
        // a closed native list, both named `rojorhi.list.<slot>.<graphics|compute|copy>.<ordinal>` and counted as one
        // `nativeCreateCalls` each; a refused creation logs and aborts, in every build. The pool's mutex is a leaf
        // lock: acquisition is not recording.
        CommandListImpl& acquire(DeviceImpl& impl, uint32_t slot, QueueType type);

        // Once the slot's frame has retired. Resets each list's allocator, one `nativeHostCalls` per list; a refused
        // reset logs and aborts, in every build.
        void reset(DeviceImpl& impl, uint32_t slot);

        // Takes the pool's mutex, so it serves the retire hooks, never recording.
        CommandListImpl& at(uint32_t slot, QueueType type, uint32_t ordinal);

        // Every list the pools have made, taking each pool's mutex in turn; for the harness's parity recorder
        // (NativeHandles.h), never while a list is recorded.
        std::vector<const CommandListImpl*> all() const;

      private:
        mutable std::array<std::array<ListPool, 3>, 3> m_slots; // Indexed by frame slot, then by `QueueType`.
    };

    // Read from the list's core without a lock.
    DeviceImpl& deviceOf(const CommandListImpl& list);

    // Each native call only where the native list holds something else: the global root signature at the first dispatch
    // or after a backend kernel or vendor work switched it, the bound pipeline after another displaced it, and the root
    // block after `setRoot` or a root signature switch. A compute pipeline must be bound.
    void flushCompute(CommandListImpl& list);

    // Each native call only where the native list holds something else: the bound pipeline, with its recorded depth
    // bias when it has `depthBias`, after another displaced it, the root block after `setRoot` or a root signature
    // switch, the pass's owed starting values the pipeline reads, and, where `reasons` holds `kDrawIdDirty`, 0 to the
    // draw-record constant. `reasons` is `kDirectDrawDirty` or `kIndirectDrawDirty`; a draw with none of them set
    // returns after one test. A graphics or mesh pipeline must be bound, and the global root signature is the graphics
    // `setPipeline`'s to set.
    void flushGraphics(CommandListImpl& list, uint32_t reasons);

    // Vendor work may have set its own descriptor heaps, root signatures and pipeline. The device's heaps are set again
    // at once, one native call, so every later reader finds them as `Binding::heapsSet` says. The rest is marked
    // unknown, so a root signature set later follows the heaps: the global root signature of each side, owed to the
    // next graphics `setPipeline` and the next dispatch, both root blocks, the draw-record constant b1, the pipeline
    // slot and the topology.
    void resumeAfterVendorWork(CommandListImpl& list);

    // Sets the device's view and sampler heaps on the native list, one native call. Shaders index both directly, so
    // D3D12 needs them set before a root signature that indexes them is (HLSL SM 6.6 dynamic resources): a first
    // global root signature of either side, and a storage clear, call this first unless `Binding::heapsSet` says so.
    void setHeaps(CommandListImpl& list);

    // Unless the native list holds that view. Every indexed draw, direct or indirect, binds its buffer here, so draws
    // of one buffer share the view and a draw of the buffer and type the list holds reads no payload.
    void applyIndexBuffer(CommandListImpl& list, Buffer indices, IndexType type);

    // Records `payload` on a Compute list if not already noted, preserving whether its first barrier started from
    // `Layout::Undefined`.
    void noteSwapchainImage(ListState& state, TexturePayload* payload, bool fromUndefined);
} // namespace rojoRHI::d3d12
