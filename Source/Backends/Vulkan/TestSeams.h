//----------------------------------------------------------------------------------------------------------------------
/// @file TestSeams.h
/// @brief Declares the Vulkan backend's test-only seams for placement, queues, texture copies, descriptors and attachment views.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#if defined(ROJORHI_VULKAN_SETS)
#include <rojoRHI/RHI.h>
#endif

#include <cstdint>

#if !defined(NDEBUG)
struct VkDeviceCreateInfo;
#endif

// Not part of RojoRHI's interface: no public header declares these, and nothing under Include/, Examples/ or Adapters/
// may include this file. Only the backend's own cases and its test support reach it, so one device
// runs the paths of another. The test machine's RTX 3080 Ti keeps resizable BAR on, and its graphics family has queues to spare.

namespace rojoRHI::vulkan {
    // While one is alive, a device created places `Upload` memory as on a device whose BAR window is small, in system
    // memory first, and reports `uploadInDeviceMemory` false; frame-arena pages still prefer the BAR type. A device keeps
    // the policy it was created with. Free-threaded; the seams nest.
    class ForceSmallBar
    {
      public:
        ForceSmallBar();
        ~ForceSmallBar();

        ForceSmallBar(const ForceSmallBar&) = delete;
        ForceSmallBar& operator=(const ForceSmallBar&) = delete;
    };

    // Whether a `ForceSmallBar` is alive; read once by `createDevice`.
    bool smallBarForced();

    // While one lives, a device created marks memory type `typeIndex` (when in range and not host-visible) with
    // VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT in its own copy of the memory properties, so a device without such a type
    // drives the transient dedicated-allocation path without invalid API arguments; the heap-type check runs before the
    // mark and does not see it. Nesting is unsupported.
    class ForceLazyMemoryType
    {
      public:
        explicit ForceLazyMemoryType(uint32_t typeIndex);
        ~ForceLazyMemoryType();

        ForceLazyMemoryType(const ForceLazyMemoryType&) = delete;
        ForceLazyMemoryType& operator=(const ForceLazyMemoryType&) = delete;
    };

    // The forced lazy memory type index, or UINT32_MAX when none is active; read once by `createDevice`.
    uint32_t forcedLazyMemoryType();

    // While one is alive, a device created puts every `QueueType` and `rojorhi.upload` on the graphics queue, as a device
    // whose only family has one queue must. The queues share one submission lock and each keeps its own fence and
    // progress semaphore. The device has no present queue. A device keeps its queues. Free-threaded, and the seams nest.
    class ForceSharedQueues
    {
      public:
        ForceSharedQueues();
        ~ForceSharedQueues();

        ForceSharedQueues(const ForceSharedQueues&) = delete;
        ForceSharedQueues& operator=(const ForceSharedQueues&) = delete;
    };

    // Whether a `ForceSharedQueues` is alive; read by `createDevice` once for each physical device it tries.
    bool sharedQueuesForced();

    // `createDevice` reads the smallest live limit once for each physical device it tries, and the device takes at most
    // that many queues from the graphics family. Free-threaded, and seams with different limits can nest.
    class ForceGraphicsQueueCount
    {
      public:
        explicit ForceGraphicsQueueCount(uint32_t count);
        ~ForceGraphicsQueueCount();

        ForceGraphicsQueueCount(const ForceGraphicsQueueCount&) = delete;
        ForceGraphicsQueueCount& operator=(const ForceGraphicsQueueCount&) = delete;

      private:
        uint32_t m_count;
    };

    uint32_t graphicsQueueCountLimit();

    // While one is alive, a device created routes `copyTextureToBuffer` through `vkCmdCopyImageToMemoryKHR` instead of
    // `vkCmdCopyImageToBuffer2` so the driver fault can be reproduced. A device keeps the policy it was created with.
    // Free-threaded; the seams nest.
    class ForceAddressRead
    {
      public:
        ForceAddressRead();
        ~ForceAddressRead();

        ForceAddressRead(const ForceAddressRead&) = delete;
        ForceAddressRead& operator=(const ForceAddressRead&) = delete;
    };

    // Whether a `ForceAddressRead` is alive; read by `createDevice` once for each physical device it tries.
    bool addressReadForced();

