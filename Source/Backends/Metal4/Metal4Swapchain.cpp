//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Swapchain.cpp
/// @brief Implements the Metal 4 public swapchain entries on a `CAMetalLayer`, the handle of `Metal4Device.h`, and the device's presentation state.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Presentation.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Swapchains.h"
#include "Metal4Device.h"
#include "Metal4Resources.h"

#include <CoreGraphics/CoreGraphics.h>
#include <Foundation/Foundation.hpp>
#include <Metal/Metal.hpp>
#include <QuartzCore/QuartzCore.hpp>
#include <TargetConditionals.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory>
#include <mutex>
#include <objc/message.h>
#include <objc/runtime.h>
#include <string_view>
#include <utility>
#include <vector>

namespace rojoRHI {
    namespace {
        // Chapter 11's one second; `nextDrawable` keeps Core Animation's own one-second timeout on top of it.
        constexpr std::chrono::seconds kAcquireDeadline{ 1 };

        // A refusal that counts no creation and leaves the layer alone. Registering checks VU-rojo-present-0006: the surface of a
        // live swapchain is misuse, not a refusal.
        Result<Swapchain> refuseSwapchain(DeviceImpl& impl, core::SwapchainCore& state, std::string message)
        {
            impl.core.addSwapchain(state);
            impl.core.removeSwapchain(state);
            return std::unexpected(Error{ ErrorCategory::Unsupported, std::move(message) });
        }

        // Null for a value that is no enumerator.
        CFStringRef colorSpaceName(ColorSpace colorSpace)
        {
            switch (colorSpace)
            {
            case ColorSpace::SRGB: return kCGColorSpaceSRGB;
            case ColorSpace::ExtendedLinear: return kCGColorSpaceExtendedLinearSRGB;
            case ColorSpace::HDR10: return kCGColorSpaceITUR_2100_PQ;
            }
            return nullptr;
        }

#if !TARGET_OS_OSX
        std::string_view presentModeName(PresentMode mode)
        {
            switch (mode)
            {
            case PresentMode::Fifo: return "Fifo";
            case PresentMode::Mailbox: return "Mailbox";
            case PresentMode::Immediate: return "Immediate";
            }
            return "unknown";
        }
#endif

        // metal-cpp does not wrap `wantsExtendedDynamicRangeContent`, so it is set through the Objective-C runtime.
        void setWantsExtendedDynamicRange(CA::MetalLayer* layer, bool wants)
        {
            static const SEL selector = sel_registerName("setWantsExtendedDynamicRangeContent:");
            using Setter = void (*)(const void*, SEL, BOOL);
            reinterpret_cast<Setter>(&objc_msgSend)(layer, selector, wants ? YES : NO);
        }

        // The caller holds an autorelease pool and keeps its reference to `colorSpace`.
        void configureLayer(CA::MetalLayer* layer, MTL::Device* device, CGColorSpaceRef colorSpace, const SwapchainDesc& desc)
        {
            layer->setDevice(device);
            layer->setPixelFormat(metal4::pixelFormat(desc.format));
            layer->setColorspace(colorSpace);
            // A display without EDR tone-maps the extended spaces, so every space is accepted on every Mac.
            setWantsExtendedDynamicRange(layer, desc.colorSpace != ColorSpace::SRGB);
            layer->setMaximumDrawableCount(desc.imageCount);
#if TARGET_OS_OSX
            layer->setDisplaySyncEnabled(desc.mode == PresentMode::Fifo);
#endif
            layer->setFramebufferOnly(true);
            // Without the timeout, nextDrawable could block for as long as every drawable is held.
            layer->setAllowsNextDrawableTimeout(true);
        }

        Extent2D wholePixels(CGSize size)
        {
            return { static_cast<uint32_t>(std::lround(size.width)), static_cast<uint32_t>(std::lround(size.height)) };
        }

        DeviceImpl& deviceOf(const SwapchainImpl& swapchain)
        {
            return *static_cast<DeviceImpl*>(swapchain.core.device->retireHooks().context);
        }

        // A count already below the limit is read without the lock.
        bool waitForLatency(metal4::PresentLatency& latency, uint32_t maxLatency, std::chrono::steady_clock::time_point deadline)
        {
            const auto below = [&] { return latency.count.load(std::memory_order_acquire) < maxLatency; };
            if (below())
            {
                return true;
            }
            std::unique_lock lock(latency.mutex);
            return latency.presented.wait_until(lock, deadline, below);
        }

