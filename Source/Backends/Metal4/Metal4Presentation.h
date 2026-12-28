//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Presentation.h
/// @brief Declares the presentation state of a Metal 4 device, the native objects and present of a swapchain, and the MetalFX upscaler's state.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Records.h"

#include <Metal/Metal.hpp>
#include <QuartzCore/QuartzCore.hpp>
#include <TargetConditionals.h>
#if !TARGET_OS_SIMULATOR
#include <MetalFX/MetalFX.hpp>
#endif
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace rojoRHI {
    struct DeviceImpl;
    struct QueueImpl;
    struct SwapchainImpl;
} // namespace rojoRHI

namespace rojoRHI::metal4 {
    // Queued by a thread that is not the graphics queue's; the set's retained reference is released once the change is
    // applied.
    struct ResidencySetChange
    {
        MTL::ResidencySet* set = nullptr;
        bool attach = false;
    };

    // A new swapchain on a layer whose old swapchain has not retired attaches the set again, so the set stays on the
    // queue until the last of them detaches it.
    struct ResidencySetAttachment
    {
        const MTL::ResidencySet* set = nullptr;
        uint32_t count = 0; // Applied attaches less applied detaches.
    };

    // Swapchain creation, destruction and `Swapchain::acquire` are no queue calls, so what they need of the graphics
    // queue is queued here and applied by `flushPresentation`. `mutex` is a leaf, never held across a blocking call.
    struct Presentation
    {
        std::mutex mutex; // Guards every member but `pending`.
        // Set and cleared under `mutex`; read first without it, so a submission with nothing queued takes no lock.
        std::atomic<bool> pending = false;
        std::vector<ResidencySetChange> changes; // In the order they are applied.
        // Each with one retained reference, released once the queue's wait for it is issued or its swapchain is
        // destroyed.
        std::vector<MTL::Drawable*> drawables;
        std::vector<ResidencySetAttachment> attachments;
        std::vector<std::unique_ptr<SwapchainImpl>> swapchains;
        // Freed when that slot is reused, as a deferred resource is.
        std::array<std::vector<std::unique_ptr<SwapchainImpl>>, 3> retiredSwapchains;
    };

    void fileSwapchain(Presentation& presentation, std::unique_ptr<SwapchainImpl> swapchain);

    // Unfiles its drawable, so no queue waits for a drawable that is never presented.
    void retireSwapchain(DeviceImpl& impl, SwapchainImpl& swapchain);

    // With a reference of its own.
    void fileDrawable(Presentation& presentation, MTL::Drawable* drawable);

    // Waits for each filed drawable first, then applies the attaches and detaches. Any other queue, or a graphics queue
    // with nothing queued, returns after at most one atomic load and takes no lock.
    void flushPresentation(QueueImpl& queue);

    void freeSlotSwapchains(DeviceImpl& impl, uint32_t slot);

    // At device destruction, after the queues are drained; uncounted.
    void releaseSwapchains(DeviceImpl& impl);

    // A test seam.
    uint32_t attachmentCount(Presentation& presentation, const MTL::ResidencySet* set);
} // namespace rojoRHI::metal4

namespace rojoRHI {
    struct QueueImpl;
    struct SwapchainImpl;
} // namespace rojoRHI

namespace rojoRHI::metal4 {
    // Core Animation runs each presented handler on a thread of its own. The swapchain and its handlers share this
    // state, so a handler that runs after the swapchain is freed is safe.
    struct PresentLatency
    {
        std::atomic<uint32_t> count = 0;
        std::mutex mutex; // A leaf, never held across a native call.
        std::condition_variable presented;
    };

    // Each held as one retained reference until the swapchain is freed, at the retirement of the frame that destroyed
    // it or at device destruction.
    struct SwapchainNative
    {
        CA::MetalLayer* layer = nullptr;
        // Attached to the graphics queue while the swapchain lives; null when the layer vends none.
        MTL::ResidencySet* residencySet = nullptr;
        // Retained from `Swapchain::acquire` until `Queue::present`. A swapchain freed while it holds one releases it
        // unpresented.
        CA::MetalDrawable* drawable = nullptr;
        std::shared_ptr<PresentLatency> latency; // Shared with the presented handlers.
    };

    // Through `isKindOfClass:`; a pointer that is not an Objective-C object is undefined.
    bool isMetalLayer(const void* surface);

    // Issues the queue's pending drawable waits, then `signalDrawable`, then `present`.
    void presentSwapchain(QueueImpl& queue, SwapchainImpl& swapchain);
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    // Each pointer is one retained reference, released by `retireUpscaler`.
    struct UpscalerState
    {
#if !TARGET_OS_SIMULATOR
        MTL4FX::TemporalScaler* scaler = nullptr;
#endif
        MTL::Fence* fence = nullptr;  // Updated by an upscale's carrier encoder and by MetalFX's encoders.
        MTL::Texture* mask = nullptr; // Zeros of the input extent, bound when `UpscaleParams::reactive` is null; in the device set.
        Extent2D input = {};          // The content of an upscale that names none.
        // The smallest content extent in each axis whose scale to the output the scaler takes; a smaller content is raised to it.
        Extent2D minContent = {};
    };

    // MetalFX's content scales are output over input, so the input scale range inverts them. The span views `storage`.
    std::span<const UpscalerSupport> metalUpscalers(MTL::Device* device, std::array<UpscalerSupport, 1>& storage);

    // Releases inside an autorelease pool, after the mask leaves the device residency set. Runs under the upscaler
    // pool's lock.
    void retireUpscaler(void* context, core::UpscalerRecord& record);
} // namespace rojoRHI::metal4
