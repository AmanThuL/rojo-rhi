//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Recording.h
/// @brief Declares what a Metal 4 command list owns and records into: encoders, barrier lowering, render pass state, indirect command buffers and timestamps.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "Core/ScopeLog.h"
#include "Metal4Resources.h"

#include <Foundation/Foundation.hpp>
#include <Metal/Metal.hpp>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI::metal4 {
    // Created once when the frame slot's pool grows and kept while the pool hands the list out again. Everything
    // recording touches is the list's own, so recording takes no lock. Each pointer is one retained reference.
    struct ListState
    {
        MTL4::CommandAllocator* allocator = nullptr;  // Reset when its frame slot is reused.
        MTL4::CommandBuffer* commandBuffer = nullptr; // Begun at each acquisition, ended by `CommandList::end`, committed by `Queue::submit`.
        // `buffer(1)` and `buffer(2)` hold the view and sampler tables' GPU addresses from creation.
        MTL4::ArgumentTable* table = nullptr;
        // A backend kernel binds it before each dispatch.
        MTL4::ArgumentTable* kernelTable = nullptr;
        // Kept while the next acquisition's label has the same text.
        NS::String* label = nullptr;
        std::string labelText;
        // The command buffer keeps its label across recordings, so it is set only when it changes.
        bool labelSet = false;
        std::vector<NS::String*> scopeLabels; // Innermost last.
        // Innermost last: the index of each begin entry, `core::kNoTimestamp`, or `kScopeInPass`.
        std::vector<uint32_t> scopeTimestamps;
        // Copied from the device at creation, so a recording entry reads the list's own state.
        bool commandPools = false;
        bool markers = false; // The device's `markers`.
        std::string scratch;  // NUL-terminated, made before its string is.

        // One per scope or pass of a recording, by the order in which they began, so the next recording reuses a string
        // while its text is the same. Each holds one reference.
        struct GroupLabel
        {
            std::string text;
            NS::String* string = nullptr; // Or the fallback's when the label made none.
        };

        std::vector<GroupLabel> groupLabels;
        size_t groupCursor = 0; // The scopes and passes the current recording has begun.

        // On failure it releases what it created and names the object Metal did not make.
        Result<void> create(
            MTL::Device* device, uint64_t viewTableAddress, uint64_t samplerTableAddress, uint64_t zeroRecordAddress, bool perCommandPools, bool emitMarkers
        );

        // The caller holds an autorelease pool and no queue holds work that uses them.
        void release();

        // The caller owns one reference. A string made with alloc and init is not autoreleased and needs no pool. A
        // label that is not valid UTF-8 makes no string, and a debug group needs one, so the string then holds
        // `fallback`.
        NS::String* makeGroupLabel(std::string_view label, const char* fallback);
    };
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    // A compute encoder records dispatches, copies and fills.
    inline constexpr MTL::Stages kComputeStages = MTL::StageDispatch | MTL::StageBlit;

    inline constexpr MTL::Stages kRenderStages = MTL::StageVertex | MTL::StageObject | MTL::StageMesh | MTL::StageFragment;

    // The union of chapter 09's row for each bit, with `Copy` as blit, dispatch and fragment work.
    MTL::Stages metalStages(Stage stages);

    struct BatchLowering
    {
        MTL::Stages source = 0;
        MTL::Stages destination = 0;
        MTL4::VisibilityOptions visibility = 0; // `Device` when any access is named, `ResourceAlias` for an alias.
        bool args = false;
    };

    // The lowering omits the alias visibility, which depends on the device's memory rather than on the record. The next
    // batch of one global barrier reuses it when it names the same record, as a list's batches mostly do. The initial
    // record lowers to nothing, which the initial lowering holds.
    struct LastGlobal
    {
        GlobalBarrier record;
        BatchLowering lowering;

        bool holds(const GlobalBarrier& global) const
        {
            // The record is four 32-bit fields with no padding, so its bytes compare as its fields do.
            return std::memcmp(&global, &record, sizeof(GlobalBarrier)) == 0;
        }
    };

    // A pending barrier waits at queue level for its source stages before the destination stages it still names; each
    // encoder that opens emits the part on its own stages, and the last or a trailing encoder carries the rest at
    // `CommandList::end`. An encoder-level barrier is held back until the open encoder's next command in a remaining
    // destination stage; what remains joins the pending barrier if the encoder closes first.
    struct BarrierState
    {
        MTL::Stages pendingSource = 0;
        MTL::Stages pendingDestination = 0; // Not yet emitted by any encoder; empty when none is pending.
        MTL4::VisibilityOptions pendingVisibility = 0;
        MTL::Stages openSource = 0;      // Empty when the opening emitted none.
        MTL::Stages openDestination = 0; // The open encoder's stages its opening barrier held back; empty when it emitted none.
        MTL4::VisibilityOptions openVisibility = 0;
        // The stages a compute encoder had run a command in when `barrierInOpen` made its barrier the opening one, and has
        // run none in since: the queue-level part orders only commands the encoder encodes after it, so these stages
        // still count as unrun for the encoder's end. Empty for an opening barrier emitted before any command.
        MTL::Stages preRan = 0;
        // The stages and visibility two opening barriers of one encoder held back, which `openSource`, `openDestination` and
        // `openVisibility` do not stand for: the unions of two barriers order less than each does. They only return to the
        // pending barrier with the stages no command ran in.
        MTL::Stages mergedSource = 0;
        MTL::Stages mergedDestination = 0;
        MTL4::VisibilityOptions mergedVisibility = 0;
        MTL::Stages deferredSource = 0;      // Held back until a command in one of its stages.
        MTL::Stages deferredDestination = 0; // All of the open encoder's; empty when none is held back.
        MTL4::VisibilityOptions deferredVisibility = 0;
        // What the open compute encoder's own commands spent of the barriers it kept: the sources it ran in, the destination
        // stages a command followed in, and their visibility. Nothing later orders that work, so the encoder ends with a
        // producer barrier for it.
        MTL::Stages keptSource = 0;
        MTL::Stages keptDestination = 0;
        MTL4::VisibilityOptions keptVisibility = 0;
        // MetalFX's encoders update it when they finish. The first compute and the first render encoder after the
        // upscale each wait on it before their opening barrier, and the trailing encoder waits on it at
        // `CommandList::end`.
        MTL::Fence* owedFence = nullptr;
        // `kComputeStages`, `kRenderStages` or both.
        MTL::Stages owedFenceStages = 0;
        // Set when a barrier names `Stage::IndirectArgs` or `Stage::All` as a destination: what the list owes at its
        // end may then be records a counted draw's kernels read, so the dispatch stage is held back with a barrier, not
        // the carry fence those kernels do not wait on.
        bool argsNamed = false;

        void merge(MTL::Stages source, MTL::Stages destination, MTL4::VisibilityOptions visibility)
        {
            pendingSource |= source;
            pendingDestination |= destination;
            pendingVisibility |= visibility;
        }

        // Merges with a barrier already held back.
        void defer(MTL::Stages source, MTL::Stages destination, MTL4::VisibilityOptions visibility)
        {
            deferredSource |= source;
            deferredDestination |= destination;
            deferredVisibility |= visibility;
        }

        // An encoder-level barrier orders only later commands of its own encoder.
        void queueDeferred()
        {
            if (deferredDestination != 0)
            {
                merge(deferredSource, deferredDestination, deferredVisibility);
            }
            deferredSource = 0;
            deferredDestination = 0;
            deferredVisibility = 0;
        }

        // That barrier ordered only the encoder's own work, so a later encoder that runs the unrun stages still needs
        // it.
        void returnUnrun(MTL::Stages ran)
        {
            const MTL::Stages unrun = (openDestination | mergedDestination) & ~ran;
            if (unrun != 0)
            {
                merge(openSource | mergedSource, unrun, openVisibility | mergedVisibility);
            }
        }

        // The encoder's opening barrier meets one emitted before its first command: neither stands for both.
        void mergeOpened(MTL::Stages source, MTL::Stages destination, MTL4::VisibilityOptions visibility)
        {
            mergedSource |= source | openSource;
            mergedDestination |= destination | openDestination;
            mergedVisibility |= visibility | openVisibility;
            openSource = 0;
            openDestination = 0;
            openVisibility = 0;
        }

        void keep(MTL::Stages source, MTL::Stages destination, MTL4::VisibilityOptions visibility)
        {
            keptSource |= source;
            keptDestination |= destination;
            keptVisibility |= visibility;
        }

        // Whether a barrier from `source` to `destination` with `visibility` orders what the encoder, which ran `ran`,
        // spent of its kept ones.
        bool keptWithin(MTL::Stages ran, MTL::Stages source, MTL::Stages destination, MTL4::VisibilityOptions visibility) const
        {
            return (keptSource & ran & ~source) == 0 && (keptDestination & ~destination) == 0 && (keptVisibility & ~visibility) == 0;
        }

        void clearKept()
        {
            keptSource = 0;
            keptDestination = 0;
            keptVisibility = 0;
        }

        void clearOpen()
        {
            openSource = 0;
            openDestination = 0;
            openVisibility = 0;
            preRan = 0;
            mergedSource = 0;
            mergedDestination = 0;
            mergedVisibility = 0;
        }

        void reset()
        {
            *this = {};
        }
    };

    // The dispatch stage among `destination` when the list uses the carry fence, no barrier of the list named
    // `IndirectArgs` as a destination, and `visibility` has no `ResourceAlias`, which a fence cannot flush; else none.
    inline MTL::Stages fencedStages(const BarrierState& barriers, const MTL::Fence* carry, MTL::Stages destination, MTL4::VisibilityOptions visibility)
    {
        const bool fenced = carry != nullptr && !barriers.argsNamed && (visibility & MTL4::VisibilityOptionResourceAlias) == 0;
        return fenced ? destination & MTL::StageDispatch : MTL::Stages{ 0 };
    }

    // The same for the pending barrier.
    inline MTL::Stages fencedStages(const BarrierState& barriers, const MTL::Fence* carry)
    {
        return fencedStages(barriers, carry, barriers.pendingDestination, barriers.pendingVisibility);
    }

    // The upscale's fence wait comes first, for every stage of the encoder's kind (a render encoder's `stages` may be
    // its fragment stage alone), then the pending barrier's part on `stages` as a queue-level barrier.
    void emitAtOpen(core::CommandListCore& list, BarrierState& barriers, MTL4::CommandEncoder* encoder, MTL::Stages stages);

    // Its sources outside the encoder were covered by the encoder's opening barrier, so only those on its stages need
    // it. Its other destination stages stay held.
    void emitDeferred(core::CommandListCore& list, BarrierState& barriers, MTL4::CommandEncoder* encoder, MTL::Stages stages, MTL::Stages command);

    // On a compute encoder that holds no command: a queue-level barrier from the pending sources to its stages, an
    // update of `carry` for the stages `fencedStages` names, then a barrier from its stages to the destinations left.
    // After an upscale it first waits on the upscale's fence and holds back every later stage, so held-back work
    // follows MetalFX's. `carry` is null on a list that uses no carry fence, every compute and copy list among them.
    void emitTrailing(core::CommandListCore& list, ListState& state, BarrierState& barriers, MTL::Fence* carry);
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    enum class EncoderKind : uint8_t
    {
        None,
        Compute, // Records copies, fills and backend kernels.
        Render,  // A clear's, which clears one subresource by its load actions, or a render pass's.
    };

    // Writer kernels of consecutive counted draws, run as one dispatch of a thread per draw; each draw's parameters lie
    // `stride` bytes after the last's.
    struct KernelRun
    {
        const MTL::ComputePipelineState* kernel = nullptr;
        const ListState* state = nullptr; // Its kernel table and pool setting.
        uint64_t params = 0;
        uint64_t stride = 0;
        uint32_t count = 0; // None when no run is open.
    };

    // The compute encoder opens on the first command that needs it and stays open until a scope boundary, a queue-level
    // barrier, a clear's render encoder, a render pass or `CommandList::end` closes it, so consecutive copies and fills
    // share it. A render pass's render encoder lingers after the pass ends, running no further command, so it may carry
    // the barrier the list still owes. Only the list's recording thread touches it.
    class Encoders
    {
      public:
        // A new encoder's factory runs inside an autorelease pool and the encoder is retained; it takes the list's
        // argument table unless `kernelsOnly`, then emits the pending barrier's part on its stages. A `kernelsOnly`
        // encoder runs only backend kernels: a render pass's leading counted draws open it ahead of the render encoder, and
        // nothing else records on a compute encoder inside a pass (chapter 07). Any other encoder of a list that uses
        // the carry fence waits on it once, before its first dispatch-stage command; a kernels-only encoder never
        // waits. A lingering render encoder ends first.
        MTL4::ComputeCommandEncoder* compute(core::CommandListCore& list, ListState& state, MTL::Stages command, bool kernelsOnly = false)
        {
            // A command on an open compute encoder that holds work, with no carry wait owed before it, needs at most the
            // encoder-level barrier held back for its stage first: no other test and no call but the barrier's.
            if (m_compute != nullptr && m_holdsWork && !owesCarryWait(command))
            {
                if ((m_barriers.deferredDestination & command) != 0)
                {
                    emitDeferred(list, m_barriers, m_compute, kComputeStages, command);
                }
                return m_compute;
            }
            return prepareCompute(list, state, command, kernelsOnly);
        }

        // Joins the open run when that run runs `kernel` and its next draw's parameters would lie at `params`;
        // otherwise the open run is dispatched and a new one opens. Counts nothing until the run is dispatched.
        void queueKernel(core::CommandListCore& list, const ListState& state, const MTL::ComputePipelineState* kernel, uint64_t params, uint64_t stride);

        void dispatchRun(core::CommandListCore& list);

        // Holds the barrier in the open encoder when it holds work, does not linger, every source lies among those its
        // opening barrier waited for, its destination stages among those that barrier held back and its visibility within
        // that barrier's; the stages it lacks join the pending barrier. Returns false, changing nothing, otherwise.
        bool holdInOpen(MTL::Stages source, MTL::Stages destination, MTL4::VisibilityOptions visibility)
        {
            if (m_lingering || !m_holdsWork)
            {
                return false;
            }
            const MTL::Stages open = stages();
            const MTL::Stages covered = destination & open;
            if ((source & ~m_barriers.openSource) != 0 || (covered & ~m_barriers.openDestination) != 0 || (visibility & ~m_barriers.openVisibility) != 0)
            {
                return false;
            }
            // Every source since the opening barrier lies in the encoder, and that barrier already holds the encoder's
            // destination stages for earlier work: the barrier stays in the encoder, emitted before its next command in a
            // destination stage, or queue-level if the encoder closes first.
            if (covered != 0)
            {
                m_barriers.defer(source, covered, visibility);
            }
            if ((destination & ~open) != 0)
            {
                m_barriers.merge(source, destination & ~open, visibility);
            }
            return true;
        }

        LastGlobal& lastGlobal()
        {
            return m_lastGlobal;
        }

        // The factory runs inside an autorelease pool and the encoder is retained. It binds no table, because no shader
        // runs on it, and emits only the pending barrier's part on the fragment stage, where its load and store actions
        // run.
        MTL4::RenderCommandEncoder* openRender(core::CommandListCore& list, ListState& state, const MTL4::RenderPassDescriptor* descriptor);

        // The factory runs inside the autorelease pool the caller holds. Emits the pending barrier's part on every render
        // stage; the table waits for `bindTable`. The encoder has run its fragment stage, where its load and store actions
        // run; `markRan` adds the rest.
        MTL4::RenderCommandEncoder* openPass(core::CommandListCore& list, ListState& state, const MTL4::RenderPassDescriptor* descriptor);

        // Every shader of a draw reads the reserved bindings through the list's table, which the open render
        // encoder takes at the vertex and fragment stages before its first draw that is not an execute, of a pipeline that
        // uses one of them (chapter 07 part 2): an indirect command buffer's commands bind their own buffers, so an encoder
        // that only executes binds no table, and a draw of a pipeline that uses none leaves the binding as it is.
        void bindTable(core::CommandListCore& list, const ListState& state)
        {
            if (m_tableBound) [[likely]]
            {
                return;
            }
            m_render->setArgumentTable(state.table, MTL::RenderStageVertex | MTL::RenderStageFragment);
            core::noteNativeCall(list);
            m_tableBound = true;
        }

        // The open render encoder holds the list's table at its vertex and fragment stages.
        bool tableBound() const
        {
            return m_tableBound;
        }

        // Its opening barrier's hold on `stages` is spent.
        void markRan(MTL::Stages stages)
        {
            m_ran |= stages;
        }

        // A compute encoder that waits on the fence an earlier upscale left owed and then for every stage of all
        // earlier work on the queue, then updates `fence` and ends. MetalFX's encoders wait on `fence`, so the barriers
        // before the upscale reach them through it. It binds no table, because no shader runs on it.
        void carry(core::CommandListCore& list, ListState& state, MTL::Fence* fence);

        // Emitted inside the open compute encoder instead of ending it, when its opening barrier covered nothing, it
        // runs more than backend kernels and no batch is pending, whose sources the pair would not name. Every later
        // command in `destination` follows the pair, so it counts as the encoder's opening barrier for the stages a
        // command follows it in; the stages the encoder ran before it stay apart (`BarrierState::preRan`). Returns
        // false, emitting nothing, otherwise.
        bool barrierInOpen(core::CommandListCore& list, MTL::Stages source, MTL::Stages destination, MTL4::VisibilityOptions visibility);

        // What is still held back joins the pending barrier now, as `close` would add it, while what its opening
        // covered and the stages it ran stay known for `finish`. `renderEncoder` and `directRenderEncoder` no longer
        // return it.
        void linger();

        // A later counted draw queues behind the open encoder, so direct draws and state setters take the slow path
        // until the queue flushes.
        void suspendDirectRender()
        {
            m_directRender = nullptr;
        }

        // Restores the direct path once the open encoder's queued counted draws have flushed.
        void resumeDirectRender()
        {
            m_directRender = m_render;
        }

        // Carries the barrier the list still owes on the open encoder when the encoder covers its sources: every
        // pending source lies among those its opening barrier waited for, and it ran a command in a stage that barrier
        // held after it. The producer barrier the encoder owes for the batches it kept folds into that carry: its sources
        // join the carry's, and its destinations join the carry's barrier, or the fence update where the fence may carry
        // them. A list that upscaled carries nothing here; `emitTrailing` emits what is owed.
        void finish(core::CommandListCore& list);

        // At the list's acquisition: the graphics queue's fence for a graphics list acquired once a counted draw's
        // kernels have run in an earlier frame, else null, so the list carries the dispatch stage in a barrier and
        // waits on no fence.
        void setCarry(MTL::Fence* fence, std::atomic<bool>* kernelsRan)
        {
            m_carryFence = fence;
            m_kernelsRan = kernelsRan;
        }

        // At the list's acquisition. A copy list runs only `MTL::StageBlit`: its commands are all blits.
        void setQueueStages(MTL::Stages stages)
        {
            m_queueStages = stages;
        }

        MTL::Stages queueStages() const
        {
            return m_queueStages;
        }

        MTL::Fence* carryFence() const
        {
            return m_carryFence;
        }

        bool lingering() const
        {
            return m_lingering;
        }

        bool carryWaited() const
        {
            return m_carryWaited;
        }

        void markWork()
        {
            m_holdsWork = true;
        }

        bool holdsWork() const
        {
            return m_holdsWork;
        }

        EncoderKind kind() const
        {
            return m_kind;
        }

        MTL4::ComputeCommandEncoder* computeEncoder() const
        {
            return m_compute;
        }

        MTL4::RenderCommandEncoder* renderEncoder() const
        {
            return m_lingering ? nullptr : m_render;
        }

        // Non-null only when a render encoder is open, not lingering, and has no queued in-pass counted draws.
        MTL4::RenderCommandEncoder* directRenderEncoder() const
        {
            return m_directRender;
        }

        MTL::Stages stages() const
        {
            switch (m_kind)
            {
            case EncoderKind::Compute: return kComputeStages;
            case EncoderKind::Render: return kRenderStages;
            case EncoderKind::None: break;
            }
            return 0;
        }

        const MTL::ComputePipelineState* kernelPipeline() const
        {
            return m_kernelPipeline;
        }

        void setKernelPipeline(const MTL::ComputePipelineState* pipeline)
        {
            m_kernelPipeline = pipeline;
        }

        BarrierState& barriers()
        {
            return m_barriers;
        }

        const BarrierState& barriers() const
        {
            return m_barriers;
        }

        // An encoder-level barrier still held back joins the pending barrier, as do the stages its opening barrier held
        // back in which it ran no command. A render encoder ends inside an autorelease pool, because the validation
        // layer autoreleases there.
        void close(core::CommandListCore& list);

        // A list that never ended, which only a Release build lets through, leaves them behind. Opens an autorelease
        // pool only when there is something to release.
        void release();

        // The list keeps them retained until its frame slot is reused, as an autorelease pool drained once per frame
        // would, so no encoder is freed inside a recording. The caller holds an autorelease pool.
        void releaseEnded();

        size_t endedCount() const
        {
            return m_ended.size();
        }

      private:
        MTL4::ComputeCommandEncoder* prepareCompute(core::CommandListCore& list, ListState& state, MTL::Stages command, bool kernelsOnly);

        // The conditions `waitCarry` skips the wait on.
        bool owesCarryWait(MTL::Stages command) const
        {
            return !m_carryWaited && !m_kernelsOnly && m_carryFence != nullptr && (command & MTL::StageDispatch) != 0;
        }

        void settle();

        // On the compute encoder about to end: the producer barrier for the work its kept barriers spent.
        void endKept(core::CommandListCore& list);

        MTL::Stages ranStages() const;

        // The stages the encoder ran a command in after its opening barrier: all it ran, less those it ran only before a
        // barrier `barrierInOpen` made the opening one.
        MTL::Stages ranSinceOpen() const;

        // Unless the encoder waited already, runs only backend kernels, the command is not in the dispatch stage or the
        // list uses no carry fence.
        void waitCarry(core::CommandListCore& list, MTL::Stages command);

        MTL4::ComputeCommandEncoder* m_compute = nullptr;     // Retained.
        MTL4::RenderCommandEncoder* m_render = nullptr;       // Retained.
        MTL4::RenderCommandEncoder* m_directRender = nullptr; // Non-owning copy of `m_render` when direct recording applies.
        EncoderKind m_kind = EncoderKind::None;
        bool m_holdsWork = false;
        bool m_commandPools = false; // Taken when an encoder opens.
        MTL::Stages m_ran = 0;       // A render encoder has no stages getter, so it keeps them here.
        bool m_lingering = false;    // Its pass ended; it runs no further command.
        bool m_tableBound = false;   // The open render encoder holds the list's table at its vertex and fragment stages.
        bool m_kernelsOnly = false;
        bool m_carryWaited = false;
        bool m_syncsAtEnd = false;                 // The open encoder carried a barrier to later lists at `end`.
        MTL::Fence* m_carryFence = nullptr;        // Null but on a fenced graphics list.
        std::atomic<bool>* m_kernelsRan = nullptr; // Null on other lists.
        MTL::Stages m_queueStages = 0;
        BarrierState m_barriers;
        LastGlobal m_lastGlobal; // Kept across recordings.
        // Neither pipeline is set again while the encoder holds it, which the validation layer reports as redundant.
        // Every entry that sets a compute pipeline records it with `setKernelPipeline`.
        const MTL::ComputePipelineState* m_kernelPipeline = nullptr;
        KernelRun m_run;
        // Each retained until `releaseEnded`; the vector keeps its capacity.
        std::vector<MTL4::CommandEncoder*> m_ended;
    };
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    enum class IcbKind : uint8_t
    {
        Draw,
        Indexed,
        Mesh,
    };

    inline constexpr size_t kIcbKinds = 3;

    // So the small counted draws of a list share one size.
    inline constexpr uint32_t kIcbMinimumCommands = 64;

    // Kept so a counted draw sends the buffer no message.
    struct IcbSlot
    {
        MTL::IndirectCommandBuffer* buffer = nullptr; // One retained reference.
        MTL::ResourceID id = {};
        uint32_t capacity = 0;
    };

    // Per kind, slot `i` serves the `i`-th counted draw of that kind in a recording, and the slots outlive the
    // recording. A list is acquired again only once its frame slot's work retired, so a slot replaced for a larger
    // `maxCount` is no longer in use. Recording takes no lock for them, so it only notes the buffers made and
    // replaced; `Queue::submit` hands them to the device residency set before the command buffer commits. Only the
    // list's recording thread touches it until submission.
    class IcbPool
    {
      public:
        // The growth path opens an autorelease pool and counts each native object it makes. A buffer Metal refuses is
        // fatal.
        const IcbSlot& take(MTL::Device* device, core::DeviceCore& core, IcbKind kind, uint32_t maxCount);

        // Nothing to hand over costs two tests. `Queue::submit` calls it for each list before it commits the set.
        void handOver(Residency& residency)
        {
            if (!m_joining.empty() || !m_leaving.empty())
            {
                handOverChanges(residency);
            }
        }

        void reset();

        // The caller holds an autorelease pool and no queue holds work that uses them.
        void release(Residency& residency);

        size_t slots(IcbKind kind) const
        {
            return m_slots[static_cast<size_t>(kind)].size();
        }

        const MTL::IndirectCommandBuffer* buffer(IcbKind kind, size_t index) const
        {
            return m_slots[static_cast<size_t>(kind)][index].buffer;
        }

        uint32_t capacity(IcbKind kind, size_t index) const
        {
            return m_slots[static_cast<size_t>(kind)][index].capacity;
        }

      private:
        // The set's lock is taken once for each buffer that joins or leaves.
        void handOverChanges(Residency& residency);

        std::array<std::vector<IcbSlot>, kIcbKinds> m_slots;
        std::array<uint32_t, kIcbKinds> m_cursor = {};
        std::vector<MTL::IndirectCommandBuffer*> m_joining; // The slots own them.
        std::vector<MTL::IndirectCommandBuffer*> m_leaving; // One reference each.
    };
} // namespace rojoRHI::metal4

