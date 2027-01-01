//----------------------------------------------------------------------------------------------------------------------
/// @file NullDevice.cpp
/// @brief Implements the Null backend's public device and queue entries by calling the shared core, and the arithmetic of its address encoding.
//----------------------------------------------------------------------------------------------------------------------

#include "NullDevice.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Fences.h"
#include "Core/Formats.h"
#include "Core/Memory.h"
#include "Core/Pipelines.h"
#include "Core/Recording.h"
#include "Core/Swapchains.h"
#include "Core/Textures.h"
#include "Core/Tracker/References.h"
#include "Core/Tracker/Tracker.h"
#include "Core/Upscalers.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <format>
#include <memory>
#include <optional>
#include <utility>

namespace rojoRHI {
    namespace {
        constexpr std::array<UpscalerSupport, 4> kUpscalers = { { { UpscalerKind::MetalFX, 0.25f, 1.0f },
                                                                  { UpscalerKind::DLSS, 0.25f, 1.0f },
                                                                  { UpscalerKind::FSR, 0.25f, 1.0f },
                                                                  { UpscalerKind::XeSS, 0.25f, 1.0f } } };

        // Each value is the reference's Floor column unless its comment says otherwise, so a program that fits the Null
        // device fits both production backends.
        Limits nullLimits()
        {
            Limits limits;
            limits.maxViews = 996'926; // Floor: tier 3's view heap less the D3D12 reservation.
            limits.maxSamplers = 996;
            limits.maxRootBlockSize = 65'536;
            limits.rootAlignment = 256;
            limits.frameDataAlignment = 256;
            limits.maxBufferSize =
                1ull << 32; // Unverified: the Floor column names no number ("device"); 4 GiB, an arbitrary value above the 2^29 - 1 Addr reach.
            limits.maxAddrOffset = kNullMaxAddrOffset;
            limits.maxTextureDimension1D = 16'384;
            limits.maxTextureDimension2D = 16'384;
            limits.maxTextureDimension3D = 2'048;
            limits.maxTextureDimensionCube = 16'384;
            limits.maxTextureLayers = 2'048;
            limits.maxColorAttachments = 8;
            limits.maxColorBytesPerSample = 64;
            limits.maxSamplerAnisotropy = 16;
            limits.maxDrawIndirectCount = 65'535;
            limits.maxStorageClearsPerFrame = 1'024;
            limits.maxDispatchGroups = 65'535;
            limits.maxThreadsPerGroup = 1'024;
            limits.maxGroupSize[0] = 1'024;
            limits.maxGroupSize[1] = 1'024;
            limits.maxGroupSize[2] = 64;
            limits.maxGroupSharedMemory = 32'768;
            limits.maxMeshTaskGroups = 65'535;
            limits.maxMeshTaskGroupsTotal = 4'194'304;
            // The widest range a backend reports, so that a program tested here meets a range.
            limits.minWaveSize = 4;
            limits.maxWaveSize = 128;
            return limits;
        }

        // 256 is the Null backend's own round number, neither Metal's nor D3D12's, so a caller that hard-codes either finds
        // out here.
        PlacementRequirements nullBufferRequirements(const BufferDesc& desc)
        {
            constexpr uint64_t kAlignment = 256;
            return PlacementRequirements{ (desc.size + kAlignment - 1) / kAlignment * kAlignment, kAlignment };
        }

        // 1024 is the Null backend's own round number, like the buffer's 256. Safe for a descriptor the core has not checked
        // yet.
        PlacementRequirements nullTextureRequirements(const TextureDesc& desc)
        {
            constexpr uint64_t kAlignment = 1024;
            core::FormatLayout layout = core::formatLayout(desc.format);
            if (desc.format == Format::D32FloatS8)
            {
                layout.blockBytes = 8; // The Null device's own size for a format with no packed texel size.
            }
            uint64_t bytes = 0;
            for (uint32_t mip = 0; mip < std::min(desc.mips, 32u); ++mip)
            {
                const uint64_t width = std::max(desc.extent.width >> mip, 1u);
                const uint64_t height = std::max(desc.extent.height >> mip, 1u);
                const uint64_t depth = std::max(desc.extent.depth >> mip, 1u);
                bytes +=
                    (width + layout.blockWidth - 1) / layout.blockWidth * ((height + layout.blockHeight - 1) / layout.blockHeight) * depth * layout.blockBytes;
            }
            bytes *= uint64_t{ desc.layers } * desc.samples;
            return PlacementRequirements{ (std::max(bytes, uint64_t{ 1 }) + kAlignment - 1) & ~(kAlignment - 1), kAlignment };
        }

