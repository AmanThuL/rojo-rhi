//----------------------------------------------------------------------------------------------------------------------
/// @file CommandLists.cpp
/// @brief Implements the recording state machine of a command list, the rules of acquiring, ending and submitting one, and the scopes it records.
//----------------------------------------------------------------------------------------------------------------------

#include "Core/Recording.h"

#include "Base/Assert.h"
#include "Core/DeviceCore.h"
#include "Core/Tracker/References.h"

#include <bit>
#include <cstdlib>
#include <cstring>
#include <format>
#include <utility>

namespace rojoRHI::core {
    void checkAcquire([[maybe_unused]] const DeviceCore& core)
    {
        ROJORHI_VU(core.frameOpen(), "VU-rojo-cmd-0001", "a command list was acquired with no frame open");
    }

    void beginList(CommandListCore& list, DeviceCore& core, QueueType type, std::string_view label)
    {
        checkLabel(label);
        // A list that was never submitted still holds the counts it added; its slot is reused now, so they go before the log is cleared.
        releaseReferences(list);
        // Every field starts afresh in place: one assignment resets the plain fields, and each container and string is cleared
        // and keeps its capacity, so no state is built, moved and destroyed for a recycled list.
        static_cast<ListFields&>(list) = ListFields{ .device = &core, .type = type, .frame = core.frameNumber() };
        list.scopes.clear();
        list.label.assign(label.empty() ? std::string_view{ "rojorhi.commandlist.unnamed" } : label);
        list.scopeLog.clear();
        list.scopeCopySource.clear();
#ifndef NDEBUG
        resetPass(list.pass);
        // Only Debug-tier code writes them, so a Release list holds them empty and its acquisition leaves them untouched.
        list.pendingAccesses.clear();
        list.trackerLog.events.clear();
        list.trackerLog.commands.clear();
        list.trackerLog.command = 0;
        list.trackerLog.passUses.clear();
        list.trackerLog.images.clear();
        list.trackerLog.work.clear();
        list.trackerLog.advice.clear();
        core.noteListAcquired();
#endif
    }

#ifndef NDEBUG
    void resetPass(PassState& pass)
    {
        // Field by field, so the color formats keep their capacity and no state is built, moved and destroyed.
        pass.colors.clear();
        pass.depthFormat = Format::Undefined;
        pass.samples = 1;
        pass.area = {};
        pass.viewportSet = false;
        pass.scissorSet = false;
        pass.readInPassMask = 0;
        pass.writtenSinceBarrier = 0;
        pass.readSinceBarrier = 0;
        pass.hadColorReadBarrier = false;
    }
#endif

    void checkRecording([[maybe_unused]] const CommandListCore& list)
    {
        ROJORHI_VU(list.state == ListState::Recording, "VU-rojo-cmd-0063", "a command was recorded on the list \"{}\", which is not recording", list.label);
    }

    void endList(CommandListCore& list)
    {
        ROJORHI_VU(list.state == ListState::Recording, "VU-rojo-cmd-0002", "end was called on the list \"{}\", which is not recording", list.label);
        ROJORHI_VU(!list.passOpen, "VU-rojo-cmd-0003", "end was called on the list \"{}\" with a render pass open", list.label);
        ROJORHI_VU(list.scopes.empty(), "VU-rojo-cmd-0004", "end was called on the list \"{}\" with {} scopes still open", list.label, list.scopes.size());
        checkNoPendingAccesses(list);
        list.state = ListState::Ended;
    }

    void checkSameDevice([[maybe_unused]] const DeviceCore& owner, [[maybe_unused]] const DeviceCore& other, [[maybe_unused]] std::string_view kind)
    {
        ROJORHI_VU(&owner == &other, "VU-rojo-core-0005", "a {} of device \"{}\" was used with device \"{}\"", kind, other.label(), owner.label());
    }

