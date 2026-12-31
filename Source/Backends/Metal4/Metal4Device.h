//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Device.h
/// @brief Declares the Metal 4 device, queue, list and swapchain state, the shared helpers, the hardware floor, fence retirement and the capture hook.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "CommitTiming.h"
#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "Core/Swapchains.h"
#include "Metal4Pipelines.h"
#include "Metal4Presentation.h"
#include "Metal4Recording.h"
#include "Metal4Resources.h"

#include <Foundation/Foundation.hpp>
#include <Metal/Metal.hpp>
#include <TargetConditionals.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <os/lock.h>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI {
    struct DeviceImpl;

    // A native queue does not retain the events it waits on or signals. A fence's event lives until its frame slot
    // retires, which covers every graphics submission and every submission with lists and at most one signal; a
    // destroyed fence's event is kept beyond that until every queue's progress passes its value at the destruction
    // (`metal4::releasePassedFences`).
    struct QueueImpl
    {
        DeviceImpl* device = nullptr; // Tells apart a queue used with another device.
        QueueType type = QueueType::Graphics;
        MTL4::CommandQueue* native = nullptr; // Owned by the device.
        // Signalled by this queue alone with the next progress value: on the compute and copy queues after each
        // submission that names a fence and has no lists or more than one signal, and around the native updates of each
        // `mapTiles` call, each followed by a wait on the queue for it.
        MTL::SharedEvent* progress = nullptr;
        // Graphics queue only: a list's last encoder updates it after the work its owed barrier names, for that
        // barrier's dispatch stage, and each later encoder that dispatches waits on it, except a counted draw's
        // kernels, which a barrier to the dispatch stage would hold back. Only lists acquired while `carryFenced` is
        // set use it.
        MTL::Fence* carry = nullptr;
        // Graphics queue only: set, at most once, when a list opens the kernels-only encoder of a counted draw's
        // kernels; `Device::beginFrame` reads it.
        std::atomic<bool> kernelsRan = false;
        // Graphics queue only: set by the first `Device::beginFrame` after `kernelsRan`, never cleared. `beginFrame` is
        // of thread class frame, and every list of an earlier frame was submitted before that frame ended
        // (VU-rojo-device-0005), so every list that waits on no fence precedes, on the queue, every list that updates
        // `carry`.
        std::atomic<bool> carryFenced = false;
        // Only `submit` and `mapTiles`, which the caller serialises per queue, write it; a fence's destruction reads
        // it, after the submissions that named the fence.
        std::atomic<uint64_t> progressValue = 0;
        // Kept for its capacity. Only `submit` touches it.
        std::vector<MTL4::CommandBuffer*> commitBuffers;
        // Only a queue-class call writes it, so no submission runs while it changes.
        metal4::CommitTimingCallback commitCallback = nullptr;
        void* commitUser = nullptr;
        uint64_t commitSerial = 0; // `submit` writes it and `setCommitTiming` resets it.

        // Checks VU-rojo-core-0004.
        static QueueImpl& of(Queue queue);

        static Queue wrap(QueueImpl* impl);
    };

    struct CommandListImpl
    {
        core::CommandListCore core;
        metal4::ListState state;
        metal4::Encoders encoders;
        metal4::DrawState draw;

        // Checks VU-rojo-core-0004.
        static CommandListImpl& of(CommandList list);

        static CommandList wrap(CommandListImpl* impl);
    };

    struct SwapchainImpl
    {
        core::SwapchainCore core;
        metal4::SwapchainNative native;

        // Checks VU-rojo-core-0004.
        static SwapchainImpl& of(Swapchain swapchain);

        static Swapchain wrap(SwapchainImpl* impl);
    };

    namespace metal4 {
        // One reference is kept until each queue's progress event reaches `progress`, the queue's progress value when
        // the fence was destroyed.
        struct RetiringEvent
        {
            MTL::SharedEvent* event = nullptr;
            std::array<uint64_t, 3> progress = {};
        };

        // Darwin's `os_unfair_lock`, lockable through `std::lock_guard`. Its rules: the thread that locks it unlocks it,
        // it is never locked twice by one thread (the system traps a recursive lock), and it does not move while in use,
        // so it can be neither copied nor moved. A waiter sleeps in the kernel; the system may use the owner it records to
        // ease a priority inversion, which no caller relies on.
        class UnfairLock
        {
          public:
            UnfairLock() = default;
            UnfairLock(const UnfairLock&) = delete;
            UnfairLock& operator=(const UnfairLock&) = delete;

            void lock()
            {
                os_unfair_lock_lock(&m_lock);
            }

            void unlock()
            {
                os_unfair_lock_unlock(&m_lock);
            }

          private:
            os_unfair_lock m_lock = OS_UNFAIR_LOCK_INIT;
        };
    } // namespace metal4

    // Those taken since the slot was reused come first; the rest wait to be reused.
    struct ListPool
    {
        // Acquisition is free-threaded. Every holder takes it through `std::lock_guard` and calls nothing of RojoRHI's that
        // takes it again (an application's `std::new_handler` that acquires a list on the same thread would), and the pool
        // lives in `DeviceImpl` for the device's lifetime, so the unfair lock's rules hold.
        metal4::UnfairLock mutex;
        std::vector<std::unique_ptr<CommandListImpl>> lists;
        size_t used = 0;
    };

    // Each native pointer is one retained reference, released by `destroyDevice` in reverse order of creation.
    struct DeviceImpl
    {
        // From a description `core::validateDeviceDesc` accepted.
        explicit DeviceImpl(const DeviceDesc& desc) : core(desc)
        {
            for (size_t i = 0; i < queues.size(); ++i)
            {
                queues[i].device = this;
                queues[i].type = static_cast<QueueType>(i);
            }
        }

        core::DeviceCore core;
        std::array<QueueImpl, 3> queues = {}; // Indexed by `QueueType`.
        std::array<ListPool, 3> listPools;    // A device uses its first `framesInFlight`.
        MTL::Device* device = nullptr;
        // False only when `device` is positively a bare driver class (`commandsMayAutorelease`); otherwise each native
        // draw, dispatch, copy, fill and encoder end opens a pool.
        bool commandPools = false;
        // Set by `DeviceDesc::debugMarkers` or `DeviceDesc::enableCapture`. Elsewhere a group costs two
        // native calls and a label a converted copy and an allocation, so neither is sent; the command buffer's label
        // still names each list.
        bool markers = false;
        metal4::PipelineCache pipelineCache;
        MTL4::Compiler* compiler = nullptr; // The consumer's pipelines and MetalFX scalers, with the cache's serializer.
        // No serializer. Makes the backend's kernels, which the pipeline cache does not cover (chapter 06), and on a
        // recording device the first, discarded creation of a pipeline the cache misses. Kept for the device's life.
        MTL4::Compiler* kernelCompiler = nullptr;
        // Internal count of unrecorded first creations on a recording device's misses; for tests, not a public counter.
        std::atomic<uint64_t> unrecordedPipelineCreations = 0;
        // Internal count of pipeline creations through `compiler`; for tests, not a public counter.
        std::atomic<uint64_t> compilerPipelineCreations = 0;
        metal4::Kernels kernels; // Made with `kernelCompiler`.
        metal4::DepthStencilCache depthStencils;
        metal4::Residency residency; // Every queue keeps it attached.
        // Its upload queue also keeps `residency` attached.
        metal4::Stager stager;
        bool residencyAttached = false; // While every queue, the upload queue included, holds `residency`.
        metal4::AddressMap addresses;   // Debug builds only.
        metal4::Timestamps timestamps;
        // `beginFrame` waits on it.
        MTL::SharedEvent* frameEvent = nullptr;
        std::mutex retiringMutex;                          // Guards `retiringEvents` and `progressSeen`.
        std::vector<metal4::RetiringEvent> retiringEvents; // A queue may still use them.
        std::array<uint64_t, 3> progressSeen = {};         // Per `QueueType`, the greatest progress value read so far.
        MTL::Buffer* viewTable = nullptr;                  // `maxViews` entries, Shared.
        MTL::Buffer* samplerTable = nullptr;               // `maxSamplers` entries, Shared.
        MTL::Buffer* zeroRecord = nullptr;                 // Zeroes, Shared: the record a direct draw binds for drawId 0.
        std::string adapterName;                           // The storage `Capabilities::adapterName` views.
        std::string floorName;                             // The storage `Capabilities::floorName` views.
        std::array<UpscalerSupport, 1> upscalerSupport{};  // The storage `Capabilities::upscalers` views.
        metal4::Presentation presentation;

        // Checks VU-rojo-core-0004.
        static DeviceImpl& of(Device device);

        static Device wrap(DeviceImpl* impl);
    };

    namespace metal4 {
        // One inline pointer test: non-null only when a render encoder is open with no queued counted draws.
        inline MTL4::RenderCommandEncoder* ensureRender(CommandListImpl& list)
        {
            if (MTL4::RenderCommandEncoder* open = list.encoders.directRenderEncoder(); open != nullptr) [[likely]]
            {
                return open;
            }
            return openRender(list);
        }

        // `context` is the `DeviceCore`. The arena calls it under its lock while it claims a page.
        Result<core::ArenaPage> createArenaPage(void* context, uint64_t size);
    } // namespace metal4
} // namespace rojoRHI