namespace rojoRHI {
    struct CommandListImpl;
} // namespace rojoRHI

namespace rojoRHI::metal4 {
    struct PipelineState;

    struct DepthBias
    {
        float constant = 0.0f;    // In units of the format's minimum resolvable depth difference.
        float slopeScaled = 0.0f; // Times the polygon's maximum depth slope.
        float clamp = 0.0f;       // Zero for none.

        bool operator==(const DepthBias&) const = default;
    };

    // As the list last set it; a new encoder holds Metal's defaults, which are these starting values. A setter sends
    // Metal only a value that differs.
    struct RenderHeld
    {
        const PipelineState* pipeline = nullptr;
        const MTL::DepthStencilState* depthStencil = nullptr; // Null is Metal's default.
        MTL::CullMode cull = MTL::CullModeNone;
        MTL::Winding winding = MTL::WindingClockwise;
        MTL::TriangleFillMode fill = MTL::TriangleFillModeFill;
        MTL::DepthClipMode depthClip = MTL::DepthClipModeClip;
        DepthBias bias;
        uint32_t stencilReference = 0;
        std::array<float, 4> blendColor = {};
        bool viewportKnown = false; // Metal's default viewport is unknown here.
        MTL::Viewport viewport = {};
        bool scissorKnown = false;
        MTL::ScissorRect scissor = {};
        // A new encoder's first draw binds the table to the vertex and fragment stages only; the first mesh pipeline set on
        // it adds the object and mesh stages.
        bool meshStages = false;
    };