        // Each `nextDrawable` is one native host call. A drawable of another extent, queued across a resize, goes back
        // to the layer unpresented.
        CA::MetalDrawable* nextDrawable(DeviceImpl& device, CA::MetalLayer* layer, Extent2D extent, std::chrono::steady_clock::time_point deadline)
        {
            for (;;)
            {
                // Each attempt drains its own pool, so a drawable left unretained is released before the next is asked for.
                const metal4::AutoreleasePool pool;
                CA::MetalDrawable* drawable = layer->nextDrawable();
                core::DeviceCounts::add(device.core.counts().nativeHostCalls);
                if (drawable == nullptr)
                {
                    return nullptr;
                }
                const MTL::Texture* texture = drawable->texture();
                if (texture->width() == extent.width && texture->height() == extent.height)
                {
                    return drawable->retain();
                }
                if (std::chrono::steady_clock::now() >= deadline)
                {
                    return nullptr;
                }
            }
        }

        // The count changes under the mutex, so a waiter cannot miss the notification.
        // Called from Metal's presented handler, so `noexcept`.
        void lowerPending(metal4::PresentLatency& latency) noexcept
        {
            {
                std::lock_guard lock(latency.mutex);
                latency.count.fetch_sub(1, std::memory_order_release);
            }
            latency.presented.notify_all();
        }
    } // namespace

    namespace metal4 {
        bool isMetalLayer(const void* surface)
        {
            if (surface == nullptr)
            {
                return false;
            }
            static const SEL selector = sel_registerName("isKindOfClass:");
            static const Class layerClass = objc_lookUpClass("CAMetalLayer");
            const AutoreleasePool pool;
            using KindOf = BOOL (*)(const void*, SEL, Class);
            return reinterpret_cast<KindOf>(&objc_msgSend)(surface, selector, layerClass) != NO;
        }

        void presentSwapchain(QueueImpl& queue, SwapchainImpl& swapchain)
        {
            DeviceImpl& device = *queue.device;
            // The core checks the call and releases the image's texture, deferred, so committed work still holds it.
            core::presentImage(device.core, queue.type, swapchain.core);
            const AutoreleasePool pool;
            // With no submission since the acquire, the queue's wait for the drawable is issued here, before its signal.
            flushPresentation(queue);
            CA::MetalDrawable* drawable = std::exchange(swapchain.native.drawable, nullptr);
            queue.native->signalDrawable(drawable);
            core::DeviceCounts::add(device.core.counts().nativeSubmitCalls);
            // The handler shares the counter, so it may run after the swapchain is freed.
            std::shared_ptr<PresentLatency> latency = swapchain.native.latency;
            latency->count.fetch_add(1, std::memory_order_relaxed);
            drawable->addPresentedHandler(MTL::DrawablePresentedHandlerFunction([latency](MTL::Drawable*) noexcept { lowerPending(*latency); }));
            drawable->present();
            core::DeviceCounts::add(device.core.counts().nativeHostCalls);
            drawable->release();
        }
    } // namespace metal4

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