    // While one lives, a device it creates records `copyBufferToTexture` with `vkCmdCopyBufferToImage2`, the form taken where a buffer's address misses the
    // texel block size.
    class ForceBufferUpload
    {
      public:
        ForceBufferUpload();
        ~ForceBufferUpload();

        ForceBufferUpload(const ForceBufferUpload&) = delete;
        ForceBufferUpload& operator=(const ForceBufferUpload&) = delete;
    };

    // Whether a `ForceBufferUpload` is alive; read by `createDevice` once for each physical device it tries.
    bool bufferUploadForced();

    // While one lives, the next count descriptor writes from createView or createSampler on any device are skipped
    // and report VK_ERROR_OUT_OF_HOST_MEMORY to exercise slot and counter rollback. Nesting is unsupported.
    class FailDescriptorWrites
    {
      public:
        explicit FailDescriptorWrites(uint32_t count);
        ~FailDescriptorWrites();

        FailDescriptorWrites(const FailDescriptorWrites&) = delete;
        FailDescriptorWrites& operator=(const FailDescriptorWrites&) = delete;
    };

    // Consumes one remaining failure, if any.
    bool takeDescriptorWriteFailure();

    // While one lives, createAttachmentViews lets the first skip calls through, then skips the next count calls on any
    // device and reports VK_ERROR_OUT_OF_DEVICE_MEMORY for each one. Nesting is unsupported.
    class FailAttachmentViews
    {
      public:
        explicit FailAttachmentViews(uint32_t count, uint32_t skip = 0);
        ~FailAttachmentViews();

        FailAttachmentViews(const FailAttachmentViews&) = delete;
        FailAttachmentViews& operator=(const FailAttachmentViews&) = delete;
    };

    // Advances the sequence by one call and returns whether to refuse it.
    bool takeAttachmentViewFailure();

    // While one is alive, a swapchain created takes its device as offering no present waits: `LatencyBound::Display` is
    // refused, and `LatencyBound::Images` presents on its images' bound. That swapchain still carries present IDs where the
    // surface takes them, so a case can wait on presents; the backend does not. A swapchain keeps what it was created with.
    // Free-threaded; the seams nest.
    class IgnorePresentWaits
    {
      public:
        IgnorePresentWaits();
        ~IgnorePresentWaits();

        IgnorePresentWaits(const IgnorePresentWaits&) = delete;
        IgnorePresentWaits& operator=(const IgnorePresentWaits&) = delete;
    };

    // Whether an `IgnorePresentWaits` is alive; read once by `createSwapchain`.
    bool presentWaitsIgnored();

    // While one is alive, a device created enables neither present extension that waits, as on a device without them.
    // A device keeps what it was created with. Free-threaded; the seams nest.
    class HidePresentWaits
    {
      public:
        HidePresentWaits();
        ~HidePresentWaits();

        HidePresentWaits(const HidePresentWaits&) = delete;
        HidePresentWaits& operator=(const HidePresentWaits&) = delete;
    };

    // Whether a `HidePresentWaits` is alive; read by `createDevice` once for each physical device it tries.
    bool presentWaitsHidden();

    // While one is alive, a device created takes `VK_KHR_swapchain_maintenance1` as not advertised, so it enables the EXT
    // form where the device has it. A device keeps what it was created with. Free-threaded; the seams nest.
    class HideKhrSwapchainMaintenance
    {
      public:
        HideKhrSwapchainMaintenance();
        ~HideKhrSwapchainMaintenance();

        HideKhrSwapchainMaintenance(const HideKhrSwapchainMaintenance&) = delete;
        HideKhrSwapchainMaintenance& operator=(const HideKhrSwapchainMaintenance&) = delete;
    };

    // Whether a `HideKhrSwapchainMaintenance` is alive; read by `createDevice` once for each physical device it tries.
    bool khrSwapchainMaintenanceHidden();

    // While one lives, the next `count` heap-type checks `createDevice` makes, on any thread, each refuse their physical
    // device, as on one with no memory type the allocator takes for `Memory::Gpu`. Nesting is unsupported.
    class RefuseHeapTypes
    {
      public:
        explicit RefuseHeapTypes(uint32_t count);
        ~RefuseHeapTypes();

        RefuseHeapTypes(const RefuseHeapTypes&) = delete;
        RefuseHeapTypes& operator=(const RefuseHeapTypes&) = delete;
    };