    // A handle's bits name one allocation for the pool's whole life and a payload is fixed from creation to retirement,
    // so a handle live when bound names the payload cached for its bits. A hit reads no table, so a list still
    // recording after its frame retired, which breaks VU-rojo-device-0005 and goes unchecked in Release, can read a
    // retired payload. Emptied at each acquisition.
    struct ResolvedPipelines
    {
        std::array<uint64_t, 2> handles = {}; // Newest first; 0 for an empty entry.
        std::array<const PipelineState*, 2> states = {};
    };

    // Recorded while the pass's render encoder is closed or later counted draws are queued. The indirect kinds bind
    // each record at `buffer(3)` only for a pipeline that reads drawId.
    enum class PrefixKind : uint8_t
    {
        Pipeline,
        Viewport,
        Scissor,
        StencilReference,
        BlendColor,
        DepthBias,
        Execute,         // A counted draw's indirect command buffer, run over the range its setup wrote.
        DrawIndirect,    // Native indirect draw(s), one per record (`count` > 1 under `records`), bound at `buffer(3)`.
        IndexedIndirect, // Native indexed indirect draw(s), one per record (`count` > 1 under `records`), bound at `buffer(3)`.
        MeshExecute,     // A counted mesh draw's indirect command buffer, run over the range its setup wrote.
        MeshIndirect,    // Native indirect mesh draw(s), one per record (`count` > 1 under `records`), bound at `buffer(3)`.
    };