    Result<Swapchain> Device::createSwapchain(const SwapchainDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        if (Result<void> checked = core::checkWindowSystem(desc, "Metal 4"); !checked)
        {
            return std::unexpected(std::move(checked.error()));
        }
        // The core checks the surface before anything reads it as a layer; the extent comes from the layer afterwards.
        // The core admits RGBA8Unorm for SRGB, but Apple's CAMetalLayer.pixelFormat page does not list it for a layer, so no
        // creation of it is attempted and `nativeCreateCalls` counts none. iOS has no display-sync control, so modes other
        // than Fifo are refused the same way. HDR10 is refused there too: its format is RGB10A2Unorm, and Apple names
        // 16-bit float and 10-bit BGRA buffers for extended range on iOS (WWDC22, session 10113), not that format.
#if TARGET_OS_OSX
        constexpr bool modeListed = true;
        constexpr bool colorSpaceListed = true;
#else
        const bool modeListed = desc.mode == PresentMode::Fifo;
        const bool colorSpaceListed = desc.colorSpace != ColorSpace::HDR10;
#endif
        const bool listed = desc.format != Format::RGBA8Unorm && modeListed && colorSpaceListed;
        core::SwapchainCore state = core::prepareSwapchain(impl.core, desc, {}, listed);
        if (desc.format == Format::RGBA8Unorm)
        {
            return refuseSwapchain(
                impl, state, "Apple does not list RGBA8Unorm among a CAMetalLayer's formats; state Capabilities::sdrSwapchainFormat, BGRA8Unorm"
            );
        }
#if !TARGET_OS_OSX
        if (!modeListed)
        {
            return refuseSwapchain(
                impl,
                state,
                std::format("PresentMode::{} is unavailable on iOS, which has no display-sync control; use PresentMode::Fifo", presentModeName(desc.mode))
            );
        }
        if (!colorSpaceListed)
        {
            return refuseSwapchain(
                impl,
                state,
                "ColorSpace::HDR10 is unavailable on iOS, where Apple does not document RGB10A2Unorm, its format, for a CAMetalLayer; use ColorSpace::SRGB or "
                "ColorSpace::ExtendedLinear"
            );
        }
#endif
        const metal4::AutoreleasePool pool;
        // A color space Core Graphics cannot make fails the creation before the core's state or the layer changes, and before
        // the swapchain is allocated. The core's check has already counted the creation in `nativeCreateCalls`, which stays:
        // only a value that is no enumerator is expected here.
        const CFStringRef name = colorSpaceName(desc.colorSpace);
        CGColorSpaceRef colorSpace = name != nullptr ? CGColorSpaceCreateWithName(name) : nullptr;
        if (colorSpace == nullptr)
        {
            return std::unexpected(
                Error{ ErrorCategory::Unsupported, std::format("Core Graphics made no color space for ColorSpace {}", static_cast<int>(desc.colorSpace)) }
            );
        }
        auto swapchain = std::make_unique<SwapchainImpl>();
        core::DeviceCounts::add(impl.core.counts().cpuAllocations);
        swapchain->core = std::move(state);
        // The surface's uniqueness (VU-rojo-present-0006) is checked before the layer of another swapchain could change.
        impl.core.addSwapchain(swapchain->core);
        CA::MetalLayer* layer = static_cast<CA::MetalLayer*>(desc.nativeSurface);
        configureLayer(layer, impl.device, colorSpace, desc);
        CGColorSpaceRelease(colorSpace);
        swapchain->core.extent = wholePixels(layer->drawableSize());
        swapchain->native.layer = layer->retain();
        swapchain->native.latency = std::make_shared<metal4::PresentLatency>();
        // The layer vends its set once it has a device; the graphics queue holds it while the swapchain lives.
        if (MTL::ResidencySet* set = layer->residencySet(); set != nullptr)
        {
            swapchain->native.residencySet = set->retain();
        }
        else
        {
            ROJORHI_LOG_WARN("the layer of swapchain \"{}\" vends no residency set; its drawables rely on Metal's own residency", swapchain->core.label);
        }
        SwapchainImpl* raw = swapchain.get();
        metal4::fileSwapchain(impl.presentation, std::move(swapchain));
        return SwapchainImpl::wrap(raw);
    }

    void Swapchain::resize(Extent2D extent) noexcept
    {
        SwapchainImpl& impl = SwapchainImpl::of(*this);
        core::resizeSwapchain(impl.core, extent);
        if (!core::hasSwapchainImages(impl.core))
        {
            return;
        }
        DeviceImpl& device = deviceOf(impl);
        // Freeing the layer's queued drawables of the old size inside `setDrawableSize` leaves an autoreleased device behind,
        // which this pool collects on the caller's thread.
        const metal4::AutoreleasePool pool;
        // Every list that used the images was submitted before the last ended frame's event was signalled on the graphics
        // queue, so once the event reaches that frame no work references them. Before the first frame there is none.
        if (const uint64_t frame = device.core.frameNumber(); frame != 0)
        {
            metal4::waitUntilSignaled(device.frameEvent, frame, "the frame event of device", device.core.label());
            core::DeviceCounts::add(device.core.counts().nativeHostCalls);
        }
        impl.native.layer->setDrawableSize(CGSize{ static_cast<CGFloat>(extent.width), static_cast<CGFloat>(extent.height) });
    }

    Texture Swapchain::acquire() noexcept
    {
        SwapchainImpl& impl = SwapchainImpl::of(*this);
        core::checkAcquireImage(impl.core);
        if (!core::hasSwapchainImages(impl.core))
        {
            return {};
        }
        // One deadline bounds the latency wait and the search for a drawable of the swapchain's extent; a null result
        // changes no state.
        const auto deadline = std::chrono::steady_clock::now() + kAcquireDeadline;
        if (!waitForLatency(*impl.native.latency, impl.core.maxLatency, deadline))
        {
            return {};
        }
        DeviceImpl& device = deviceOf(impl);
        CA::MetalDrawable* drawable = nextDrawable(device, impl.native.layer, impl.core.extent, deadline);
        if (drawable == nullptr)
        {
            return {};
        }
        const metal4::AutoreleasePool pool;
        // The image's record holds the drawable's texture until it retires through the frame, since committed work does not
        // retain it; the swapchain holds the drawable until present.
        const Texture image = core::acquireImage(impl.core, drawable->texture()->retain());
        impl.native.drawable = drawable;
        metal4::fileDrawable(device.presentation, drawable);
        return image;
    }