// The Objective-C runtime's pool entries, which clang emits for @autoreleasepool: a push returns a boundary token and a pop
// releases every object autoreleased since it. A pushed pool allocates nothing, unlike an NSAutoreleasePool object.
extern "C" void* objc_autoreleasePoolPush(void);
extern "C" void objc_autoreleasePoolPop(void* boundary);

namespace rojoRHI::metal4 {
    // Every entry that calls an autoreleasing factory opens one for its body, and every function that releases Metal
    // objects opens one before it releases them.
    class AutoreleasePool
    {
      public:
        AutoreleasePool();
        ~AutoreleasePool();

        AutoreleasePool(const AutoreleasePool&) = delete;
        AutoreleasePool& operator=(const AutoreleasePool&) = delete;

      private:
        void* m_boundary;
    };

    // Per thread, so counting touches no shared cache line. A recording entry that opens no pool leaves the count
    // unchanged.
    inline uint64_t& poolsOpened()
    {
        static thread_local uint64_t opened = 0;
        return opened;
    }

    inline uint64_t& commandPoolsOpened()
    {
        static thread_local uint64_t opened = 0;
        return opened;
    }

    inline AutoreleasePool::AutoreleasePool() : m_boundary(objc_autoreleasePoolPush())
    {
        ++poolsOpened();
    }