    inline constexpr size_t kPrefixKinds = 11;

    // The leading `uint32` a vertex, task or mesh entry reads as `drawId`.
    inline constexpr uint64_t kZeroRecordBytes = 4;

    struct PrefixExecute
    {
        const MTL::IndirectCommandBuffer* buffer;
        uint64_t range; // The GPU address of its `MTL::IndirectCommandBufferExecutionRange`.
    };

#ifdef ROJORHI_METAL4_COUNTED_RECORDS
    inline constexpr bool kCountedRecords = true;
#else
    inline constexpr bool kCountedRecords = false;
#endif

    // A queued setup point draw for a counted draw recorded while its pass's render encoder is open.
    struct SetupCommand
    {
        const MTL::RenderPipelineState* pipeline = nullptr;
        uint64_t params = 0;
        uint64_t stride = 0; // Nonzero for a single-record writer that joins a run of consecutive writers.
        uint32_t count = 1;  // Points to draw.
        bool mesh = false;   // The barrier after the setups holds back object and mesh stages.
    };

    // The draw binds the caller's record at `buffer(3)` when the pipeline reads drawId, and the root recorded before it
    // at `buffer(0)`; the primitive type is the one in force when the draw was recorded.
    struct PrefixIndirect
    {
        // The GPU address of the caller's `DrawIndirectArgs` or `DrawIndexedIndirectArgs` record, or 0 when the pipeline
        // bound at the draw reads no drawId, so the table keeps the record it holds.
        uint64_t drawRecord;
        uint64_t record; // The GPU address of the `MTL::Draw*IndirectArguments` record.
        MTL::PrimitiveType primitive;
        MTL::IndexType indexType; // IndexedIndirect only, as are indices and indexLength.
        bool usesTable;           // The pipeline bound at the draw uses a reserved buffer, so the encoder takes the table.
        uint32_t count = 1;       // Native indirect draws to issue (above 1 only under `rojorhi_metal4_counted=records`).
        uint64_t indices;
        uint64_t indexLength; // In bytes.
        uint64_t root;        // The root recorded before the draw; 0 for none.
    };