    void submitLists(DeviceCore& core, [[maybe_unused]] QueueType type, std::span<const CommandList> lists)
    {
        for (const CommandList& handle : lists)
        {
            CommandListCore& list = coreOf(handle);
            checkSameDevice(core, *list.device, "CommandList");
            ROJORHI_VU(
                list.type == type,
                "VU-rojo-queue-0002",
                "the list \"{}\" was acquired for queue type {} and was submitted to queue type {}",
                list.label,
                static_cast<int>(list.type),
                static_cast<int>(type)
            );
            ROJORHI_VU(list.state != ListState::Recording, "VU-rojo-queue-0001", "the list \"{}\" was submitted before it ended", list.label);
            // Device::endFrame requires every list of the frame to be submitted, so a list of a closed frame that reaches this
            // check is one already submitted; the frame clause comes first so that case reports the frame, which is what the
            // caller got wrong, and the "submitted before" clause below covers a resubmission within the open frame.
            ROJORHI_VU(
                core.frameOpen() && list.frame == core.frameNumber(),
                "VU-rojo-queue-0001",
                "the list \"{}\" was acquired in frame {} and was submitted in frame {}, which is not the open frame",
                list.label,
                list.frame,
                core.frameNumber()
            );
            ROJORHI_VU(list.state != ListState::Submitted, "VU-rojo-queue-0001", "the list \"{}\" was submitted before", list.label);
            list.state = ListState::Submitted;
            core.submitScopes(list);
            core.counts().fold(list.counts);
#ifndef NDEBUG
            core.noteListSubmitted();
#endif
        }
    }

    void checkFrameDataChecked(
        [[maybe_unused]] const DeviceCore& core,
        [[maybe_unused]] const CommandListCore& list,
        [[maybe_unused]] std::span<const std::byte> bytes,
        [[maybe_unused]] uint32_t alignment
    )
    {
        ROJORHI_VU(!bytes.empty(), "VU-rojo-buffer-0015", "uploadFrameData was called with no bytes");
        ROJORHI_VU(std::has_single_bit(alignment), "VU-rojo-buffer-0016", "the alignment {} is not a power of two", alignment);
        ROJORHI_VU(core.frameOpen(), "VU-rojo-buffer-0017", "uploadFrameData was called with no frame open");
        checkRecording(list);
    }

    namespace {
        void stampArenaFrame([[maybe_unused]] DeviceCore& core, [[maybe_unused]] const CommandListCore& list)
        {
#ifndef NDEBUG
            // Only Debug-tier code reads the claiming frame (VU-rojo-buffer-0020 and the tracker's references), so a Release
            // claim or adoption takes no buffer-pool lock to write it.
            core.pool<Buffer>().update(list.page.buffer, [&](BufferRecord& record) { record.arenaFrame = list.frame; });
#endif
        }
    } // namespace

    void claimArenaPage(DeviceCore& core, CommandListCore& list, uint64_t size, ArenaPageSource source, void* context)
    {
        const uint32_t slot = static_cast<uint32_t>(list.frame % core.framesInFlight());
        const bool keep = list.keptPage.host == nullptr;
        list.page = core.arena().claim(slot, size, core.capabilities().limits.maxBufferSize, source, context, keep);
        stampArenaFrame(core, list);
        ROJORHI_INTERNAL_ASSERT(list.page.address % kArenaPageAlignment == 0, "an arena page's GPU address is not aligned to kArenaPageAlignment");
        list.pageUsedBytes = 0;
        // The list bumps only within the bytes an Addr reaches (VU-rojo-buffer-0011): on a page larger than the reach, which
        // an upload above it created and a later claim may reuse, the list claims a new page there. An upload larger than the
        // reach still lands at offset zero of a page of its own. Capping the limit here keeps the bump at the compare it had.
        const uint64_t maxAddrOffset = core.capabilities().limits.maxAddrOffset;
        list.limit = list.page.size < maxAddrOffset ? list.page.size : maxAddrOffset;
        // The arena marked the same page kept: both test the claim's `keep` and the page's size.
        if (keep && list.page.size == kFrameArenaPageBytes)
        {
            list.keptPage = list.page;
            list.keptLimit = list.limit;
#ifndef NDEBUG
            list.keptSlot = slot;
#endif
        }
    }

