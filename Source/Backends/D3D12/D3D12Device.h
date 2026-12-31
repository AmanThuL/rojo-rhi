//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Device.h
/// @brief Declares the D3D12 device, queue, command list and swapchain state, hardware floor and capabilities, PIX capture, fences and submission timing.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "Core/Swapchains.h"
#include "D3D12Common.h"
#include "D3D12Dlss.h"
#include "D3D12Pipelines.h"
#include "D3D12Presentation.h"
#include "D3D12Recording.h"
#include "D3D12Resources.h"
#include "D3D12Xess.h"
#include "SubmitTiming.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rojoRHI {
    struct DeviceImpl;
}

namespace rojoRHI::d3d12 {
    struct DeviceFeatures
    {
        uint32_t shaderModel = 0; // As D3D_SHADER_MODEL encodes it (0x6N).
        bool gpuUploadHeap = false;
        bool relaxedFormatCasting = false;
        uint32_t tiledResourcesTier = 0;
        uint32_t conservativeRasterTier = 0;
        bool copyQueueTimestamps = false;
        // Bitmask of `kTextureDim*` per `(format, sampled)`, filled once at creation and read-only after.
        TextureDimensionTable textureDimensions = {};
    };

    // Checks, in order: Shader Model 6.6, resource binding tier 3, TypedUAVLoadAdditionalFormats, resource heap tier 2,
    // enhanced barriers and dynamic depth bias, and names the first one missed. Feature level 12_2 is not checked: the
    // device was created at it.
    Result<void> checkFloor(ID3D12Device12* device);

    Result<void> reportCapabilities(DeviceImpl& impl);
} // namespace rojoRHI::d3d12

namespace rojoRHI::d3d12 {
    // Loads `WinPixGpuCapturer.dll` of the highest version directory under `%ProgramFiles%\Microsoft PIX`. It must run
    // before the device factory exists. A process that already holds the capturer, or has no PIX installed, is left as
    // it is; a failed load is a warning. The module is never unloaded: the capturer cannot be unloaded safely.
    bool loadCapturer();

    // Compares the runs of digits in each name as numbers, left to right; the first of equal versions wins.
    std::optional<size_t> newestVersion(std::span<const std::wstring> names);

    // Empty when `text` is empty or is not valid UTF-8.
    std::wstring wide(std::string_view text);

    // The hook of a device created with `enableCapture` once the capturer loaded: `Unsupported` when the capturer lacks
    // the export, `DriverFailure` when it refuses the capture.
    Result<void> startCapture(std::string_view path);

    // The hook of a device created without `DeviceDesc::enableCapture`: refuses even when another device loaded the
    // capturer into the process.
    Result<void> refuseCapture(std::string_view path);

    // The hook of a device created with `enableCapture` while the capturer did not load: refuses naming PIX, so a
    // device whose `Capabilities::capture` is false never starts a capture.
    Result<void> refuseWithoutCapturer(std::string_view path);
} // namespace rojoRHI::d3d12

namespace rojoRHI {
    struct DeviceImpl;
}

namespace rojoRHI::d3d12 {
    // Only its queue signals it, each time with the next value, so a destroyed fence is released once every queue has
    // passed the value its progress had when the fence retired. The compute and copy queues signal it after each
    // submission that waits or signals and joins no frame: one with no lists, or with more than one signal.
    struct QueueProgress
    {
        Com<ID3D12Fence> fence;
        // Only the queue's submissions write it, which the caller serializes; a fence's retirement reads it from
        // another thread.
        std::atomic<uint64_t> value = 0;
    };

    // Also keeps the fences of destroyed caller fences, which a queue may still wait on or signal.
    class FrameState
    {
      public:
        Result<void> create(DeviceImpl& impl);

        ID3D12Fence* fence() const;

        // Takes over the one reference `fence` carries, until every queue's progress passes its current value.
        void keep(DeviceImpl& impl, ID3D12Fence* fence);

        // Reads a queue's progress fence, one counted native host call, only when a kept fence waits for that queue.
        void releasePassed(DeviceImpl& impl);

        // At teardown, once no queue holds work.
        void releaseAll();

        size_t keptCount() const;

      private:
        struct Kept
        {
            Com<ID3D12Fence> fence;
            std::array<uint64_t, 3> progress = {};
        };