    // The draw binds the caller's record at `buffer(3)` when the pipeline reads drawId, and the root recorded before it
    // at `buffer(0)`, and takes the threadgroup sizes of the pipeline bound when it was recorded.
    struct PrefixMesh
    {
        uint64_t record; // The GPU address of the `DrawMeshTasksIndirectArgs` record.
        uint64_t native; // The GPU address of the `MTL::DispatchThreadgroupsIndirectArguments` record.
        const PipelineState* pipeline;
        uint64_t root;      // The root recorded before the draw; 0 for none.
        uint32_t count = 1; // Native indirect mesh draws to issue (above 1 only under `rojorhi_metal4_counted=records`).
    };

    struct PrefixCommand
    {
        PrefixKind kind = PrefixKind::Pipeline; // Which member of the union holds the value.
        union {
            const PipelineState* pipeline;
            MTL::Viewport viewport;
            MTL::ScissorRect scissor;
            uint32_t stencilReference;
            std::array<float, 4> color;
            std::array<float, 3> bias; // Constant, slope-scaled and clamp.
            PrefixExecute execute;
            PrefixIndirect indirect;
            PrefixMesh mesh;
        };
    };

    // Copied at `beginRenderPass` with its native textures.
    struct PassColor
    {
        const MTL::Texture* texture = nullptr;
        uint32_t mip = 0;
        uint32_t layer = 0; // A cube face is a layer.
        LoadOp load = LoadOp::Load;
        StoreOp store = StoreOp::Store;
        ClearColor clear;         // Used when `load` is `Clear`, for a format that is not an unsigned-integer one.
        ClearColorUint clearUint; // Used when `load` is `Clear`, for an unsigned-integer format.
        const MTL::Texture* resolve = nullptr;
    };