    // Consumes one remaining refusal, if any.
    bool takeHeapTypesRefusal();

    // While one is alive, `createDevice` takes every physical device as listed twice, the second listing after the first,
    // so that one GPU is two candidates. Free-threaded; the seams nest.
    class ListPhysicalDevicesTwice
    {
      public:
        ListPhysicalDevicesTwice();
        ~ListPhysicalDevicesTwice();

        ListPhysicalDevicesTwice(const ListPhysicalDevicesTwice&) = delete;
        ListPhysicalDevicesTwice& operator=(const ListPhysicalDevicesTwice&) = delete;
    };

    // Whether a `ListPhysicalDevicesTwice` is alive; read once by `createDevice`.
    bool physicalDevicesListedTwice();

    // While one is alive, a device created takes `VK_KHR_maintenance10` as not listed, so it enables neither the extension
    // nor its feature. A device keeps what it was created with. Free-threaded; the seams nest.
    class HideMaintenance10
    {
      public:
        HideMaintenance10();
        ~HideMaintenance10();

        HideMaintenance10(const HideMaintenance10&) = delete;
        HideMaintenance10& operator=(const HideMaintenance10&) = delete;
    };

    // Whether a `HideMaintenance10` is alive; read by `createDevice` once for each physical device it tries.
    bool maintenance10Hidden();

    // While one is alive, a device created takes `resolveSrgbFormatAppliesTransferFunction` as false, so where it lets a
    // pass ask for the conversion, each resolve of an sRGB format does. A device keeps what it was created with.
    // Free-threaded; the seams nest.
    class IgnoreSrgbResolveTransfer
    {
      public:
        IgnoreSrgbResolveTransfer();
        ~IgnoreSrgbResolveTransfer();

        IgnoreSrgbResolveTransfer(const IgnoreSrgbResolveTransfer&) = delete;
        IgnoreSrgbResolveTransfer& operator=(const IgnoreSrgbResolveTransfer&) = delete;
    };

    // Whether an `IgnoreSrgbResolveTransfer` is alive; read by `createDevice` once for each physical device it tries.
    bool srgbResolveTransferIgnored();

#if !defined(NDEBUG)
    // While one lives on this thread, `createDevice` reports the exact `VkDeviceCreateInfo` passed to each
    // `vkCreateDevice`. Nesting restores the outer hook.
    using DeviceCreateInfoCallback = void (*)(const VkDeviceCreateInfo& info, void* context);

    class CaptureDeviceCreateInfo
    {
      public:
        CaptureDeviceCreateInfo(DeviceCreateInfoCallback callback, void* context) noexcept;
        ~CaptureDeviceCreateInfo();

        CaptureDeviceCreateInfo(const CaptureDeviceCreateInfo&) = delete;
        CaptureDeviceCreateInfo& operator=(const CaptureDeviceCreateInfo&) = delete;

        static void notify(const VkDeviceCreateInfo& info);

      private:
        DeviceCreateInfoCallback m_callback;
        void* m_context;
        const CaptureDeviceCreateInfo* m_previous;
    };
#endif

#if defined(_WIN32) || defined(__ANDROID__)
    // Runs on the submitting thread just before it takes the spare submit lock for a Compute acquire handoff.
    // Thread-local so unrelated submits continue. Nesting is unsupported.
    class ComputeHandoffCheckpoint
    {
      public:
        ComputeHandoffCheckpoint(void (*checkpoint)(void*) noexcept, void* context) noexcept;
        ~ComputeHandoffCheckpoint();

        ComputeHandoffCheckpoint(const ComputeHandoffCheckpoint&) = delete;
        ComputeHandoffCheckpoint& operator=(const ComputeHandoffCheckpoint&) = delete;

        static void reach() noexcept;

      private:
        static thread_local const ComputeHandoffCheckpoint* s_checkpoint;
        void (*m_checkpoint)(void*) noexcept;
        void* m_context;
    };
#endif

#if defined(ROJORHI_VULKAN_SETS)
    // The device's block table, for a spike to report: the blocks live now, and the most ever live at once, which is
    // what a lookup that misses its list's last hit scans.
    struct BlockCounts
    {
        uint32_t live = 0;
        uint32_t highWater = 0;
    };

    // Free-threaded.
    BlockCounts blockCounts(Device device);
#endif
} // namespace rojoRHI::vulkan