        Com<ID3D12Fence> m_frame;
        mutable std::mutex m_mutex; // Guards `m_kept` and `m_seen`; a leaf lock.
        std::vector<Kept> m_kept;
        std::array<uint64_t, 3> m_seen = {};
    };

    struct PresentOrderSlot
    {
        Com<ID3D12CommandAllocator> allocator;
        Com<ID3D12GraphicsCommandList9> list;
        bool used = false; // Recorded into since the slot's allocator was last reset.
    };

    // Orders Compute barriers from `Undefined` on freshly acquired swapchain images after DXGI's direct-queue
    // back-buffer synchronization by clearing those images on the direct queue, signalling `fence`, and waiting on
    // Compute. Each frame slot owns one allocator and one list created on first use; `reuseSlot` resets a used allocator
    // once the frame fence proves the slot's work complete.
    struct PresentOrder
    {
        Com<ID3D12Fence> fence;
        // Touched only by Compute submits, which the caller serializes, so no mutex is needed.
        uint64_t value = 0;
        std::array<PresentOrderSlot, kMaxFrameSlots> slots = {};

        void reset(DeviceImpl& impl, uint32_t slot);
    };

    // For a Compute submission whose lists noted swapchain images: clears `pendingAcquire` on each, records a direct
    // clear for each whose flag was set and whose first noted barrier started from `Undefined`, executes them on the
    // direct queue, signals `rojorhi.present.order` once, and waits for it on `queue`.
    void orderPresentAcquires(DeviceImpl& device, QueueImpl& queue, std::span<const CommandList> lists);

    Result<void> createQueues(DeviceImpl& impl);

    void idleQueues(DeviceImpl& impl);

    // `context` is the DeviceImpl; a null payload is skipped. Runs under the fence pool's lock.
    void retireFence(void* context, core::FenceRecord& record);

    // `context` is the DeviceImpl.
    void waitFrame(void* context, uint64_t frame);

    // Also releases the kept fences every queue has passed and frees the destroyed swapchains whose frame the core has
    // waited for. `context` is the DeviceImpl.
    void reuseSlot(void* context, uint32_t slot);
} // namespace rojoRHI::d3d12

namespace rojoRHI {
    struct CommandListImpl;
    struct QueueImpl;
} // namespace rojoRHI

namespace rojoRHI::d3d12 {
    struct PendingSubmission
    {
        uint64_t serial = 0;
        uint64_t startPair = 0;
        uint64_t endPair = 0;
        bool timed = false; // Both lists wrote their timestamps into this attachment's heap.
    };

    // Made whole at attach, so neither a list nor a submission allocates. Each list acquired while it is attached
    // claims a pair of queries, numbered from 0 and written at `pair % kPairs`: the even query is the list's first
    // timestamp, the odd one its last. A submission takes the next serial and, while the ring has room, a pending
    // entry; once the ring is full the submissions up to the next drain report `failed`. A pair is overwritten once
    // `kPairs` later pairs were claimed, which a drain detects.
    struct SubmitTimingState
    {
        static constexpr uint32_t kPendingSubmissions = 1024; // Between two drains.
        static constexpr uint32_t kListsPerSubmission = 4;
        static constexpr uint64_t kPairs = uint64_t{ kPendingSubmissions } * kListsPerSubmission;

        QueueType queue = QueueType::Graphics;
        SubmitTimingCallback callback = nullptr;
        void* user = nullptr;
        Com<ID3D12QueryHeap> queries; // `2 * kPairs` timestamp queries; null when the queue writes none.
        Com<ID3D12Resource> readback; // Mapped while it lives.
        const uint64_t* ticks = nullptr;
        Com<ID3D12Fence> fence; // Signalled once by each drain that has reports to make.
        double gpuTicksPerSecond = 0.0;
        double cpuTicksPerSecond = 0.0;
        uint64_t gpuCalibration = 0;       // From `GetClockCalibration` at attach.
        uint64_t cpuCalibration = 0;       // The CPU side of the same call, a `QueryPerformanceCounter` value.
        std::atomic<uint64_t> claimed = 0; // Acquisition is free-threaded.
        uint64_t signalled = 0;
        uint64_t serial = 0;
        uint64_t overflowFrom = 0; // The first serial the full ring refused since the last drain; 0 for none.
        uint32_t head = 0;
        uint32_t count = 0;
        std::array<PendingSubmission, kPendingSubmissions> pending = {};
    };