    // Copied at `beginRenderPass`; `texture` is null when the pass has no depth attachment.
    struct PassDepth
    {
        const MTL::Texture* texture = nullptr;
        uint32_t mip = 0;
        uint32_t layer = 0;
        LoadOp load = LoadOp::Load;
        StoreOp store = StoreOp::Store;
        double clearDepth = 0.0;
        bool stencil = false; // The format has a stencil plane, which the stencil fields govern.
        LoadOp stencilLoad = LoadOp::DontCare;
        StoreOp stencilStore = StoreOp::DontCare;
        uint32_t clearStencil = 0;
    };

    // As the list last set them, so a pass sets only those that differ. A new attachment descriptor holds no texture,
    // no resolve texture, mip 0 and slice 0; its actions and clear value are not assumed, so the list sets them all the
    // first time (`actionsKnown`).
    struct HeldAttachment
    {
        const MTL::Texture* texture = nullptr;
        uint32_t mip = 0;
        uint32_t layer = 0;
        bool actionsKnown = false; // The list has set the load action, store action and clear value.
        MTL::LoadAction load = MTL::LoadActionDontCare;
        MTL::StoreAction store = MTL::StoreActionStore;
        MTL::ClearColor clearColor{ 0.0, 0.0, 0.0, 0.0 };
        double clearDepth = 0.0;
        uint32_t clearStencil = 0;
        const MTL::Texture* resolve = nullptr;
        // A color attachment's: `texture` has an unsigned-integer format. Read when the texture changes, so a pass that
        // repeats its attachment sends no message for it.
        bool unsignedInteger = false;
    };

    // `beginRenderPass` copies the attachments and opens no encoder; the render encoder opens at the first command that
    // needs it (`ensureRender`). State commands wait in the prefix while the encoder is closed or while later counted
    // draws are queued, and replay in order through the same filtered setters. Containers keep their capacity, so a pass
    // allocates nothing once a list has recorded one as large. Only the list's recording thread touches it.
    struct DrawState
    {
        std::vector<PassColor> colors;
        PassDepth depth;
        bool passOpen = false;
        // Until the pass's render encoder writes it; `core::kNoTimestamp` once written, and for a pass that claimed no
        // pair.
        uint32_t passBegin = core::kNoTimestamp;
        // Made at the list's first pass with alloc and init, kept for the list's life.
        MTL4::RenderPassDescriptor* descriptor = nullptr;
        uint32_t descriptorColors = 0;
        // Each retained, by index, as passes first used them, so configuring and emptying them calls none of the
        // descriptor's getters, which may autorelease.
        std::vector<MTL::RenderPassColorAttachmentDescriptor*> colorAttachments;
        MTL::RenderPassDepthAttachmentDescriptor* depthAttachment = nullptr;     // Retained.
        MTL::RenderPassStencilAttachmentDescriptor* stencilAttachment = nullptr; // Retained.
        std::vector<HeldAttachment> colorHeld;                                   // At the same index as `colorAttachments`.
        HeldAttachment depthHeld;
        HeldAttachment stencilHeld;