        // A Gpu buffer's `native` is null: it has no host memory.
        void retireBuffer(void*, core::BufferRecord& record)
        {
            freeHostMemory(record.native);
            record.native = nullptr;
        }

        void returnSlotLists(void* context, uint32_t slot)
        {
            ListPool& pool = static_cast<DeviceImpl*>(context)->listPools[slot];
            std::lock_guard lock(pool.mutex);
            pool.used = 0;
        }

        void freeSlotSwapchains(void* context, uint32_t slot)
        {
            DeviceImpl& device = *static_cast<DeviceImpl*>(context);
            std::lock_guard lock(device.swapchainMutex);
            // A swapchain is no pool record, so the core's retire loop cannot see it.
            const uint64_t freed = device.retiredSwapchains[slot].size();
            core::DeviceCounts::add(device.core.counts().deferredRetired, freed);
            core::DeviceCounts::add(device.core.counts().nativeCreateCalls, freed);
            device.retiredSwapchains[slot].clear();
        }

        void reuseSlot(void* context, uint32_t slot)
        {
            returnSlotLists(context, slot);
            freeSlotSwapchains(context, slot);
        }
    } // namespace

    DeviceImpl& DeviceImpl::of(Device device)
    {
        core::checkObject(device.m_impl, "Device");
        return *device.m_impl;
    }

    Device DeviceImpl::wrap(DeviceImpl* impl)
    {
        Device device;
        device.m_impl = impl;
        return device;
    }

    SwapchainImpl& SwapchainImpl::of(Swapchain swapchain)
    {
        core::checkObject(swapchain.m_impl, "Swapchain");
        return *swapchain.m_impl;
    }

    Swapchain SwapchainImpl::wrap(SwapchainImpl* impl)
    {
        Swapchain swapchain;
        swapchain.m_impl = impl;
        return swapchain;
    }

    namespace core {
        DeviceCore& coreOf(Device device)
        {
            return DeviceImpl::of(device).core;
        }

        SwapchainCore& coreOf(Swapchain swapchain)
        {
            return SwapchainImpl::of(swapchain).core;
        }
    } // namespace core

    Result<Device> createDevice(const DeviceDesc& desc) noexcept
    {
        if (Result<void> valid = core::validateDeviceDesc(desc); !valid)
        {
            return std::unexpected(std::move(valid.error()));
        }
        auto impl = std::make_unique<DeviceImpl>(desc);
        Capabilities& capabilities = impl->core.capabilities();
        capabilities.adapterName = "Null";
        capabilities.floorName = "Null";
        capabilities.limits = nullLimits();
        capabilities.maxViews = capabilities.limits.maxViews;
        capabilities.maxSamplers = capabilities.limits.maxSamplers;
        capabilities.uploadInDeviceMemory = true;
        capabilities.placementSparse = true;
        capabilities.meshTasks = true;
        capabilities.meshTasksIndirect = true;
        capabilities.wireframe = true;
        capabilities.vertexStageWrites = true;
        capabilities.indirectDrawCount = true;
        capabilities.float16 = true;
        capabilities.waveOps = true;
        capabilities.conservativeRaster = true;
        capabilities.scopeTimings = true;
        capabilities.capture = false;
        capabilities.sdrSwapchainFormat = Format::BGRA8Unorm;
        capabilities.colorAttachmentRead = true;
        capabilities.memorylessAttachments = false;
        capabilities.linearSrgbResolve = false; // No pass writes a texel, so no resolve averages anything.
        capabilities.upscalers = kUpscalers;
        capabilities.backend = Backend::Null;
        capabilities.backendName = "Null";
        impl->core.setFormatTable(core::formatCeilings());
        impl->core.setTileExtents(core::standardTileExtent);
        impl->core.setArenaSource(createArenaPage);
        core::RetireHooks hooks;
        hooks.context = impl.get();
        hooks.buffer = retireBuffer;
        hooks.frameSlot = reuseSlot;
        impl->core.setRetireHooks(hooks);
        if (!desc.pipelineCache.empty())
        {
            // A blob of any other origin or version is a cache miss, never an error.
            if (const std::optional<uint64_t> carried = parseNullPipelineCache(desc.pipelineCache))
            {
                impl->cachedPipelines = *carried;
            }
            else
            {
                ROJORHI_LOG_WARN("the pipeline cache blob was not written by this version of the Null backend and is discarded");
            }
        }
        return DeviceImpl::wrap(impl.release());
    }