    ArenaAllocation bumpArenaPageSlow(DeviceCore& core, CommandListCore& list, uint64_t size, uint32_t alignment, ArenaPageSource source, void* context)
    {
        const uint64_t mask = uint64_t{ alignment } - 1;
        const bool canAdoptKeptPage = list.page.host == nullptr && list.keptPage.host != nullptr;
        const uint64_t address = canAdoptKeptPage ? list.keptPage.address : list.page.address;
        uint64_t offset = ((address + list.pageUsedBytes + mask) & ~mask) - address;
        // Stamp the kept page only if it supplies this aligned allocation.
        if (canAdoptKeptPage && offset + size <= list.keptLimit)
        {
            // The slot's rewind left the page claimed for this list, and the frame wait before it proved the GPU done with
            // it, as for any page a claim returns after a rewind.
            ROJORHI_INTERNAL_ASSERT(list.keptSlot == list.frame % core.framesInFlight(), "a list recorded outside the frame slot that keeps its arena page");
            list.page = list.keptPage;
            list.limit = list.keptLimit;
            stampArenaFrame(core, list);
        }
        if (list.page.host == nullptr || offset + size > list.limit)
        {
            // Reserve the worst-case padding when it fits. The page's address may require less.
            const uint64_t padding = alignment > kArenaPageAlignment ? alignment - kArenaPageAlignment : 0;
            const uint64_t maxBufferSize = core.capabilities().limits.maxBufferSize;
            const bool fitsWithPadding = size <= maxBufferSize && padding <= maxBufferSize - size;
            claimArenaPage(core, list, fitsWithPadding ? size + padding : size, source, context);
            offset = ((list.page.address + mask) & ~mask) - list.page.address;
            if (offset > list.page.size || size > list.page.size - offset)
            {
                const uint64_t pageAddress = list.page.address;
                const uint64_t pageSize = list.page.size;
                base::emitFatal(std::format("frame arena page at {:#x} ({} bytes) cannot hold {} bytes aligned to {}", pageAddress, pageSize, size, alignment));
                std::abort();
            }
            const uint64_t reach = core.capabilities().limits.maxAddrOffset;
            if (size <= reach && offset + size > reach)
            {
                const uint64_t pageAddress = list.page.address;
                const uint64_t end = offset + size;
                base::emitFatal(std::format("frame arena page at {:#x}: padded upload ends at {}, beyond its address's reach ({})", pageAddress, end, reach));
                std::abort();
            }
        }
        list.pageUsedBytes = offset + size;
        return ArenaAllocation{ list.page.buffer, offset, list.page.host + offset, list.page.address + offset };
    }
} // namespace rojoRHI::core

namespace rojoRHI::core {
    void recordScope(CommandListCore& list, std::string_view label, std::string_view defaultLabel, uint32_t depth)
    {
        std::string_view kept = defaultLabel;
        if (!label.empty())
        {
            DeviceCore& core = *list.device;
            if (!core.timesScopes())
            {
                // Without scope timings no record is submitted, so only the backend reads the label, inside the entry that
                // recorded it, while the caller's text is alive.
                kept = label;
            }
            else if (!list.scopeCopy.empty() && label == list.scopeCopySource)
            {
                // The list copied the same text earlier in this frame, and that copy lives until the frame slot is rewound.
                kept = list.scopeCopy;
            }
            else
            {
                const ArenaAllocation place = bumpArenaPage(core, list, label.size(), 1, core.arenaSource(), &core);
                std::memcpy(place.memory, label.data(), label.size());
                kept = std::string_view(reinterpret_cast<const char*>(place.memory), label.size());
                list.scopeCopy = kept;
                list.scopeCopySource.assign(label);
            }
        }
        list.scopeLog.push_back(ScopeRecord{ kept, depth });
    }
} // namespace rojoRHI::core
