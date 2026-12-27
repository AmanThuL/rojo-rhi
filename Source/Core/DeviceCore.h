//----------------------------------------------------------------------------------------------------------------------
/// @file DeviceCore.h
/// @brief Declares the backend-neutral device state, frame bookkeeping, labels, frame arena, alias tracker, capture state and the device chapter's checks.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/Formats.h"
#include "Core/HandlePool.h"
#include "Core/Records.h"
#include "Core/ScopeLog.h"
#include "Core/SlotAllocator.h"
#include "Core/Tracker/Tracker.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace rojoRHI::core {
    // A request larger than a standard page gets a page of its own size.
    constexpr uint64_t kFrameArenaPageBytes = 1ull << 20;

    struct ArenaPage
    {
        Buffer buffer;
        std::byte* host = nullptr; // Persistently mapped.
        uint64_t size = 0;         // Bytes.
        // Read once when the page is created; zero on a backend whose addresses are no GPU addresses.
        uint64_t address = 0;
    };

    // Creates the page in the device's buffer pool, labelled as a frame-arena page.
    using ArenaPageSource = Result<ArenaPage> (*)(void* context, uint64_t size);

    // A slot owns pages that a command list claims whole, so a list bumps a cursor in its page with no lock. Only
    // claiming takes the arena's lock, and creating a page, a growth event, takes the buffer pool's lock inside it.
    // Lists of one frame claim concurrently. Pages keep their memory and become claimable again when the
    // slot is reused, except a kept page: a pooled list keeps one standard page in its frame slot, holds it by value and
    // reuses it with no claim, so a rewind leaves it claimed.
    class FrameArena
    {
      public:
        explicit FrameArena(uint32_t slots);

        // The new page has `max(kFrameArenaPageBytes, minSize)` bytes, or `minSize` when the former exceeds
        // `maxPageBytes`. A request above `maxPageBytes`, or a page `source` cannot create, is fatal in every build:
        // the reference makes failing to grow fatal. With `keep`, a page of exactly `kFrameArenaPageBytes` stays claimed
        // across every later rewind; a larger page is never kept.
        ArenaPage claim(uint32_t slot, uint64_t minSize, uint64_t maxPageBytes, ArenaPageSource source, void* context, bool keep = false);

        // The pages stay allocated for the next frame that uses the slot. The kept ones stay claimed and move, in their
        // order, ahead of the rest, so the cursor starts past them. Their lists hold them by value, never by index.
        void rewind(uint32_t slot);

        // Forgets every page, so the device can destroy their buffers.
        std::vector<Buffer> takePages();

        // Per slot, in creation order until a rewind moves the slot's kept pages, in their order, to the front, which may
        // reorder the rest.
        std::vector<Buffer> pageBuffers() const;

        // Takes no lock.
        uint64_t growths() const;

      private:
        struct Entry
        {
            ArenaPage page;
            bool claimed = false;
            bool kept = false; // A list holds it across rewinds; always claimed.
        };

        // Every entry before `firstUnclaimed` is claimed, so a claim starts its search there: the j-th claim of a frame
        // whose pages are all standard costs what the first does.
        struct Slot
        {
            std::vector<Entry> entries;
            size_t firstUnclaimed = 0;
        };

        mutable std::mutex m_mutex;
        std::vector<Slot> m_slots;
        std::atomic<uint64_t> m_growths = 0;
    };
} // namespace rojoRHI::core

namespace rojoRHI::core {
    // A placed resource aliases from when its heap range overlaps a range that lives or lived there until it is destroyed, so
    // the first use of memory an earlier resource held is always seen; a sparse resource always counts. Placement and
    // destruction lock; the reads a backend makes while recording take none.
    class AliasTracker
    {
      public:
        void placeBuffer(Buffer buffer, Heap heap, uint64_t offset, uint64_t size);

        void placeTexture(Texture texture, Heap heap, uint64_t offset, uint64_t size);

        void unplace(Heap heap, uint64_t bits);

        void addSparse();

        void removeSparse();

        void forgetHeap(Heap heap);

        bool anyAliasing() const;

        bool anySparse() const;