    void destroyDevice(Device device) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(device);
        impl.core.beginDestroy();
        delete &impl;
    }

    const Capabilities& Device::capabilities() const noexcept
    {
        return DeviceImpl::of(*this).core.capabilities();
    }

    FormatCapabilities Device::formatCapabilities(Format format) const noexcept
    {
        return DeviceImpl::of(*this).core.formatCapabilities(format);
    }

    void Device::beginFrame() noexcept
    {
        DeviceImpl::of(*this).core.beginFrame();
    }

    Counters Device::counters() const noexcept
    {
        return DeviceImpl::of(*this).core.counters();
    }

    std::span<const ScopeTiming> Device::scopeTimings() noexcept
    {
        core::DeviceCore& core = DeviceImpl::of(*this).core;
        const std::span<const ScopeTiming> report = core.scopeTimings();
        if (!report.empty())
        {
            // Null keeps no timestamps; this counts the one read of the retired frame's timestamps a native backend makes.
            core::DeviceCounts::add(core.counts().nativeHostCalls);
        }
        return report;
    }

    Result<void> Device::beginCapture(std::string_view path) noexcept
    {
        return core::beginCapture(DeviceImpl::of(*this).core, path);
    }

    void Device::endCapture() noexcept
    {
        core::endCapture(DeviceImpl::of(*this).core);
    }

    void Device::endFrame() noexcept
    {
        DeviceImpl::of(*this).core.endFrame();
    }

    Result<Buffer> Device::createBuffer(const BufferDesc& desc, std::span<const std::byte> initial, Placement placement) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const PlacementRequirements requirements = placement.heap.bits != 0 ? nullBufferRequirements(desc) : PlacementRequirements{};
        core::BufferRecord record = core::prepareBuffer(impl.core, desc, initial, placement, requirements);
        // Only Upload and Readback buffers get host memory; a Gpu buffer keeps its record and drops its initial data.
        std::byte* host = nullptr;
        if (desc.memory != Memory::Gpu)
        {
            host = allocateHostMemory(desc.size);
            if (host == nullptr)
            {
                return std::unexpected(
                    Error{ ErrorCategory::OutOfMemory, std::format("no host memory for {} bytes of buffer \"{}\"", desc.size, record.label) }
                );
            }
            if (!initial.empty())
            {
                std::memcpy(host, initial.data(), initial.size());
            }
            record.native = host;
        }
        Result<Buffer> buffer = core::addBuffer(impl.core, std::move(record));
        if (!buffer)
        {
            freeHostMemory(host);
            return buffer;
        }
        if (host != nullptr)
        {
            core::DeviceCounts::add(impl.core.counts().cpuAllocations);
        }
        return buffer;
    }

    Result<Heap> Device::createHeap(const HeapDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const Heap heap = impl.core.pool<Heap>().allocate(core::prepareHeap(desc));
        if (heap.bits == 0)
        {
            return std::unexpected(core::tableFull("heap", impl.core.pool<Heap>().capacity()));
        }
        return heap;
    }

    PlacementRequirements Device::placementRequirements(const BufferDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::checkBufferRequirementsQuery(impl.core, desc);
        return nullBufferRequirements(desc);
    }

    PlacementRequirements Device::placementRequirements(const TextureDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::checkTextureRequirementsQuery(impl.core, desc);
        return nullTextureRequirements(desc);
    }

    Result<Texture> Device::createTexture(const TextureDesc& desc, std::span<const TextureData> initial, Placement placement) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const PlacementRequirements requirements = placement.heap.bits != 0 ? nullTextureRequirements(desc) : PlacementRequirements{};
        // A Null texture keeps its record and drops its texels, initial data included.
        return core::addTexture(impl.core, core::prepareTexture(impl.core, desc, initial, placement, requirements));
    }

    Result<ViewIndex> Device::createView(Texture texture, const TextureViewDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        // No native object: the slot's payload is null.
        (void)core::checkView(impl.core, texture, desc);
        return core::addView(impl.core, texture, nullptr);
    }

    Result<SamplerIndex> Device::createSampler(const SamplerDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        // No native object: the slot's payload is null.
        core::checkSampler(impl.core, desc);
        return core::addSampler(impl.core, nullptr);
    }

    Result<IndexRange> Device::reserveViews(uint32_t count) noexcept
    {
        return core::reserveViews(DeviceImpl::of(*this).core, count);
    }

    void Device::writeView(IndexRange range, uint32_t index, Texture texture, const TextureViewDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        (void)core::checkViewWrite(impl.core, range, index, texture, desc);
        // A racing release of the range leaves nothing to release: the payload is null.
        (void)core::placeView(impl.core, range, index, texture, nullptr);
    }

    Result<IndexRange> Device::reserveSamplers(uint32_t count) noexcept
    {
        return core::reserveSamplers(DeviceImpl::of(*this).core, count);
    }

    void Device::writeSampler(IndexRange range, uint32_t index, const SamplerDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::checkSamplerWrite(impl.core, range, index, desc);
        // A racing release of the range leaves nothing to release: the payload is null.
        (void)core::placeSampler(impl.core, range, index, nullptr);
    }

    void Device::release(IndexRange range) noexcept
    {
        core::releaseRange(DeviceImpl::of(*this).core, range);
    }

    Addr Device::address(Buffer buffer, uint64_t offset) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        // The Null encoding is D3D12's, not a virtual address: the buffer's slot index and the byte offset.
        const std::optional<uint32_t> slot =
            core::readBufferAddress(impl.core, buffer, offset, impl.core.capabilities().limits.maxAddrOffset, [&](const core::BufferRecord&) {
                return core::HandlePool<Buffer, core::BufferRecord>::slotIndex(buffer);
            });
        return slot ? Addr{ *slot, static_cast<uint32_t>(offset) } : Addr{};
    }

    std::byte* Device::cpuPointer(Buffer buffer) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        return core::readBufferCpuPointer(impl.core, buffer, [](const core::BufferRecord& record) { return static_cast<std::byte*>(record.native); });
    }

    TileShape Device::tileShape(Texture texture) noexcept
    {
        return core::tileShape(DeviceImpl::of(*this).core, texture);
    }

    TileShape Device::tileShape(Buffer buffer) noexcept
    {
        return core::tileShape(DeviceImpl::of(*this).core, buffer);
    }

    void Device::destroy(Buffer buffer) noexcept
    {
        core::destroyBuffer(DeviceImpl::of(*this).core, buffer);
    }

    void Device::destroy(Texture texture) noexcept
    {
        core::destroyTexture(DeviceImpl::of(*this).core, texture);
    }

    void Device::destroy(Pipeline pipeline) noexcept
    {
        DeviceImpl::of(*this).core.destroy(pipeline);
    }

    void Device::destroy(ShaderLibrary library) noexcept
    {
        DeviceImpl::of(*this).core.destroy(library);
    }

    void Device::destroy(Heap heap) noexcept
    {
        core::destroyHeap(DeviceImpl::of(*this).core, heap);
    }

    Queue Device::queue(QueueType type) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const size_t index = static_cast<size_t>(type);
        ROJORHI_INTERNAL_ASSERT(index < impl.queues.size(), "a QueueType outside the enumerators has no queue");
        return QueueImpl::wrap(&impl.queues[index]);
    }

    Result<ShaderLibrary> Device::loadShaderLibrary(std::span<const std::byte> blob, std::string_view label) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::ShaderLibraryRecord record = core::prepareShaderLibrary(blob, label);
        Result<std::vector<core::ShaderEntryRecord>> entries = parseNullShaderLibrary(blob);
        if (!entries)
        {
            return std::unexpected(std::move(entries.error()));
        }
        record.entries = std::move(*entries);
        const ShaderLibrary library = impl.core.pool<ShaderLibrary>().allocate(std::move(record));
        if (library.bits == 0)
        {
            return std::unexpected(core::tableFull("shader library", impl.core.pool<ShaderLibrary>().capacity()));
        }
        return library;
    }

    Result<Pipeline> Device::createPipeline(const GraphicsPipelineDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const Pipeline pipeline = impl.core.pool<Pipeline>().allocate(core::prepareGraphicsPipeline(impl.core, desc));
        if (pipeline.bits == 0)
        {
            return std::unexpected(core::tableFull("pipeline", impl.core.pool<Pipeline>().capacity()));
        }
        if (impl.core.recordsPipelines())
        {
            ++impl.cachedPipelines;
        }
        return pipeline;
    }

    Result<Pipeline> Device::createPipeline(const ComputePipelineDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const Pipeline pipeline = impl.core.pool<Pipeline>().allocate(core::prepareComputePipeline(impl.core, desc));
        if (pipeline.bits == 0)
        {
            return std::unexpected(core::tableFull("pipeline", impl.core.pool<Pipeline>().capacity()));
        }
        if (impl.core.recordsPipelines())
        {
            ++impl.cachedPipelines;
        }
        return pipeline;
    }

    Result<std::vector<std::byte>> Device::pipelineCacheData() noexcept
    {
        const DeviceImpl& impl = DeviceImpl::of(*this);
        // A device created with `DeviceDesc::pipelineCacheData` cleared records nothing (chapter 06).
        if (!impl.core.recordsPipelines())
        {
            return std::vector<std::byte>{};
        }
        return serializeNullPipelineCache(impl.cachedPipelines);
    }

    Result<Fence> Device::createFence(uint64_t initial, std::string_view label) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const Fence fence = impl.core.pool<Fence>().allocate(core::prepareFence(initial, label));
        if (fence.bits == 0)
        {
            return std::unexpected(core::tableFull("fence", impl.core.pool<Fence>().capacity()));
        }
        return fence;
    }

    Result<Upscaler> Device::createUpscaler(const UpscalerDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        Result<core::UpscalerRecord> record = core::prepareUpscaler(impl.core, desc);
        if (!record)
        {
            return std::unexpected(std::move(record.error()));
        }
        // Null's model of each kind: MetalFX takes the smallest content its listed range takes, as Metal 4 does; the
        // others take any content, as FSR does.
        if (record->kind == UpscalerKind::MetalFX)
        {
            const std::span<const UpscalerSupport> offered = impl.core.capabilities().upscalers;
            const auto support = std::ranges::find(offered, UpscalerKind::MetalFX, &UpscalerSupport::kind);
            ROJORHI_INTERNAL_ASSERT(support != offered.end(), "a prepared upscaler's kind is listed");
            record->minInputContent = core::smallestContent(record->input, record->output, 1.0f / support->minInputScale);
        }
        const UpscalerKind kind = record->kind;
        const Upscaler upscaler = impl.core.pool<Upscaler>().allocate(std::move(*record));
        if (upscaler.bits == 0)
        {
            return std::unexpected(core::tableFull("upscaler", impl.core.pool<Upscaler>().capacity()));
        }
        core::noteUpscalerCreated(kind);
        return upscaler;
    }

    uint64_t Device::completedValue(Fence fence) noexcept
    {
        // Null has no native fence: raising by zero leaves the record's completed value, read through the pin.
        core::DeviceCore& core = DeviceImpl::of(*this).core;
        const core::FencePin pin = core::admitQuery(core, fence);
        return pin ? core::closeQuery(core, pin, fence, 0) : 0;
    }

    bool Device::wait(FenceValue value, uint64_t timeoutNs) noexcept
    {
        // Work completes during Queue::submit, so a value not reached now is never reached by waiting.
        return core::admitWait(DeviceImpl::of(*this).core, value, timeoutNs).reached;
    }

    void Device::destroy(Fence fence) noexcept
    {
        core::destroyFence(DeviceImpl::of(*this).core, fence);
    }

    void Device::destroy(Upscaler upscaler) noexcept
    {
        DeviceImpl::of(*this).core.destroy(upscaler);
    }

    Extent2D Device::minInputContent(Upscaler upscaler) const noexcept
    {
        return core::minInputContent(DeviceImpl::of(*this).core, upscaler);
    }

    void Device::destroy(ViewIndex view) noexcept
    {
        core::destroyView(DeviceImpl::of(*this).core, view);
    }

    void Device::destroy(SamplerIndex sampler) noexcept
    {
        core::destroySampler(DeviceImpl::of(*this).core, sampler);
    }

    Result<Swapchain> Device::createSwapchain(const SwapchainDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        if (Result<void> checked = core::checkWindowSystem(desc, "Null"); !checked)
        {
            return std::unexpected(std::move(checked.error()));
        }
        // A Null swapchain reads nothing from its surface: the core only compares it with the surfaces of live swapchains.
        auto swapchain = std::make_unique<SwapchainImpl>();
        core::DeviceCounts::add(impl.core.counts().cpuAllocations);
        swapchain->core = core::prepareSwapchain(impl.core, desc, kNullSurfaceExtent);
        impl.core.addSwapchain(swapchain->core);
        SwapchainImpl* raw = swapchain.get();
        std::lock_guard lock(impl.swapchainMutex);
        impl.swapchains.push_back(std::move(swapchain));
        return SwapchainImpl::wrap(raw);
    }

    void Swapchain::resize(Extent2D extent) noexcept
    {
        core::resizeSwapchain(SwapchainImpl::of(*this).core, extent);
    }

    Texture Swapchain::acquire() noexcept
    {
        // No native object: the texture's payload is null.
        return core::acquireImage(SwapchainImpl::of(*this).core, nullptr);
    }

    void Device::destroy(Swapchain swapchain) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        SwapchainImpl& target = SwapchainImpl::of(swapchain);
        core::destroySwapchain(impl.core, target.core);
        // The memory lives until the frame slot is reused, as a deferred resource's does. The frame is read under the lock
        // so a slot reuse cannot slip between reading it and filing the entry.
        std::lock_guard lock(impl.swapchainMutex);
        const auto found = std::find_if(impl.swapchains.begin(), impl.swapchains.end(), [&](const auto& live) { return live.get() == &target; });
        ROJORHI_INTERNAL_ASSERT(found != impl.swapchains.end(), "a swapchain that passed the device check is not in the device's list");
        impl.retiredSwapchains[impl.core.releaseFrame() % impl.core.framesInFlight()].push_back(std::move(*found));
        impl.swapchains.erase(found);
    }
} // namespace rojoRHI

