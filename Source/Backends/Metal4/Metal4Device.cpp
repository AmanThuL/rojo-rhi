//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Device.cpp
/// @brief Implements device creation, the public device entries and the shared helpers of the Metal 4 backend, and programmatic GPU capture.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Device.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Memory.h"
#include "Core/Swapchains.h"
#include "Metal4Pipelines.h"
#include "Metal4Presentation.h"
#include "Metal4Recording.h"
#include "Metal4Resources.h"

#include <Foundation/Foundation.hpp>
#include <Metal/Metal.hpp>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <objc/runtime.h>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace rojoRHI {
    namespace {
        constexpr std::array<std::string_view, 3> kQueueLabels = { "rojorhi.queue.graphics", "rojorhi.queue.compute", "rojorhi.queue.copy" };

        // The graphics queue signals the frame event with the number of each frame it ends.
        void waitFrame(void* context, uint64_t frame)
        {
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            metal4::waitUntilSignaled(impl.frameEvent, frame, "the frame event of device", impl.core.label());
            core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
        }

        // A last empty commit, waited for by `metal4::commitAndWait`, makes Metal's completion work let go of what it
        // held, so an allocator released afterwards is released here, not on Metal's notification thread, which holds
        // no autorelease pool. Fatal in every build when Metal makes no event, allocator or command buffer: the
        // device's objects cannot be released while the queue may still use them. The empty commit is the one uncounted
        // native commit no `Queue::submit` makes.
        void drainQueue(MTL::Device* device, MTL4::CommandQueue* queue, std::string_view label)
        {
            MTL::SharedEvent* drained = device->newSharedEvent();
            if (drained == nullptr)
            {
                ROJORHI_LOG_FATAL("Metal made no event to drain queue \"{}\" at device destruction", label);
                std::abort();
            }
            queue->signalEvent(drained, 1);
            metal4::waitUntilSignaled(drained, 1, "the drain event of queue", label);
            drained->release();
            MTL4::CommandAllocator* allocator = device->newCommandAllocator();
            MTL4::CommandBuffer* last = device->newCommandBuffer();
            if (allocator == nullptr || last == nullptr)
            {
                ROJORHI_LOG_FATAL("Metal made no command buffer to drain queue \"{}\" at device destruction", label);
                std::abort();
            }
            last->beginCommandBuffer(allocator);
            last->setLabel(metal4::makeString("rojorhi.drain"));
            last->endCommandBuffer();
            const std::array<const MTL4::CommandBuffer*, 1> buffers{ last };
            const std::string error = metal4::commitAndWait(queue, buffers, label);
            if (!error.empty())
            {
                ROJORHI_LOG_WARN("the drain commit on queue \"{}\" reported: {}", label, error);
            }
            last->release();
            allocator->release();
        }

        // The frame wait before it has proven the slot's work complete, the compute and copy work included, which the
        // frame's graphics work joins.
        void reuseSlot(void* context, uint32_t slot)
        {
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            {
                ListPool& pool = impl.listPools[slot];
                std::lock_guard lock(pool.mutex);
                // Freeing an encoder may autorelease; the hook runs on the caller's thread, whose pools RojoRHI does not fill.
                const metal4::AutoreleasePool autorelease;
                for (size_t i = 0; i < pool.used; ++i)
                {
                    pool.lists[i]->encoders.releaseEnded();
                    pool.lists[i]->state.allocator->reset();
                    core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
                }
                pool.used = 0;
            }
            metal4::freeSlotSwapchains(impl, slot);
            impl.timestamps.reuse(slot, impl.core.counts());
            metal4::releasePassedFences(impl);
        }

        // The caller holds an autorelease pool.
        MTL::Buffer* newIdTable(MTL::Device* device, uint64_t entries, std::string_view label)
        {
            MTL::Buffer* table = device->newBuffer(entries * sizeof(MTL::ResourceID), MTL::ResourceStorageModeShared | MTL::ResourceCPUCacheModeDefaultCache);
            if (table != nullptr)
            {
                table->setLabel(metal4::makeString(label));
            }
            return table;
        }

        // The caller holds an autorelease pool, and no queue holds work that uses them.
        void releaseNative(DeviceImpl& impl)
        {
            metal4::releaseRetiringFences(impl);
            if (impl.zeroRecord != nullptr)
            {
                impl.residency.remove(impl.zeroRecord);
                impl.zeroRecord->release();
                impl.zeroRecord = nullptr;
            }
            if (impl.samplerTable != nullptr)
            {
                impl.residency.remove(impl.samplerTable);
                impl.samplerTable->release();
                impl.samplerTable = nullptr;
            }
            if (impl.viewTable != nullptr)
            {
                impl.residency.remove(impl.viewTable);
                impl.viewTable->release();
                impl.viewTable = nullptr;
            }
            if (impl.frameEvent != nullptr)
            {
                impl.frameEvent->release();
                impl.frameEvent = nullptr;
            }
            if (impl.residencyAttached)
            {
                impl.residency.detach(impl.stager.queue());
                for (QueueImpl& queue : impl.queues)
                {
                    impl.residency.detach(queue.native);
                }
                impl.residencyAttached = false;
            }
            impl.stager.release();
            impl.residency.release();
            impl.depthStencils.release(impl.core.counts());
            impl.kernels.release();
            if (impl.kernelCompiler != nullptr)
            {
                impl.kernelCompiler->release();
                impl.kernelCompiler = nullptr;
            }
            if (impl.compiler != nullptr)
            {
                impl.compiler->release();
                impl.compiler = nullptr;
            }
            impl.pipelineCache.release();
            for (size_t i = impl.queues.size(); i-- > 0;)
            {
                QueueImpl& queue = impl.queues[i];
                if (queue.carry != nullptr)
                {
                    queue.carry->release();
                    queue.carry = nullptr;
                }
                if (queue.progress != nullptr)
                {
                    queue.progress->release();
                    queue.progress = nullptr;
                }
                if (queue.native != nullptr)
                {
                    queue.native->release();
                    queue.native = nullptr;
                }
            }
            if (impl.device != nullptr)
            {
                impl.device->release();
                impl.device = nullptr;
            }
        }

        // The caller holds an autorelease pool and releases what exists when this fails. As on the Null backend, the
        // device's own objects and the calls that create, drain and release them are not counted: the counters measure
        // frames and the objects a caller creates.
        Result<void> createNative(DeviceImpl& impl)
        {
            NS::Error* error = nullptr;
            for (size_t i = 0; i < impl.queues.size(); ++i)
            {
                MTL4::CommandQueueDescriptor* descriptor = MTL4::CommandQueueDescriptor::alloc()->init();
                descriptor->setLabel(metal4::makeString(kQueueLabels[i]));
                error = nullptr;
                impl.queues[i].native = impl.device->newMTL4CommandQueue(descriptor, &error);
                descriptor->release();
                if (impl.queues[i].native == nullptr)
                {
                    return std::unexpected(
                        Error{ ErrorCategory::DriverFailure, std::format("the queue {} was not created: {}", kQueueLabels[i], metal4::describe(error)) }
                    );
                }
                impl.queues[i].progress = impl.device->newSharedEvent();
                if (impl.queues[i].progress == nullptr)
                {
                    return std::unexpected(Error{ ErrorCategory::OutOfMemory, std::format("the progress event of queue {} was not created", kQueueLabels[i]) });
                }
                impl.queues[i].progress->setLabel(metal4::makeString(std::format("{}.progress", kQueueLabels[i])));
                if (static_cast<QueueType>(i) == QueueType::Graphics)
                {
                    impl.queues[i].carry = impl.device->newFence();
                    if (impl.queues[i].carry == nullptr)
                    {
                        return std::unexpected(
                            Error{ ErrorCategory::OutOfMemory, std::format("the carry fence of queue {} was not created", kQueueLabels[i]) }
                        );
                    }
                    impl.queues[i].carry->setLabel(metal4::makeString(std::format("{}.carry", kQueueLabels[i])));
                }
            }
            if (Result<void> created = impl.pipelineCache.create(impl.device, impl.core.recordsPipelines()); !created)
            {
                return created;
            }
            MTL4::CompilerDescriptor* compilerDescriptor = MTL4::CompilerDescriptor::alloc()->init();
            compilerDescriptor->setLabel(metal4::makeString("rojorhi.compiler"));
            // A device that records no pipeline has no serializer, and its compiler then leaves no `gpuarchiver-*`
            // directory in the user cache.
            if (MTL4::PipelineDataSetSerializer* serializer = impl.pipelineCache.serializer(); serializer != nullptr)
            {
                compilerDescriptor->setPipelineDataSetSerializer(serializer);
            }
            error = nullptr;
            impl.compiler = impl.device->newCompiler(compilerDescriptor, &error);
            compilerDescriptor->release();
            if (impl.compiler == nullptr)
            {
                return std::unexpected(Error{ ErrorCategory::DriverFailure, std::format("the compiler was not created: {}", metal4::describe(error)) });
            }
            MTL4::CompilerDescriptor* kernelDescriptor = MTL4::CompilerDescriptor::alloc()->init();
            kernelDescriptor->setLabel(metal4::makeString("rojorhi.compiler.kernels"));
            error = nullptr;
            impl.kernelCompiler = impl.device->newCompiler(kernelDescriptor, &error);
            kernelDescriptor->release();
            if (impl.kernelCompiler == nullptr)
            {
                return std::unexpected(Error{ ErrorCategory::DriverFailure, std::format("the kernel compiler was not created: {}", metal4::describe(error)) });
            }
            if (Result<void> created = impl.kernels.create(impl.device, impl.kernelCompiler); !created)
            {
                return created;
            }
            if (Result<void> created = impl.depthStencils.create(impl.device, impl.core.counts()); !created)
            {
                return created;
            }
            if (Result<void> created = impl.residency.create(impl.device); !created)
            {
                return created;
            }
            if (Result<void> created = impl.stager.create(impl.device); !created)
            {
                return created;
            }
            for (QueueImpl& queue : impl.queues)
            {
                impl.residency.attach(queue.native);
            }
            impl.residency.attach(impl.stager.queue());
            impl.residencyAttached = true;
            impl.frameEvent = impl.device->newSharedEvent();
            if (impl.frameEvent == nullptr)
            {
                return std::unexpected(Error{ ErrorCategory::OutOfMemory, "the frame event was not created" });
            }
            impl.frameEvent->setSignaledValue(0);
            impl.frameEvent->setLabel(metal4::makeString("rojorhi.frame"));
            const Capabilities& capabilities = impl.core.capabilities();
            impl.viewTable = newIdTable(impl.device, capabilities.maxViews, "rojorhi.viewTable");
            if (impl.viewTable == nullptr)
            {
                return std::unexpected(
                    Error{ ErrorCategory::OutOfMemory, std::format("no device memory for the view table of {} entries", capabilities.maxViews) }
                );
            }
            impl.residency.add(impl.viewTable);
            impl.samplerTable = newIdTable(impl.device, capabilities.maxSamplers, "rojorhi.samplerTable");
            if (impl.samplerTable == nullptr)
            {
                return std::unexpected(
                    Error{ ErrorCategory::OutOfMemory, std::format("no device memory for the sampler table of {} entries", capabilities.maxSamplers) }
                );
            }
            impl.residency.add(impl.samplerTable);
            impl.zeroRecord = impl.device->newBuffer(metal4::kZeroRecordBytes, MTL::ResourceStorageModeShared | MTL::ResourceCPUCacheModeDefaultCache);
            if (impl.zeroRecord == nullptr)
            {
                return std::unexpected(Error{ ErrorCategory::OutOfMemory, "no device memory for the zero draw record" });
            }
            std::memset(impl.zeroRecord->contents(), 0, metal4::kZeroRecordBytes);
            impl.zeroRecord->setLabel(metal4::makeString("rojorhi.zeroRecord"));
            impl.residency.add(impl.zeroRecord);
            // The set stays dirty: the first commit that needs it, a submission or a staged upload, makes the tables resident.
            return {};
        }

        void reportCapabilities(DeviceImpl& impl)
        {
            impl.adapterName = metal4::toStdString(impl.device->name());
            impl.floorName = metal4::floorName(impl.device);
            Capabilities& capabilities = impl.core.capabilities();
            capabilities.adapterName = impl.adapterName;
            capabilities.floorName = impl.floorName;
            capabilities.limits = metal4::metalLimits(impl.device);
            capabilities.maxViews = capabilities.limits.maxViews;
            capabilities.maxSamplers = capabilities.limits.maxSamplers;
            capabilities.uploadInDeviceMemory = true; // Unified memory.
            // Sparse resources are placement sparse resources with 64 KiB pages.
            capabilities.placementSparse = impl.device->supportsPlacementSparse();
            // Every GPU of the floor draws meshes, fills triangles as lines and samples timestamps.
            capabilities.meshTasks = true;
            capabilities.meshTasksIndirect = impl.device->supportsFamily(MTL::GPUFamilyApple9);
            capabilities.wireframe = true;
            // Every GPU of the floor writes from a vertex function, and a backend kernel reads a draw count.
            capabilities.vertexStageWrites = true;
            capabilities.indirectDrawCount = true;
            capabilities.float16 = true;
            capabilities.waveOps = true;             // Every GPU of the floor has the operations.
            capabilities.conservativeRaster = false; // Metal 4 has no conservative rasterization.
            capabilities.scopeTimings = true;
            capabilities.capture = metal4::captureSupported();
            capabilities.sdrSwapchainFormat = Format::BGRA8Unorm;
            capabilities.colorAttachmentRead = true;   // Programmable blending is in every GPU family from Apple2, below the floor.
            capabilities.memorylessAttachments = true; // Every GPU of the floor is an Apple family GPU.
            capabilities.linearSrgbResolve = true;     // Metal documents no rule; measured.
            capabilities.upscalers = metal4::metalUpscalers(impl.device, impl.upscalerSupport);
            capabilities.backend = Backend::Metal4;
            capabilities.backendName = "Metal 4";
            impl.core.setFormatTable(metal4::metalFormatTable(impl.device));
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
        const metal4::AutoreleasePool pool;
        // DeviceDesc::enableCapture implies debug markers (markers, below); a capture needs nothing else at creation.
        MTL::Device* device = MTL::CreateSystemDefaultDevice();
        if (device == nullptr)
        {
            return std::unexpected(Error{ ErrorCategory::Unsupported, "no Metal device" });
        }
        if (Result<void> floor = metal4::checkFloor(device); !floor)
        {
            device->release();
            return std::unexpected(std::move(floor.error()));
        }
        auto impl = std::make_unique<DeviceImpl>(desc);
        impl->device = device;
        impl->commandPools = metal4::commandsMayAutorelease(device);
        impl->markers = impl->core.marksScopes();
        impl->timestamps.create(device);
        reportCapabilities(*impl);
        impl->core.setSurfaceCheck(metal4::isMetalLayer);
        if (Result<void> created = createNative(*impl); !created)
        {
            releaseNative(*impl);
            return std::unexpected(std::move(created.error()));
        }
        // Files a crashed process left behind are removed first, on every creation, with or without a blob. The archive is
        // loaded once the compiler exists and before any pipeline is compiled; a refused blob is a warning.
        metal4::removeAbandonedFiles();
        impl->pipelineCache.load(impl->device, desc.pipelineCache);
        core::RetireHooks hooks;
        hooks.context = impl.get();
        hooks.frameSlot = reuseSlot;
        hooks.waitFrame = waitFrame;
        hooks.buffer = metal4::retireBuffer;
        hooks.heap = metal4::retireHeap;
        hooks.texture = metal4::retireTexture;
        hooks.view = metal4::retireView;
        hooks.sampler = metal4::retireSampler;
        hooks.fence = metal4::retireFence;
        hooks.pipeline = metal4::retirePipeline;
        hooks.shaderLibrary = metal4::retireShaderLibrary;
        hooks.scopeTimes = metal4::scopeTimes;
        hooks.upscaler = metal4::retireUpscaler;
        impl->core.setRetireHooks(hooks);
        impl->core.setArenaSource(metal4::createArenaPage);
        metal4::setMaxAddrOffset(impl->core.capabilities().limits.maxAddrOffset);
        impl->core.setCaptureAvailable(metal4::startCapture);
        return DeviceImpl::wrap(impl.release());
    }

    void destroyDevice(Device device) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(device);
        {
            const metal4::AutoreleasePool pool;
            // Every queue finishes its work before any object it may use is released, so the hooks of beginDestroy run on idle
            // queues; VU-rojo-device-0002, which beginDestroy checks, therefore fires after the drain. The drain is not counted.
            for (const QueueImpl& queue : impl.queues)
            {
                drainQueue(impl.device, queue.native, kQueueLabels[static_cast<size_t>(queue.type)]);
            }
            drainQueue(impl.device, impl.stager.queue(), "rojorhi.upload");
            impl.core.beginDestroy();
            // The lists' objects go before the device's, which they were created on.
            for (ListPool& listPool : impl.listPools)
            {
                for (const std::unique_ptr<CommandListImpl>& list : listPool.lists)
                {
                    list->encoders.release();
                    list->draw.release(impl.residency);
                    list->state.release();
                }
            }
            metal4::releaseSwapchains(impl);
            // The heaps go once no queue can still write a timestamp into them.
            impl.timestamps.release();
            releaseNative(impl);
        }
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
        DeviceImpl& impl = DeviceImpl::of(*this);
        // The core waits for the frame whose slot it reuses through the waitFrame hook, after its own checks.
        impl.core.beginFrame();
        // The warning for a timestamp heap Metal refused while recording, which recording could not emit.
        impl.timestamps.reportRefusal();
        // Once a counted draw's kernels have run, the lists of this frame on carry the dispatch stage of a barrier they owe at
        // their end through the carry fence, which those kernels do not wait on; every list of the earlier frames, which used
        // no fence, was submitted before them.
        QueueImpl& graphics = impl.queues[static_cast<size_t>(QueueType::Graphics)];
        if (!graphics.carryFenced.load(std::memory_order_relaxed) && graphics.kernelsRan.load(std::memory_order_relaxed))
        {
            graphics.carryFenced.store(true, std::memory_order_release);
        }
    }

    void Device::endFrame() noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        impl.core.endFrame();
        impl.queues[static_cast<size_t>(QueueType::Graphics)].native->signalEvent(impl.frameEvent, impl.core.frameNumber());
        core::DeviceCounts::add(impl.core.counts().nativeSubmitCalls);
    }

    Queue Device::queue(QueueType type) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const size_t index = static_cast<size_t>(type);
        ROJORHI_INTERNAL_ASSERT(index < impl.queues.size(), "a QueueType outside the enumerators has no queue");
        return QueueImpl::wrap(&impl.queues[index]);
    }

    Counters Device::counters() const noexcept
    {
        return DeviceImpl::of(*this).core.counters();
    }

    std::span<const ScopeTiming> Device::scopeTimings() noexcept
    {
        return DeviceImpl::of(*this).core.scopeTimings();
    }

    TileShape Device::tileShape(Texture texture) noexcept
    {
        return core::tileShape(DeviceImpl::of(*this).core, texture);
    }

    TileShape Device::tileShape(Buffer buffer) noexcept
    {
        return core::tileShape(DeviceImpl::of(*this).core, buffer);
    }
} // namespace rojoRHI