    // After the native list's `Reset`: when the queue of the list's type is attached and writes timestamps, claims a
    // pair for the list and records the `EndQuery` of its first timestamp. Detached, it costs one relaxed atomic load.
    // Counts nothing.
    void beginSubmitTiming(CommandListImpl& list);

    // Before the list's own resolves and `Close`: when the list wrote its first timestamp, records the `EndQuery` of
    // its last and one `ResolveQueryData` of both. Counts nothing.
    void endSubmitTiming(CommandListImpl& list);

    // After the `ExecuteCommandLists` of `lists`, which is not empty; makes no native call. Detached, it costs one
    // relaxed atomic load.
    void noteSubmitTiming(QueueImpl& queue, std::span<const CommandList> lists);
} // namespace rojoRHI::d3d12

namespace rojoRHI {
    struct DeviceImpl;

    struct QueueImpl
    {
        DeviceImpl* device = nullptr;
        QueueType type = QueueType::Graphics;
        d3d12::Com<ID3D12CommandQueue> native;
        d3d12::QueueProgress progress; // Signalled by this queue alone.
        // Kept so the next submission reuses the storage.
        std::vector<ID3D12CommandList*> executing;
        // Null while detached; its hooks read it with one relaxed load.
        std::atomic<d3d12::SubmitTimingState*> timing = nullptr;
        // Kept until the device is destroyed: a list acquired while one was attached may still write into it.
        std::vector<std::unique_ptr<d3d12::SubmitTimingState>> timings;

        // Checks VU-rojo-core-0004.
        static QueueImpl& of(Queue queue);

        static Queue wrap(QueueImpl* impl);
    };

    struct CommandListImpl
    {
        core::CommandListCore core;
        d3d12::ListState state;

        // Checks VU-rojo-core-0004.
        static CommandListImpl& of(CommandList list);

        static CommandList wrap(CommandListImpl* impl);
    };

    struct SwapchainImpl
    {
        core::SwapchainCore core;
        d3d12::SwapchainNative native;

        // Checks VU-rojo-core-0004.
        static SwapchainImpl& of(Swapchain swapchain);

        static Swapchain wrap(SwapchainImpl* impl);
    };

    // Members are declared in creation order; `destroyDevice` idles the queues, drains the core and then destroys them
    // in reverse, so every object made on the device is released before it.
    struct DeviceImpl
    {
        DeviceImpl(const DeviceDesc& desc, d3d12::Loaded opened) : core(desc), loaded(std::move(opened))
        {
            for (size_t i = 0; i < queues.size(); ++i)
            {
                queues[i].device = this;
                queues[i].type = static_cast<QueueType>(i);
            }
        }

        core::DeviceCore core;
        d3d12::Loaded loaded;
        d3d12::FsrRuntime fsr;
        d3d12::DlssRuntime dlss; // NGX, when DLSS is compiled in and its runtime is beside the executable.
        d3d12::XessRuntime xess;
        d3d12::UpscalerList upscalerList; // The storage `Capabilities::upscalers` views.
        d3d12::MessageRouter messages;
        d3d12::DeviceFeatures features;
        std::array<QueueImpl, 3> queues = {}; // Indexed by `QueueType`.
        d3d12::PresentOrder presentOrder;
        d3d12::FrameState frames;
        d3d12::Presentation presentation;
        d3d12::DescriptorHeaps descriptors;
        d3d12::HeapDirectory directory;
        d3d12::RootSignatures roots;
        d3d12::Timestamps timestamps;
        d3d12::Kernels kernels;
        d3d12::Stager stager;
        d3d12::PipelineCache pipelineCache;
        d3d12::ListPools lists;
        std::string adapterName; // The storage `Capabilities::adapterName` views.
        std::string floorName;   // The storage `Capabilities::floorName` views.

        ID3D12Device12* device() const
        {
            return loaded.device.get();
        }

        // Checks VU-rojo-core-0004.
        static DeviceImpl& of(Device device);

        static Device wrap(DeviceImpl* impl);
    };
} // namespace rojoRHI
