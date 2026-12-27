//----------------------------------------------------------------------------------------------------------------------
/// @file DeviceCore.cpp
/// @brief Implements the backend-neutral device state, the checks of the device chapter and the checks and state of programmatic capture.
//----------------------------------------------------------------------------------------------------------------------

#include "Core/DeviceCore.h"

#include "Base/Assert.h"
#include "Core/Recording.h"
#include "Core/Swapchains.h"
#include "Core/Tracker/Tracker.h"
#include "Core/Upscalers.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace rojoRHI::core {
    namespace {
        template<typename Record> bool releasesNative(const Record&)
        {
            return true;
        }

        // A swapchain image's record stands for a drawable the backend never created: its retirement is a deferred
        // destruction but no native release.
        bool releasesNative(const TextureRecord& record)
        {
            return !record.swapchainImage;
        }

        bool releasesNative(const ShaderLibraryRecord& record)
        {
            return !record.nativeless;
        }

#if defined(ROJORHI_VULKAN_SETS)
        // A buffer is a range of its memory's one native buffer, so retiring it releases no native object; the backend
        // counts what a memory object of the buffer's own takes with it.
        bool releasesNative(const BufferRecord&)
        {
            return false;
        }
#endif

        void releaseSlotPayload(void (*hook)(void* context, void* native), void* context, void* native)
        {
            if (hook != nullptr)
            {
                hook(context, native);
            }
        }

        // Empty, or 36 characters: hexadecimal digits in groups of 8, 4, 4, 4 and 12 joined by hyphens.
        [[maybe_unused]] bool isApplicationId(std::string_view id)
        {
            if (id.empty())
            {
                return true;
            }
            if (id.size() != 36)
            {
                return false;
            }
            for (size_t i = 0; i < id.size(); ++i)
            {
                const char c = id[i];
                const bool hyphen = i == 8 || i == 13 || i == 18 || i == 23;
                const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
                if (hyphen ? c != '-' : !hex)
                {
                    return false;
                }
            }
            return true;
        }

        // A test build's rojorhi_force_validation option validates every device, whatever its description asks for.
#ifdef ROJORHI_FORCE_VALIDATION
#ifdef NDEBUG
#error "ROJORHI_FORCE_VALIDATION is for Debug builds: a Release build contains no validation tracker"
#endif
        constexpr bool kForceValidation = true;
#else
        constexpr bool kForceValidation = false;
#endif
    } // namespace

    Result<void> validateDeviceDesc([[maybe_unused]] const DeviceDesc& desc)
    {
#ifdef NDEBUG
        if (desc.validation)
        {
            return std::unexpected(Error{ ErrorCategory::Unsupported, "DeviceDesc::validation is set, but this Release build contains no validation tracker" });
        }
#endif
        ROJORHI_VU(desc.framesInFlight == 2 || desc.framesInFlight == 3, "VU-rojo-device-0001", "framesInFlight is {}, not 2 or 3", desc.framesInFlight);
        ROJORHI_VU(
            isApplicationId(desc.applicationId),
            "VU-rojo-device-0011",
            "applicationId \"{}\" is neither empty nor a GUID of 8, 4, 4, 4 and 12 hexadecimal digits joined by hyphens",
            desc.applicationId
        );
        // A backend's creation may reach XeSS, as D3D12's probe does.
        checkXessThread("createDevice");
        return {};
    }

    void checkObject([[maybe_unused]] const void* impl, [[maybe_unused]] std::string_view kind)
    {
        ROJORHI_VU(impl != nullptr, "VU-rojo-core-0004", "a default-constructed {} was used", kind);
    }

    DeviceCore::DeviceCore(const DeviceDesc& desc, uint32_t poolCapacity)
        : m_pools(
              PoolCapacity{ poolCapacity },
              PoolCapacity{ poolCapacity },
              PoolCapacity{ poolCapacity },
              PoolCapacity{ poolCapacity },
              PoolCapacity{ poolCapacity },
              PoolCapacity{ poolCapacity },
              PoolCapacity{ poolCapacity }
          ),
          m_framesInFlight(desc.framesInFlight), m_validation(kForceValidation || desc.validation), m_timesScopes(desc.scopeTimings),
          m_marksScopes(desc.debugMarkers || desc.enableCapture), m_recordsPipelines(desc.pipelineCacheData),
          m_label(resolveLabel(desc.label, "rojorhi.device.unnamed")), m_scopes(desc.framesInFlight), m_arena(desc.framesInFlight)
    {
        std::get<HandlePool<Buffer, BufferRecord>>(m_pools).countInto(&m_counts.nativeCreateCalls, &m_counts.gpuAllocations);
        std::get<HandlePool<Texture, TextureRecord>>(m_pools).countInto(&m_counts.nativeCreateCalls, &m_counts.gpuAllocations);
        std::get<HandlePool<Heap, HeapRecord>>(m_pools).countInto(&m_counts.nativeCreateCalls, &m_counts.gpuAllocations);
        std::get<HandlePool<Pipeline, PipelineRecord>>(m_pools).countInto(&m_counts.nativeCreateCalls, &m_counts.pipelinesCreated);
        std::get<HandlePool<ShaderLibrary, ShaderLibraryRecord>>(m_pools).countInto(&m_counts.nativeCreateCalls);
        std::get<HandlePool<Fence, FenceRecord>>(m_pools).countInto(&m_counts.nativeCreateCalls);
        std::get<HandlePool<Upscaler, UpscalerRecord>>(m_pools).countInto(&m_counts.nativeCreateCalls);
    }

    uint32_t DeviceCore::addStorageClears(uint32_t mips)
    {
        return m_storageClears.fetch_add(mips, std::memory_order_relaxed);
    }

    void DeviceCore::beginFrame()
    {
        const uint64_t state = m_state.load();
        ROJORHI_VU((state & 1) == 0, "VU-rojo-device-0003", "beginFrame was called while frame {} is still open", state >> 1);
        const uint64_t frame = (state >> 1) + 1;
        if (frame > m_framesInFlight && m_hooks.waitFrame != nullptr)
        {
            m_hooks.waitFrame(m_hooks.context, frame - m_framesInFlight);
        }
        m_state.store((frame << 1) | 1);
        m_scopes.clearReport();
#ifndef NDEBUG
        m_storageClears.store(0, std::memory_order_relaxed);
#endif
        // The reused slot's work is complete when the clock records it: a backend's wait for it has returned, or a backend
        // with no wait completed it at submission. The submissions from here on are the new frame's. No pool lock is held.
        beginFrameClock(*this, frame > m_framesInFlight ? frame - m_framesInFlight : 0);
        if (frame > m_framesInFlight)
        {
            const uint64_t retired = frame - m_framesInFlight;
            visitInRetireOrder(
                [&](auto& pool) {
                    const auto hook = m_hooks.forType<typename std::remove_reference_t<decltype(pool)>::HandleType>();
                    pool.retire(retired, [&](auto& record) {
                        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(record)>, UpscalerRecord>)
                        {
                            noteUpscalerReleased(record, "beginFrame's release of an XeSS upscaler");
                        }
                        if (hook != nullptr)
                        {
                            hook(m_hooks.context, record);
                        }
                        DeviceCounts::add(m_counts.deferredRetired);
                        if (releasesNative(record))
                        {
                            DeviceCounts::add(m_counts.nativeCreateCalls);
                        }
                    });
                },
                [&] {
                    // A destroyed view or sampler counts as retired, and as a native call where a backend's slots hold
                    // native objects; what a released range or a replaced write leaves goes to the hooks uncounted.
                    uint64_t heapReleases = m_views.retire(retired, [&](void* native) { releaseSlotPayload(m_hooks.view, m_hooks.context, native); });
                    heapReleases += m_samplers.retire(retired, [&](void* native) { releaseSlotPayload(m_hooks.sampler, m_hooks.context, native); });
                    DeviceCounts::add(m_counts.deferredRetired, heapReleases);
                    if (m_hooks.countDescriptorSlotReleases)
                    {
                        DeviceCounts::add(m_counts.nativeCreateCalls, heapReleases);
                    }
                }
            );
#ifndef NDEBUG
            forgetRetiredFences(retired);
#endif
            const uint32_t slot = static_cast<uint32_t>(frame % m_framesInFlight);
            // The slot's scopes leave the arena pages their labels live in before the rewind makes the pages claimable,
            // and the backend reads their timestamps while the labels are still valid.
            m_scopes.retire(slot, retired, m_hooks.scopeTimes, m_hooks.context);
            m_arena.rewind(slot);
            if (m_hooks.frameSlot != nullptr)
            {
                m_hooks.frameSlot(m_hooks.context, slot);
            }
        }
    }

    void DeviceCore::endFrame()
    {
        const uint64_t state = m_state.load();
        ROJORHI_VU((state & 1) != 0, "VU-rojo-device-0004", "endFrame was called with no frame open");
        ROJORHI_VU(
            m_unsubmittedLists.load() == 0,
            "VU-rojo-device-0005",
            "endFrame was called with {} command lists of frame {} not submitted",
            m_unsubmittedLists.load(),
            state >> 1
        );
        // The slot's internal fence is signalled on the graphics queue after the frame's graphics submissions, which
        // must have joined the frame's compute and copy work (VU-rojo-device-0006).
        endFrameClock(*this, state >> 1);
        m_state.store(state & ~uint64_t{ 1 });
    }

    void DeviceCore::beginDestroy()
    {
        ROJORHI_VU(!frameOpen(), "VU-rojo-device-0002", "destroyDevice was called while frame {} is open", frameNumber());
        // The arena's pages are the library's own buffers, not leaks of the caller.
        for (const Buffer page : m_arena.takePages())
        {
            destroy(page);
        }
        if (m_validation)
        {
            std::apply(
                [](auto&... pools) {
                    (pools.forEachLive([](const auto& record) {
                        // An acquired swapchain image is the swapchain's: the caller cannot destroy it, and the
                        // swapchain warns.
                        if constexpr (requires { record.swapchainImage; })
                        {
                            if (record.swapchainImage)
                            {
                                return;
                            }
                        }
                        ROJORHI_LOG_WARN("object \"{}\" is still live at device destruction", record.label);
                    }),
                     ...);
                },
                m_pools
            );
        }
        {
            std::lock_guard lock(m_swapchainMutex);
            if (m_validation)
            {
                for (const SwapchainCore* swapchain : m_swapchains)
                {
                    ROJORHI_LOG_WARN("object \"{}\" is still live at device destruction", swapchain->label);
                }
            }
            m_swapchains.clear();
        }
        drain();
    }

    void DeviceCore::drain()
    {
        visitInRetireOrder(
            [&](auto& pool) {
                const auto hook = m_hooks.forType<typename std::remove_reference_t<decltype(pool)>::HandleType>();
                pool.drain([&](auto& record) {
                    if constexpr (std::is_same_v<std::remove_cvref_t<decltype(record)>, UpscalerRecord>)
                    {
                        noteUpscalerReleased(record, "destroyDevice's release of an XeSS upscaler");
                    }
                    if (hook != nullptr)
                    {
                        hook(m_hooks.context, record);
                    }
                });
            },
            [&] {
                m_views.drain([&](void* native) { releaseSlotPayload(m_hooks.view, m_hooks.context, native); });
                m_samplers.drain([&](void* native) { releaseSlotPayload(m_hooks.sampler, m_hooks.context, native); });
            }
        );
    }

    bool DeviceCore::drained()
    {
        bool empty = true;
        forEachPool([&](auto& pool) { empty = pool.empty() && empty; });
        return empty && m_views.empty() && m_samplers.empty();
    }

    DeviceCore::~DeviceCore()
    {
        ROJORHI_INTERNAL_ASSERT(drained(), "a device core was destroyed with live or pending records; its backend must call beginDestroy first");
        // Release builds only clear: a hook would run on backend state that is already gone.
        forEachPool([](auto& pool) { pool.drain([](auto&) {}); });
    }

    void DeviceCore::setRetireHooks(const RetireHooks& hooks)
    {
        m_hooks = hooks;
    }

    const RetireHooks& DeviceCore::retireHooks() const
    {
        return m_hooks;
    }

    void DeviceCore::setSurfaceCheck(bool (*check)(const void* surface))
    {
        m_surfaceCheck = check;
    }

    bool (*DeviceCore::surfaceCheck() const)(const void* surface)
    {
        return m_surfaceCheck;
    }

    void DeviceCore::setArenaSource(ArenaPageSource source)
    {
        m_arenaSource = source;
    }

    ArenaPageSource DeviceCore::arenaSource() const
    {
        ROJORHI_INTERNAL_ASSERT(m_arenaSource != nullptr, "the backend registered no frame-arena page source");
        return m_arenaSource;
    }

    void DeviceCore::setCaptureAvailable(Result<void> (*available)(std::string_view path))
    {
        m_captureAvailable = available;
    }

    Result<void> (*DeviceCore::captureAvailable() const)(std::string_view path)
    {
        return m_captureAvailable;
    }

    bool DeviceCore::capturing() const
    {
        return m_capturing.load();
    }

    bool DeviceCore::exchangeCapturing(bool capturing)
    {
        return m_capturing.exchange(capturing);
    }

    void DeviceCore::submitScopes(const CommandListCore& list)
    {
        if (!timesScopes())
        {
            return;
        }
        m_scopes.submit(static_cast<uint32_t>(list.frame % m_framesInFlight), list.type, list.scopeLog);
    }

    std::span<const ScopeTiming> DeviceCore::scopeTimings() const
    {
        return m_scopes.report();
    }

    DeviceCounts& DeviceCore::counts() const
    {
        return m_counts;
    }

    Counters DeviceCore::counters() const
    {
        Counters counters;
        // Every count is its own atomic, so a snapshot is plain relaxed loads and takes no lock; only the misses are a
        // difference of two reads.
        counters.nativeCreateCalls = DeviceCounts::read(m_counts.nativeCreateCalls);
        counters.nativeRecordCalls = DeviceCounts::read(m_counts.nativeRecordCalls);
        counters.nativeSubmitCalls = DeviceCounts::read(m_counts.nativeSubmitCalls);
        counters.nativeHostCalls = DeviceCounts::read(m_counts.nativeHostCalls);
        counters.cpuAllocations = DeviceCounts::read(m_counts.cpuAllocations);
        // Frame-arena pages are buffers of the pool, so they are counted with the buffers.
        counters.gpuAllocations = DeviceCounts::read(m_counts.gpuAllocations);
        counters.frameDataUploads = DeviceCounts::read(m_counts.frameDataUploads);
        counters.frameArenaBytes = DeviceCounts::read(m_counts.frameArenaBytes);
        counters.frameArenaGrowths = m_arena.growths();
        counters.descriptorWrites = DeviceCounts::read(m_counts.descriptorWrites);
        counters.globalBarriers = DeviceCounts::read(m_counts.globalBarriers);
        counters.bufferBarriers = DeviceCounts::read(m_counts.bufferBarriers);
        counters.textureBarriers = DeviceCounts::read(m_counts.textureBarriers);
        counters.nativeBarriers = DeviceCounts::read(m_counts.nativeBarriers);
        counters.pipelinesCreated = DeviceCounts::read(m_counts.pipelinesCreated);
        // A miss is a creation the backend's cache did not serve; the Null backend never counts a hit. The two counts
        // are read apart, so a hit landing between the reads shows, in that snapshot, as an earlier miss turned hit, or
        // would wrap without the clamp at zero. The next snapshot is exact.
        counters.pipelineCacheHits = DeviceCounts::read(m_counts.pipelineCacheHits);
        counters.pipelineCacheMisses = counters.pipelinesCreated - std::min(counters.pipelineCacheHits, counters.pipelinesCreated);
        counters.pipelineCompileNanoseconds = DeviceCounts::read(m_counts.pipelineCompileNanoseconds);
        counters.encodersOpened = DeviceCounts::read(m_counts.encodersOpened);
        counters.deferredDestructionsRetired = DeviceCounts::read(m_counts.deferredRetired);
        return counters;
    }

    void DeviceCore::addSwapchain(SwapchainCore& swapchain)
    {
        std::lock_guard lock(m_swapchainMutex);
        ROJORHI_VU(
            std::none_of(
                m_swapchains.begin(),
                m_swapchains.end(),
                [&](const SwapchainCore* live) { return live->surface == swapchain.surface && live->display == swapchain.display; }
            ),
            "VU-rojo-present-0006",
            "the surface of the swapchain \"{}\" is the surface of another swapchain of the device that was not destroyed",
            swapchain.label
        );
        m_swapchains.push_back(&swapchain);
    }

    void DeviceCore::removeSwapchain(SwapchainCore& swapchain)
    {
        std::lock_guard lock(m_swapchainMutex);
        std::erase(m_swapchains, &swapchain);
    }

    Capabilities& DeviceCore::capabilities()
    {
        return m_capabilities;
    }

    const Capabilities& DeviceCore::capabilities() const
    {
        return m_capabilities;
    }

    uint32_t& DeviceCore::waveClasses()
    {
        return m_waveClasses;
    }

    uint32_t DeviceCore::waveClasses() const
    {
        return m_waveClasses;
    }

    void DeviceCore::setFormatCapabilities(Format format, const FormatCapabilities& capabilities)
    {
        ROJORHI_INTERNAL_ASSERT(static_cast<uint32_t>(format) < kFormatCount, "a backend set capabilities for a value that is not a Format");
        m_formats[static_cast<uint32_t>(format)] = capabilities;
    }

    void DeviceCore::setFormatTable(const FormatTable& table)
    {
        m_formats = table;
    }

    void DeviceCore::setTileExtents(TileExtent (*extents)(Format format, TextureType type))
    {
        m_tileExtents = extents;
    }

    TileExtent DeviceCore::tileExtent(Format format, TextureType type) const
    {
        ROJORHI_INTERNAL_ASSERT(m_tileExtents != nullptr, "the backend registered no tile extents");
        return m_tileExtents(format, type);
    }

    FormatCapabilities DeviceCore::formatCapabilities(Format format) const
    {
        checkQueryFormat(format);
        return m_formats[static_cast<uint32_t>(format)];
    }

    bool DeviceCore::frameOpen() const
    {
        return (m_state.load() & 1) != 0;
    }

    uint64_t DeviceCore::frameNumber() const
    {
        return m_state.load() >> 1;
    }

    uint64_t DeviceCore::releaseFrame() const
    {
        const uint64_t state = m_state.load();
        return (state & 1) != 0 ? (state >> 1) : (state >> 1) + 1;
    }

    SlotAllocator& DeviceCore::views()
    {
        return m_views;
    }

    SlotAllocator& DeviceCore::samplers()
    {
        return m_samplers;
    }

    FrameArena& DeviceCore::arena()
    {
        return m_arena;
    }