    inline AutoreleasePool::~AutoreleasePool()
    {
        objc_autoreleasePoolPop(m_boundary);
    }

    // Opened only when `open` is true. The Metal validation layer autoreleases inside the commands it checks; without
    // it they autorelease nothing, so a device passes whether its commands may (`commandsMayAutorelease`). Entries that
    // call an autoreleasing factory use `AutoreleasePool`, which always opens one.
    class CommandPool
    {
      public:
        explicit CommandPool(bool open)
        {
            if (open)
            {
                m_boundary = objc_autoreleasePoolPush();
                ++poolsOpened();
                ++commandPoolsOpened();
            }
        }

        ~CommandPool()
        {
            if (m_boundary != nullptr)
            {
                objc_autoreleasePoolPop(m_boundary);
            }
        }

        CommandPool(const CommandPool&) = delete;
        CommandPool& operator=(const CommandPool&) = delete;

      private:
        void* m_boundary = nullptr; // Null when no pool was opened.
    };

    // True unless the device's class name is positively a bare driver class ("AGX" on Apple silicon). The validation
    // layer's MTLDebugDevice, a capture or shader-validation wrapper, or no name at all count as wrappers, so detection
    // fails closed. It reads the object, never the environment.
    bool commandsMayAutorelease(const MTL::Device* device);

    // Autoreleased, so the caller holds a pool. The text is copied first, because a view is not NUL-terminated.
    NS::String* makeString(std::string_view text);

    std::string toStdString(NS::String* string);

    std::string describe(NS::Error* error);

#ifndef NDEBUG
    // Formats a failed submission's Error message for the message callback.
    std::string formatCommitError(QueueType type, std::string_view domain, int64_t code, std::string_view description);

    struct CommitErrorParts
    {
        std::string_view domain;
        int64_t code = 0;
        std::string_view description;
    };

    // Emits the error message when `reportFailure` is set and `error` has a value, then calls `callback` when non-null.
    void handleCommitFeedback(
        CommitTimingCallback callback, void* user, const CommitTime& time, bool reportFailure, const std::optional<CommitErrorParts>& error
    ) noexcept;
#endif

    // A longer wait is made of slices of this length.
    constexpr uint64_t kWaitSliceMilliseconds = 10'000;

    // Logs a warning after each slice that passes, with the event's own label when `label` is empty; nothing is read or
    // formatted before that.
    void waitUntilSignaled(MTL::SharedEvent* event, uint64_t value, std::string_view what, std::string_view label);
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    // Chapter 15's Metal 4 column: the textures argument buffers reach per stage.
    inline constexpr uint32_t kMaxViews = 1'000'000;

    struct FloorReport
    {
        bool metal4Family = false;
        bool apple7Family = false;
        bool readWriteTextureTier2 = false;
        uint64_t samplers = 0;                   // The `maxSamplers` limit.
        uint64_t maxBufferLength = 0;            // The `maxBufferSize` limit; `maxAddrOffset` is one less.
        MTL::Size maxThreadsPerThreadgroup{};    // The `maxThreadsPerGroup` and `maxGroupSize` limits.
        uint64_t maxThreadgroupMemoryLength = 0; // The `maxGroupSharedMemory` limit.
        bool bcTextureCompression = false;       // What the device reports; `formatCapabilities` follows it on every platform.
        bool requiresBC = TARGET_OS_OSX != 0;    // Whether the platform's floor refuses a device without BC; macOS only.
    };

    FloorReport floorReport(MTL::Device* device);

    // Names the first requirement missing from chapter 02's floor or a chapter 15 floor value that Metal reports.
    Result<void> checkFloor(const FloorReport& report);

    Result<void> checkFloor(MTL::Device* device);

    Limits metalLimits(MTL::Device* device);

    std::string floorName(MTL::Device* device);
} // namespace rojoRHI::metal4

namespace rojoRHI {
    struct DeviceImpl;
}

namespace rojoRHI::metal4 {
    // Runs under the fence pool's lock.
    void retireFence(void* context, core::FenceRecord& record);

    // Reads a queue's progress event, one counted native host call, only when a kept event waits for that queue.
    void releasePassedFences(DeviceImpl& impl);

    // At teardown, once no queue holds work; the caller holds an autorelease pool.
    void releaseRetiringFences(DeviceImpl& impl);
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    // Metal decides this from `MTL_CAPTURE_ENABLED` at launch.
    bool captureSupported();

    Result<void> startCapture(std::string_view path);
} // namespace rojoRHI::metal4