    void Device::destroy(Swapchain swapchain) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        SwapchainImpl& target = SwapchainImpl::of(swapchain);
        core::destroySwapchain(impl.core, target.core);
        // The swapchain and its layer outlive the call until its frame slot is reused, as the native objects of a deferred
        // resource do; freeing it then queues the detach of the layer's set for the graphics queue.
        metal4::retireSwapchain(impl, target);
    }
} // namespace rojoRHI

namespace rojoRHI::metal4 {
    namespace {
        // The caller holds `presentation.mutex` and an autorelease pool; `calls` may be null.
        void applyChanges(Presentation& presentation, MTL4::CommandQueue* queue, std::atomic<uint64_t>* calls)
        {
            for (const ResidencySetChange& change : presentation.changes)
            {
                auto found = std::find_if(presentation.attachments.begin(), presentation.attachments.end(), [&](const ResidencySetAttachment& held) {
                    return held.set == change.set;
                });
                if (change.attach)
                {
                    if (found == presentation.attachments.end())
                    {
                        presentation.attachments.push_back(ResidencySetAttachment{ change.set, 0 });
                        found = presentation.attachments.end() - 1;
                    }
                    if (found->count++ == 0)
                    {
                        queue->addResidencySet(change.set);
                        if (calls != nullptr)
                        {
                            core::DeviceCounts::add(*calls);
                        }
                    }
                }
                else
                {
                    ROJORHI_INTERNAL_ASSERT(
                        found != presentation.attachments.end() && found->count > 0, "a residency set is detached more often than it was attached"
                    );
                    if (--found->count == 0)
                    {
                        queue->removeResidencySet(change.set);
                        if (calls != nullptr)
                        {
                            core::DeviceCounts::add(*calls);
                        }
                        presentation.attachments.erase(found);
                    }
                }
                change.set->release();
            }
            presentation.changes.clear();
            presentation.pending.store(false, std::memory_order_relaxed);
        }

        // The detach of the layer's set takes over the swapchain's reference to it. The caller holds an autorelease
        // pool and not `presentation.mutex`.
        void freeSwapchain(Presentation& presentation, SwapchainImpl& swapchain)
        {
            SwapchainNative& native = swapchain.native;
            if (native.drawable != nullptr)
            {
                // Released unpresented, the drawable goes back to the layer. It was unfiled when the swapchain was destroyed,
                // so a queue wait for it was issued in a frame no later than the destroying one, which has finished.
                native.drawable->release();
                native.drawable = nullptr;
            }
            if (native.residencySet != nullptr)
            {
                std::lock_guard lock(presentation.mutex);
                presentation.changes.push_back(ResidencySetChange{ native.residencySet, false });
                presentation.pending.store(true, std::memory_order_release);
                native.residencySet = nullptr;
            }
            if (native.layer != nullptr)
            {
                native.layer->release();
                native.layer = nullptr;
            }
        }
    } // namespace

    void fileSwapchain(Presentation& presentation, std::unique_ptr<SwapchainImpl> swapchain)
    {
        std::lock_guard lock(presentation.mutex);
        if (MTL::ResidencySet* set = swapchain->native.residencySet; set != nullptr)
        {
            presentation.changes.push_back(ResidencySetChange{ set->retain(), true });
            presentation.pending.store(true, std::memory_order_release);
        }
        presentation.swapchains.push_back(std::move(swapchain));
    }

    void retireSwapchain(DeviceImpl& impl, SwapchainImpl& swapchain)
    {
        Presentation& presentation = impl.presentation;
        const AutoreleasePool pool;
        // The frame is read under the lock so a slot reuse cannot slip between reading it and filing the entry.
        std::lock_guard lock(presentation.mutex);
        const auto found =
            std::find_if(presentation.swapchains.begin(), presentation.swapchains.end(), [&](const auto& live) { return live.get() == &swapchain; });
        ROJORHI_INTERNAL_ASSERT(found != presentation.swapchains.end(), "a swapchain that passed the device check is not in the device's list");
        // A drawable still filed has seen no graphics submission since its acquire. It will never be written or presented, so
        // no queue waits for it; the swapchain keeps its own reference until it is freed.
        if (MTL::Drawable* drawable = swapchain.native.drawable; drawable != nullptr)
        {
            const auto filed = std::find(presentation.drawables.begin(), presentation.drawables.end(), drawable);
            if (filed != presentation.drawables.end())
            {
                (*filed)->release();
                presentation.drawables.erase(filed);
            }
        }
        presentation.retiredSwapchains[impl.core.releaseFrame() % impl.core.framesInFlight()].push_back(std::move(*found));
        presentation.swapchains.erase(found);
    }