namespace rojoRHI::metal4 {
    bool commandsMayAutorelease(const MTL::Device* device)
    {
        const char* name = object_getClassName(reinterpret_cast<id>(const_cast<MTL::Device*>(device)));
        return name == nullptr || std::strncmp(name, "AGX", 3) != 0;
    }

    NS::String* makeString(std::string_view text)
    {
        const std::string owned(text);
        return NS::String::string(owned.c_str(), NS::UTF8StringEncoding);
    }

    std::string toStdString(NS::String* string)
    {
        if (string == nullptr)
        {
            return {};
        }
        const char* utf8 = string->utf8String();
        return utf8 != nullptr ? std::string(utf8) : std::string();
    }

    std::string describe(NS::Error* error)
    {
        if (error == nullptr)
        {
            return "no error description";
        }
        return std::format("{} ({} {})", toStdString(error->localizedDescription()), toStdString(error->domain()), error->code());
    }

    void waitUntilSignaled(MTL::SharedEvent* event, uint64_t value, std::string_view what, std::string_view label)
    {
        uint64_t waitedSeconds = 0;
        while (!event->waitUntilSignaledValue(value, kWaitSliceMilliseconds))
        {
            waitedSeconds += kWaitSliceMilliseconds / 1'000;
            if (!label.empty())
            {
                ROJORHI_LOG_WARN("still waiting after {} s for {} \"{}\" to reach {}", waitedSeconds, what, label, value);
                continue;
            }
            // `label()` autoreleases; the pool is opened only on this warning path.
            const AutoreleasePool pool;
            ROJORHI_LOG_WARN("still waiting after {} s for {} \"{}\" to reach {}", waitedSeconds, what, toStdString(event->label()), value);
        }
    }
} // namespace rojoRHI::metal4