#ifndef NDEBUG
    void DeviceCore::noteListAcquired()
    {
        ++m_unsubmittedLists;
    }

    void DeviceCore::noteListSubmitted()
    {
        --m_unsubmittedLists;
    }

    void DeviceCore::forgetFenceAtRetire(Fence fence)
    {
        if (m_validation)
        {
            const std::lock_guard held(m_forgottenMutex);
            m_forgottenFences.push_back(ForgottenFence{ fence, releaseFrame() });
        }
    }

    void DeviceCore::forgetRetiredFences(uint64_t retired)
    {
        // Only `beginFrame` calls it, with no pool lock held: the tracker's lock is never taken under a pool's.
        std::vector<Fence> forget;
        {
            const std::lock_guard held(m_forgottenMutex);
            std::erase_if(m_forgottenFences, [&](const ForgottenFence& entry) {
                // A wait or query that observes does so before it drops its pin, so a fence with none has observed.
                if (entry.frame > retired || pool<Fence>().pinCount(HandlePool<Fence, FenceRecord>::slotIndex(entry.fence)) != 0)
                {
                    return false;
                }
                forget.push_back(entry.fence);
                return true;
            });
        }
        for (const Fence fence : forget)
        {
            forgetFence(*this, fence);
        }
    }
#endif

    uint32_t DeviceCore::framesInFlight() const
    {
        return m_framesInFlight;
    }

    bool DeviceCore::validation() const
    {
        return m_validation;
    }

    bool DeviceCore::timesScopes() const
    {
        return m_timesScopes && m_capabilities.scopeTimings;
    }

    bool DeviceCore::marksScopes() const
    {
        return m_marksScopes;
    }

    bool DeviceCore::recordsPipelines() const
    {
        return m_recordsPipelines;
    }

    void DeviceCore::requirePointSizeWrite()
    {
        m_requiresPointSizeWrite = true;
    }

    bool DeviceCore::requiresPointSizeWrite() const
    {
        return m_requiresPointSizeWrite;
    }

    Tracker& DeviceCore::tracker()
    {
        return m_tracker;
    }

    AliasTracker& DeviceCore::aliasing()
    {
        return m_aliasing;
    }

    const AliasTracker& DeviceCore::aliasing() const
    {
        return m_aliasing;
    }

    std::string_view DeviceCore::label() const
    {
        return m_label;
    }
} // namespace rojoRHI::core