        bool textureAliases(Texture texture) const;

      private:
        struct Placed
        {
            uint64_t begin = 0;
            uint64_t end = 0;
            uint32_t slot = 0; // Its texture pool slot; zero for a buffer.
            bool aliased = false;
        };

        // Every range ever placed, merged into disjoint ranges so the history stays bounded by the heap's size.
        struct HeapState
        {
            std::map<uint64_t, uint64_t> occupied;
            std::unordered_map<uint64_t, Placed> live;
        };

        static constexpr uint64_t kAliasedOne = 1;
        static constexpr uint64_t kSparseOne = uint64_t{ 1 } << 32;

        void place(uint64_t bits, uint32_t slot, Heap heap, uint64_t offset, uint64_t size);
        void markAliased(Placed& placed);

        std::mutex m_mutex;
        std::unordered_map<uint64_t, HeapState> m_heaps;
        // Live aliased resources in the low 32 bits, live Sparse ones in the high 32, in one word so `anyAliasing` is one relaxed
        // load.
        std::atomic<uint64_t> m_counts = 0;
        NativeTable m_textureFlags; // Non-null at the slot of each live placed texture that aliases.
    };
} // namespace rojoRHI::core

namespace rojoRHI::core {
    struct SwapchainCore;
    struct CommandListCore;
    class DeviceCore;

    // Fatal when an unsubmitted list references `handle`; defined in Tracker/TrackerState.cpp for every pooled handle type.
    template<typename Handle> void checkUnreferencedChecked(DeviceCore& core, Handle handle);

    // `ErrorCategory::Unsupported` when validation is requested in a Release build. A backend calls it before it opens
    // anything.
    Result<void> validateDeviceDesc(const DeviceDesc& desc);

    void checkObject(const void* impl, std::string_view kind);

    // Frames are numbered from one; frame N uses slot N modulo `framesInFlight`, and a slot's deferred destructions are
    // released when frame N + `framesInFlight` begins.
    class DeviceCore
    {
      public:
        // Resolves the label and opens no frame. `poolCapacity` counts slot zero; a test passes a small value to fill a pool.
        explicit DeviceCore(const DeviceDesc& desc, uint32_t poolCapacity = NativeTable::kCapacity);

        // Calls no hook: `beginDestroy` drained every pool and the backend's state is already destroyed.
        ~DeviceCore();

        DeviceCore(const DeviceCore&) = delete;
        DeviceCore& operator=(const DeviceCore&) = delete;

        // Called once at creation, before anything is allocated.
        void setRetireHooks(const RetireHooks& hooks);

        const RetireHooks& retireHooks() const;

        // Tells a surface of the backend's type from any other pointer (VU-rojo-present-0002); with none, every surface
        // is accepted.
        void setSurfaceCheck(bool (*check)(const void* surface));

        bool (*surfaceCheck() const)(const void* surface);

        // `swapchain` must be at its final address. Free-threaded.
        void addSwapchain(SwapchainCore& swapchain);

        // Free-threaded; the surface may take a new swapchain at once.
        void removeSwapchain(SwapchainCore& swapchain);

        // The core copies scope labels into the frame arena through the backend's page source.
        void setArenaSource(ArenaPageSource source);

        ArenaPageSource arenaSource() const;

        // The hook fails when the capture tool is unavailable or the destination cannot be written; with none,
        // `Device::beginCapture` returns `ErrorCategory::Unsupported`.
        void setCaptureAvailable(Result<void> (*available)(std::string_view path));

        Result<void> (*captureAvailable() const)(std::string_view path);

        bool capturing() const;

        bool exchangeCapturing(bool capturing);

        // Does nothing on a device that times no scope. Free-threaded.
        void submitScopes(const CommandListCore& list);

        // The frame the latest `beginFrame` waited for; the next `beginFrame` invalidates the span. The backend counts
        // the native reads, not this.
        std::span<const ScopeTiming> scopeTimings() const;

        // Relaxed loads. Free-threaded.
        Counters counters() const;

        DeviceCounts& counts() const;

        // A backend fills them in place at creation; their views must point at storage that outlives the device.
        Capabilities& capabilities();