namespace rojoRHI {
    namespace metal4 {
        bool captureSupported()
        {
            const AutoreleasePool pool;
            MTL::CaptureManager* manager = MTL::CaptureManager::sharedCaptureManager();
            return manager != nullptr && manager->supportsDestination(MTL::CaptureDestinationGPUTraceDocument);
        }

        Result<void> startCapture(std::string_view path)
        {
            if (!captureSupported())
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported, "this process cannot write a .gputrace document; relaunch it with MTL_CAPTURE_ENABLED=1" }
                );
            }
            const AutoreleasePool pool;
            MTL::CaptureManager* manager = MTL::CaptureManager::sharedCaptureManager();
            if (manager->isCapturing())
            {
                return std::unexpected(Error{ ErrorCategory::Unsupported, "another capture is in progress" });
            }

            // The capture's URL outlives this call's working directory, so it names the absolute path.
            std::error_code pathError;
            const std::filesystem::path absolute = std::filesystem::absolute(path, pathError);
            if (pathError)
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported, std::format("cannot resolve the capture path \"{}\": {}", path, pathError.message()) }
                );
            }

            MTL::Device* device = MTL::CreateSystemDefaultDevice();
            if (device == nullptr)
            {
                return std::unexpected(Error{ ErrorCategory::Unsupported, "there is no Metal device to capture" });
            }
            MTL::CaptureDescriptor* descriptor = MTL::CaptureDescriptor::alloc()->init();
            descriptor->setCaptureObject(device);
            descriptor->setDestination(MTL::CaptureDestinationGPUTraceDocument);
            descriptor->setOutputURL(NS::URL::fileURLWithPath(makeString(absolute.string())));

            NS::Error* error = nullptr;
            const bool started = manager->startCapture(descriptor, &error);
            const std::string reason = started ? std::string() : describe(error);
            descriptor->release();
            device->release();
            if (!started)
            {
                return std::unexpected(
                    Error{ ErrorCategory::DriverFailure, std::format("Metal refused the capture to \"{}\": {}", absolute.string(), reason) }
                );
            }
            return {};
        }
    } // namespace metal4

    Result<void> Device::beginCapture(std::string_view path) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        Result<void> started = core::beginCapture(impl.core, path);
        if (started.has_value())
        {
            core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
        }
        return started;
    }

    void Device::endCapture() noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::endCapture(impl.core);
        const metal4::AutoreleasePool pool;
        MTL::CaptureManager* manager = MTL::CaptureManager::sharedCaptureManager();
        // The manager is process-global: in Release, where VU-rojo-diag-0010 is unchecked, an unmatched call may stop another
        // device's capture, which the caller is responsible for avoiding.
        if (manager != nullptr && manager->isCapturing())
        {
            manager->stopCapture();
            core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
        }
    }
} // namespace rojoRHI