        const PipelineState* pipeline = nullptr;
        // Kept across passes.
        ResolvedPipelines resolved;
        // The bound pipeline's list form, or what `setPrimitiveTopology` set since.
        MTL::PrimitiveType topology = MTL::PrimitiveTypeTriangle;
        // Set at once while the encoder is open, and by the replay of its prefix entry otherwise, so a pipeline
        // replayed before that entry applies the values in force there. Zero when the pass begins.
        DepthBias bias;
        RenderHeld held;                   // Metal's defaults at each open.
        std::vector<PrefixCommand> prefix; // Recorded while the encoder is closed or counted draws are queued, in order.
        std::vector<SetupCommand> setups;  // Vertex setups of counted draws queued while the render encoder is open.
        // Per kind, one plus the index of that kind's entry in `prefix`, or 0: a later command of the kind replaces it,
        // since no draw between them could observe the first.
        std::array<uint32_t, kPrefixKinds> prefixLatest = {};

        // The root recorded last; 0 for none. Never in the prefix: a draw or dispatch writes it to the table when the table
        // holds another, and a native-record counted draw keeps the root it needs in its prefix entry.
        uint64_t root = 0;
        // What the list's table holds at `buffer(0)`, as this recording wrote it; 0 for none, or after a flush in a
        // list with no root, while the table still holds a setup's parameters.
        uint64_t tableRoot = 0;
        // Only the list writes its table, so this holds across recordings. The zero record when the list is created.
        uint64_t tableDrawRecord = 0;
        // Fixed from the device's creation.
        uint64_t zeroRecord = 0;
        // A dispatch sets it again when the open compute encoder holds another; null when none is bound.
        const PipelineState* compute = nullptr;
        IcbPool icbs;
        // A counted mesh draw's commands bind them themselves. Fixed from the device's creation, so read once per list;
        // 0 before the first.
        uint64_t viewTableAddress = 0;
        uint64_t samplerTableAddress = 0;

        // Keeps the containers' capacity, the descriptor, the indirect command buffers, the record address the table
        // holds, the zero record and the table addresses.
        void reset();

        // `endRenderPass` also unbinds the pipeline.
        void endPass();

        // Merges with the entry of its kind recorded since the last open or barrier entry: that entry is replaced in
        // place, since nothing between them observes it.
        void record(const PrefixCommand& command);

        // For an entry that observes the state recorded before it, such as a counted draw's execute; no later entry
        // merges across it.
        void appendBarrierEntry(const PrefixCommand& command);

        void clearPrefix();

        // The caller holds an autorelease pool.
        void release(Residency& residency);

        // The descriptor's attachments hold strong references to the last pass's textures, so a list waiting in its
        // pool would keep a destroyed texture's memory alive. The setters go through the kept attachment descriptors,
        // so no getter runs and no pool opens; they are no message to a command buffer, encoder or argument table, so
        // they are not counted.
        void forgetTextures();
    };

    // Clears an unused color attachment's textures and drops any resolve store action so an empty slot never asks Metal
    // to resolve nothing. A resolve store action is only ever set alongside a resolve texture.
    inline void clearColorAttachment(MTL::RenderPassColorAttachmentDescriptor* attachment, HeldAttachment& held)
    {
        if (held.texture != nullptr)
        {
            attachment->setTexture(nullptr);
            held.texture = nullptr;
        }
        if (held.resolve != nullptr)
        {
            attachment->setResolveTexture(nullptr);
            held.resolve = nullptr;
            if (held.store == MTL::StoreActionMultisampleResolve || held.store == MTL::StoreActionStoreAndMultisampleResolve)
            {
                attachment->setStoreAction(MTL::StoreActionDontCare);
                held.store = MTL::StoreActionDontCare;
            }
        }
    }

    // Opens the pass's render encoder and replays its leading prefix, or flushes counted draws queued on the open
    // encoder.
    MTL4::RenderCommandEncoder* openRender(CommandListImpl& list);

    // Runs queued in-pass counted-draw setups as rasterization-off point draws, emits one vertex-stage barrier, then
    // replays the queue and restores the direct path.
    void flushQueued(CommandListImpl& list, MTL4::RenderCommandEncoder* encoder);

    // The winding is set only when it decides something: the pipeline culls, tests stencil or has a fragment entry. The
    // depth bias is `DrawState::bias` when the pipeline has `RasterState::depthBias`, zero otherwise.
    void applyPipeline(CommandListImpl& list, const PipelineState& pipeline);

    void applyDepthBias(CommandListImpl& list, const DepthBias& bias);

    // Writes `address` at `buffer(0)` of the list's table unless the table already holds it. Called before each command
    // that reads the table (skipping a zero root in `replayCounted`), never at `setRoot`, so an execute-only encoder
    // writes none.
    void applyRoot(CommandListImpl& list, uint64_t address);

    // For the drawId of the next draw's vertex, task and mesh entries.
    void applyDrawRecord(CommandListImpl& list, uint64_t address);

    // Replays `prefix` and clears it and `setups`. When `restorePipeline` is non-null, it is set once before the first
    // replayed counted draw unless a `Pipeline` entry precedes it.
    void replayPrefix(CommandListImpl& list, const PipelineState* restorePipeline = nullptr);

    // Inside an autorelease pool, because the validation layer autoreleases in a draw it checks. A native-record entry
    // binds each caller record at `buffer(3)` first when the pipeline reads drawId.
    void replayCounted(CommandListImpl& list, const PrefixCommand& command);

    // A pipeline is set only when the encoder holds another, as after a backend kernel or a new encoder.
    MTL4::ComputeCommandEncoder* applyComputePipeline(CommandListImpl& list);
} // namespace rojoRHI::metal4

namespace rojoRHI {
    struct CommandListImpl;
} // namespace rojoRHI

namespace rojoRHI::metal4 {
    // A scope claims a pair of entries with one atomic add on its slot's cursor; a pair never straddles two heaps. A
    // heap is created on the first claim that needs it and published with a compare-exchange, so recording takes no
    // lock. At the frame wait the scope-time hook resolves each used heap of the reused slot once; the slot's reuse
    // invalidates the used ranges.
    class Timestamps
    {
      public:
        static constexpr uint32_t kHeapEntries = 4096; // The most Metal allows in one heap.
        static constexpr uint32_t kSlotHeaps = 8;      // Of the 32 Metal allows per process or on the system.
        static constexpr uint32_t kSlots = 3;          // As many as a device may have.