        const Capabilities& capabilities() const;

        // The classes of wave operation the device supports in compute, `kWaveBallot` and `kWaveArithmetic`. A backend that
        // can lack one sets it at creation, and `Capabilities::waveOps` is true only with both.
        uint32_t& waveClasses();

        uint32_t waveClasses() const;

        void setFormatCapabilities(Format format, const FormatCapabilities& capabilities);

        void setFormatTable(const FormatTable& table);

        FormatCapabilities formatCapabilities(Format format) const;

        void setTileExtents(TileExtent (*extents)(Format format, TextureType type));

        TileExtent tileExtent(Format format, TextureType type) const;

        // Reusing a slot first waits, through `waitFrame`, for the frame that last used it, then retires what the slot held.
        // Frame class.
        void beginFrame();

        // Returns the count before `mips` (VU-rojo-cmd-0073).
        uint32_t addStorageClears(uint32_t mips);

        // Frame class.
        void endFrame();

        // Warns of each live object when validating, then retires every live and pending record and every heap payload at
        // once. The backend has already waited for all submitted work, as `destroyDevice` requires.
        void beginDestroy();

        // Deferred to the retirement of the open frame, or of the next one if none is open. Free-threaded.
        template<typename Handle> void destroy(Handle handle)
        {
#ifndef NDEBUG
            checkUnreferencedChecked(*this, handle);
#endif
            pool<Handle>().checkedRelease(handle, [this] { return releaseFrame(); });
        }

        bool frameOpen() const;

        // The open frame, or the last one when none is open; zero before the first.
        uint64_t frameNumber() const;

        // The open frame, else the next one to open.
        uint64_t releaseFrame() const;

        template<typename Handle> HandlePool<Handle, RecordFor<Handle>>& pool()
        {
            return std::get<HandlePool<Handle, RecordFor<Handle>>>(m_pools);
        }

        // A slot released from either heap retires with the frame that released it.
        SlotAllocator& views();

        SlotAllocator& samplers();

        // `beginFrame` rewinds a slot's pages when it reuses the slot.
        FrameArena& arena();

#ifndef NDEBUG
        // `endFrame` requires every list acquired in the open frame to be submitted (VU-rojo-device-0005). Only that check reads
        // the count, so a Release build keeps none and makes neither write to it.
        // Free-threaded.
        void noteListAcquired();

        // Free-threaded.
        void noteListSubmitted();

        // The tracker keeps a destroyed fence's signal history until the frame open at the destroy retires and no host
        // wait or query holds the fence, so one that ends after the destroy still publishes what it observed. On a device
        // created with validation only. Free-threaded.
        void forgetFenceAtRetire(Fence fence);
#endif

        uint32_t framesInFlight() const;

        bool validation() const;

        // A backend writes scope timestamps, and claims storage for them, only when this is true: the description asked
        // for scope timings and `Capabilities::scopeTimings` says the device can take them.
        bool timesScopes() const;

        // Set by `DeviceDesc::debugMarkers` or `enableCapture`. Without it a backend sends no debug group,
        // event or label to the driver; the core still records every scope and its label.
        bool marksScopes() const;

        // Set by `DeviceDesc::pipelineCacheData`. Without it a backend records no pipeline for
        // `Device::pipelineCacheData`, which returns an empty blob; `DeviceDesc::pipelineCache` still serves hits.
        bool recordsPipelines() const;

        // Set by a backend at device creation where the vertex entry of a `Point` pipeline must write a point size (Vulkan
        // on the Android floor). No capability: nothing a program may ask, only what `createPipeline` refuses.
        void requirePointSizeWrite();

        bool requiresPointSizeWrite() const;

        // Filled only on a device created with validation, in a Debug build.
        Tracker& tracker();

        AliasTracker& aliasing();

        const AliasTracker& aliasing() const;

        std::string_view label() const;

      private:
        // One visit per pool, so a handle type added to `m_pools` is never skipped.
        template<typename Visitor> void forEachPool(Visitor&& visit);