    void fileDrawable(Presentation& presentation, MTL::Drawable* drawable)
    {
        std::lock_guard lock(presentation.mutex);
        presentation.drawables.push_back(drawable->retain());
        presentation.pending.store(true, std::memory_order_release);
    }

    void flushPresentation(QueueImpl& queue)
    {
        if (queue.type != QueueType::Graphics)
        {
            return;
        }
        Presentation& presentation = queue.device->presentation;
        if (!presentation.pending.load(std::memory_order_acquire))
        {
            return;
        }
        std::atomic<uint64_t>& calls = queue.device->core.counts().nativeSubmitCalls;
        const AutoreleasePool pool;
        std::lock_guard lock(presentation.mutex);
        // The waits and the changes are applied in one locked section, so nothing filed meanwhile is left behind when
        // `pending` is cleared.
        for (MTL::Drawable* drawable : presentation.drawables)
        {
            queue.native->wait(drawable);
            core::DeviceCounts::add(calls);
            // The swapchain still holds the drawable. A filed drawable's swapchain is live, so it is freed no earlier than the
            // reuse of a frame slot that comes after this one, and that reuse waits for the frame.
            drawable->release();
        }
        presentation.drawables.clear();
        applyChanges(presentation, queue.native, &calls);
    }

    void freeSlotSwapchains(DeviceImpl& impl, uint32_t slot)
    {
        Presentation& presentation = impl.presentation;
        std::vector<std::unique_ptr<SwapchainImpl>> freed;
        {
            std::lock_guard lock(presentation.mutex);
            freed.swap(presentation.retiredSwapchains[slot]);
        }
        if (freed.empty())
        {
            return;
        }
        // A swapchain is no pool record, so the core's retire loop cannot see it: this is the one place that does.
        core::DeviceCounts::add(impl.core.counts().deferredRetired, freed.size());
        core::DeviceCounts::add(impl.core.counts().nativeCreateCalls, freed.size());
        const AutoreleasePool pool;
        for (const std::unique_ptr<SwapchainImpl>& swapchain : freed)
        {
            freeSwapchain(presentation, *swapchain);
        }
        freed.clear();
    }

    void releaseSwapchains(DeviceImpl& impl)
    {
        Presentation& presentation = impl.presentation;
        const AutoreleasePool pool;
        std::vector<std::unique_ptr<SwapchainImpl>> freed;
        {
            std::lock_guard lock(presentation.mutex);
            // The queues are drained, so no wait for a filed drawable is issued any more.
            for (MTL::Drawable* drawable : presentation.drawables)
            {
                drawable->release();
            }
            presentation.drawables.clear();
            freed = std::move(presentation.swapchains);
            presentation.swapchains.clear();
            for (std::vector<std::unique_ptr<SwapchainImpl>>& retired : presentation.retiredSwapchains)
            {
                std::move(retired.begin(), retired.end(), std::back_inserter(freed));
                retired.clear();
            }
        }
        for (const std::unique_ptr<SwapchainImpl>& swapchain : freed)
        {
            freeSwapchain(presentation, *swapchain);
        }
        freed.clear();
        // The queues are drained, so the graphics queue takes the queued changes now; device destruction counts nothing.
        std::lock_guard lock(presentation.mutex);
        applyChanges(presentation, impl.queues[static_cast<size_t>(QueueType::Graphics)].native, nullptr);
        ROJORHI_INTERNAL_ASSERT(presentation.attachments.empty(), "a residency set is still attached after every swapchain was freed");
    }

    uint32_t attachmentCount(Presentation& presentation, const MTL::ResidencySet* set)
    {
        std::lock_guard lock(presentation.mutex);
        const auto found =
            std::find_if(presentation.attachments.begin(), presentation.attachments.end(), [&](const ResidencySetAttachment& held) { return held.set == set; });
        return found != presentation.attachments.end() ? found->count : 0;
    }
} // namespace rojoRHI::metal4