namespace rojoRHI {
    namespace core {
        DecodedAddr decodeAddr(DeviceCore&, Addr addr)
        {
            // The Null encoding is the address itself, so the decode needs no per-device state.
            return DecodedAddr{ addr.lo, addr.hi };
        }
    } // namespace core

    Addr operator+(Addr base, uint64_t offset) noexcept
    {
        // The Null encoding keeps the byte offset in `hi`; the offset is checked alone first so the sum cannot wrap.
        core::checkAddrOffset(offset, kNullMaxAddrOffset);
        const uint64_t sum = static_cast<uint64_t>(base.hi) + offset;
        core::checkAddrOffset(sum, kNullMaxAddrOffset);
        return Addr{ base.lo, static_cast<uint32_t>(sum) };
    }
} // namespace rojoRHI

namespace rojoRHI {
    QueueImpl& QueueImpl::of(Queue queue)
    {
        core::checkObject(queue.m_impl, "Queue");
        return *queue.m_impl;
    }

    Queue QueueImpl::wrap(QueueImpl* impl)
    {
        Queue queue;
        queue.m_impl = impl;
        return queue;
    }

    void Queue::submit(std::span<const CommandList> lists, std::span<const FenceValue> wait, std::span<const FenceValue> signal) noexcept
    {
        const QueueImpl& queue = QueueImpl::of(*this);
        core::DeviceCore& core = queue.device->core;
        core::submitLists(core, queue.type, lists);
        {
            // A validating device judges the submission under its tracker's lock, held until the signals are published, so a
            // submission on another queue sees the tracker state, the fence values and their clocks move together.
            const core::TrackerLock tracked = core::lockTracker(core);
            core::checkSubmit(core, wait, signal);
            core::replayLists(core, queue.type, lists, wait, signal, tracked);
            // Every submission counts as one native submission, as a native queue commits one per call.
            core::DeviceCounts::add(core.counts().nativeSubmitCalls);
            // The Null queue executes nothing, so every signal is reached before the call returns.
            core::recordSignals(core, signal, core::SignalCompletion::Immediate);
        }
        // The objects the lists name stay counted until replay has read them; the counts go outside the tracker's lock.
        core::releaseSubmitted(lists);
    }

    void Queue::present(Swapchain swapchain) noexcept
    {
        const QueueImpl& queue = QueueImpl::of(*this);
        core::presentImage(queue.device->core, queue.type, SwapchainImpl::of(swapchain).core);
        // The Null backend displays nothing, so the present completes during the call; it counts as one native present.
        core::DeviceCounts::add(queue.device->core.counts().nativeSubmitCalls);
    }

    void Queue::mapTiles(std::span<const TileMapping> mappings) noexcept
    {
        const QueueImpl& queue = QueueImpl::of(*this);
        core::mapTiles(queue.device->core, queue.type, mappings);
        // Every call counts as one native mapping update, as a native queue takes the whole list in one call.
        core::DeviceCounts::add(queue.device->core.counts().nativeSubmitCalls);
    }
} // namespace rojoRHI