        // The caller owns `device`.
        void create(MTL::Device* device);

        // Returns `core::kNoTimestamp` when the slot's heaps are full or Metal refused the heap the pair needs. A
        // refused heap is not asked for again until the slot's reuse, so a refusal costs one failed request per heap
        // and frame. Free-threaded, lock-free.
        uint32_t claim(uint32_t slot, core::DeviceCounts& counts);

        MTL4::CounterHeap* heapFor(uint32_t slot, uint32_t index) const
        {
            return heap(slot, index / kHeapEntries);
        }

        MTL4::CounterHeap* heap(uint32_t slot, uint32_t number) const
        {
            return m_slots[slot].heaps[number].load(std::memory_order_acquire);
        }

        // Warns once per device when Metal refused a heap since the device was created, and does nothing otherwise or on a
        // later call. A claim only records the refusal, because the sink takes a lock and recording takes none outside
        // a page claim; `Device::beginFrame` calls this. Free-threaded; one acquire load when nothing was refused.
        void reportRefusal();

        // The first call after the slot's reuse resolves each used heap once; later calls for other queues read what it
        // resolved. Opens an autorelease pool.
        void resolve(uint32_t slot, std::span<const core::ScopeRecord> records, std::span<ScopeTiming> report, core::DeviceCounts& counts);

        // After the slot's frame wait and resolve. It clears the slot's refusals, since Metal's limit holds per process
        // or on the system and may have room by the next frame. Opens an autorelease pool.
        void reuse(uint32_t slot, core::DeviceCounts& counts);

        // At device destruction; the caller holds an autorelease pool and no queue holds work that writes the heaps.
        void release();

      private:
        struct Slot
        {
            std::array<std::atomic<MTL4::CounterHeap*>, kSlotHeaps> heaps = {}; // Created on first need.
            std::atomic<uint32_t> cursor = 0;
            std::array<std::atomic<bool>, kSlotHeaps> refused = {}; // Asked for again after reuse.
            std::array<NS::Data*, kSlotHeaps> resolved = {};        // Retained, from the first resolve.
            bool resolvedFrame = false;
            uint64_t frame = 0;
            uint64_t untimed = 0;
            uint64_t unwritten = 0;
        };

        // Unless another claim published one first; false when Metal refused it.
        bool createHeap(uint32_t slot, uint32_t number, core::DeviceCounts& counts);

        // The cursor, capped at the slot's capacity.
        uint32_t used(const Slot& slot) const;

        // One entry's tick; `std::nullopt` when the entry is zero or `MTL::CounterErrorValue`, which no timestamp wrote.
        std::optional<uint64_t> tick(const Slot& slot, uint32_t index) const;
        // The pair's ticks; `std::nullopt` when either entry is unwritten or the end precedes the begin.
        std::optional<core::ScopeTicks> ticks(const Slot& slot, uint32_t index) const;

        MTL::Device* m_device = nullptr; // The device owns it.
        uint64_t m_frequency = 0;        // Ticks per second.
        std::array<Slot, kSlots> m_slots;
        // One time base for each queue type's begin times, used under the scope log's lock.
        std::array<core::ScopeClock, 3> m_clocks;
        // The first refusal of the device, recorded by the claim that met it and reported by `reportRefusal`. Free of locks:
        // the claim that moves `m_refusal` from `kNone` to `kRecording` alone writes the three fields, then publishes them
        // as `kRecorded`; the report moves it to `kReported` once. Later refusals record nothing.
        enum Refusal : uint32_t
        {
            kNone,
            kRecording,
            kRecorded,
            kReported,
        };
        std::atomic<uint32_t> m_refusal = kNone;
        uint32_t m_refusalSlot = 0;
        uint32_t m_refusalNumber = 0;
        std::string m_refusalError;
    };

    // Precise keeps each timestamp at its place among the encoder's commands; a pass's begin, at its encoder's start, and
    // its end, after the fragment stage of all its work, add no encoder.
    constexpr MTL4::TimestampGranularity kEncoderGranularity = MTL4::TimestampGranularityPrecise;

    // The index a scope inside a render pass holds in its record: no pair, and no loss. It is no heap entry, so `resolve`
    // reports zero for it without counting it as untimed, and no write or read of a heap takes it.
    constexpr uint32_t kScopeInPass = core::kNoTimestamp - 1;

    // One atomic add; the heap is created on its first claim. Free-threaded across lists, lock-free.
    uint32_t claimPair(CommandListImpl& list);

    // Gives the scope just begun inside a pass its record's `kScopeInPass`, claiming nothing; a device that times no scope
    // keeps `core::kNoTimestamp` there, as everywhere.
    void noteScopeInPass(CommandListImpl& list);

    // The end entry of the innermost pair; `core::kNoTimestamp` for a scope that holds none.
    uint32_t popPairEnd(CommandListImpl& list);

    // The command buffer takes it only between encoders. Opens an autorelease pool, because Metal autoreleases inside
    // the write.
    void writeBetweenEncoders(CommandListImpl& list, uint32_t index);

    // Writes the pass's end, after the fragment stage of the work recorded before it; when the encoder holds no draw,
    // after the vertex stage at its start, because Metal may never write a fragment-stage timestamp on an encoder that
    // draws nothing. The encoder's write autoreleases nothing, so it opens no pool.
    void writeInPass(CommandListImpl& list, MTL4::RenderCommandEncoder* encoder, uint32_t index);

    // The kernels of counted draws that ran ahead of the pass are outside the pair: their encoder's opening barrier
    // waits for nothing and may overlap earlier work. The write follows the vertex stage, the encoder's first, so it
    // waits for none of the pass's work.
    void writePassBegin(CommandListImpl& list, MTL4::RenderCommandEncoder* encoder);

    void scopeTimes(void* context, uint32_t slot, std::span<const core::ScopeRecord> records, std::span<ScopeTiming> report);
} // namespace rojoRHI::metal4