        // Buffers, then view and sampler slots, then the other pools. A backend's buffer hook may return view slots, so
        // buffers go while the slots are held. A view goes before its texture, the order every implementation handles: a
        // caller destroys a texture only after its views (VU-rojo-texture-0028), and this keeps that order within one call too.
        template<typename OnPool, typename OnSlots> void visitInRetireOrder(OnPool&& onPool, OnSlots&& onSlots);

        void drain();

        bool drained();

        std::tuple<
            HandlePool<Buffer, BufferRecord>,
            HandlePool<Texture, TextureRecord>,
            HandlePool<Pipeline, PipelineRecord>,
            HandlePool<ShaderLibrary, ShaderLibraryRecord>,
            HandlePool<Heap, HeapRecord>,
            HandlePool<Fence, FenceRecord>,
            HandlePool<Upscaler, UpscalerRecord>>
            m_pools;
        SlotAllocator m_views;
        SlotAllocator m_samplers;
        RetireHooks m_hooks;
        Capabilities m_capabilities;
        uint32_t m_waveClasses = kAllWaveClasses;
        FormatTable m_formats;
#ifndef NDEBUG
        std::atomic<uint64_t> m_unsubmittedLists = 0;

        struct ForgottenFence
        {
            Fence fence;
            uint64_t frame;
        };

        void forgetRetiredFences(uint64_t retired);

        std::mutex m_forgottenMutex;
        std::vector<ForgottenFence> m_forgottenFences;
#endif
        std::mutex m_swapchainMutex;
        std::vector<SwapchainCore*> m_swapchains;
        bool (*m_surfaceCheck)(const void* surface) = nullptr;
        TileExtent (*m_tileExtents)(Format format, TextureType type) = nullptr;
        ArenaPageSource m_arenaSource = nullptr;
        Result<void> (*m_captureAvailable)(std::string_view path) = nullptr;
        std::atomic<bool> m_capturing = false;
        // VU-rojo-cmd-0073's count for the open frame; written only in Debug builds.
        std::atomic<uint32_t> m_storageClears = 0;
        uint32_t m_framesInFlight;
        bool m_validation;
        bool m_timesScopes;
        bool m_marksScopes;
        bool m_recordsPipelines;
        bool m_requiresPointSizeWrite = false;
        std::string m_label;
        ScopeLog m_scopes;
        FrameArena m_arena;
        Tracker m_tracker;
        AliasTracker m_aliasing;
        // Mutable: reading a retired frame's timings, a const call, counts a native read.
        mutable DeviceCounts m_counts;
        // Frame number shifted left by one, bit zero set while it is open: one word, so the free-threaded destroy reads
        // a consistent pair while the frame class writes it.
        std::atomic<uint64_t> m_state = 0;
    };

    template<typename Visitor> void DeviceCore::forEachPool(Visitor&& visit)
    {
        std::apply([&](auto&... pools) { (visit(pools), ...); }, m_pools);
    }

    template<typename OnPool, typename OnSlots> void DeviceCore::visitInRetireOrder(OnPool&& onPool, OnSlots&& onSlots)
    {
        onPool(pool<Buffer>());
        onSlots();
        forEachPool([&](auto& other) {
            if constexpr (!std::is_same_v<typename std::remove_reference_t<decltype(other)>::HandleType, Buffer>)
            {
                onPool(other);
            }
        });
    }

    // Each backend defines it; the shared checks reach a device's state only through it.
    DeviceCore& coreOf(Device device);
} // namespace rojoRHI::core

namespace rojoRHI::core {
    // Without a capture hook the result is `Unsupported`; only success marks a capture in progress.
    Result<void> beginCapture(DeviceCore& core, std::string_view path);

    void endCapture(DeviceCore& core);
} // namespace rojoRHI::core

namespace rojoRHI::core {
    // The label must be valid UTF-8 with no NUL; an empty one becomes `defaultLabel`.
    std::string resolveLabel(std::string_view label, std::string_view defaultLabel);

    void checkLabel(std::string_view label);

    // Rejects overlong forms, surrogates and code points above U+10FFFF.
    bool isValidUtf8(std::string_view text);
} // namespace rojoRHI::core