namespace rojoRHI::core {
    Result<void> beginCapture(DeviceCore& core, [[maybe_unused]] std::string_view path)
    {
        ROJORHI_VU(!path.empty(), "VU-rojo-diag-0009", "beginCapture was given an empty path");
        if (core.captureAvailable() == nullptr)
        {
            return std::unexpected(Error{ ErrorCategory::Unsupported, std::format("this backend has no capture tool for the device \"{}\"", core.label()) });
        }
        // Claiming the in-progress state and checking it are one step, so two concurrent calls cannot both pass.
        [[maybe_unused]] const bool wasCapturing = core.exchangeCapturing(true);
        ROJORHI_VU(!wasCapturing, "VU-rojo-diag-0008", "beginCapture was called on the device \"{}\" while its capture is in progress", core.label());
        Result<void> started = core.captureAvailable()(path);
        if (!started.has_value())
        {
            core.exchangeCapturing(false);
            started.error().message = std::format("beginCapture of the device \"{}\": {}", core.label(), started.error().message);
        }
        return started;
    }

    void endCapture(DeviceCore& core)
    {
        [[maybe_unused]] const bool wasCapturing = core.exchangeCapturing(false);
        ROJORHI_VU(wasCapturing, "VU-rojo-diag-0010", "endCapture was called on the device \"{}\" with no capture in progress", core.label());
    }
} // namespace rojoRHI::core
