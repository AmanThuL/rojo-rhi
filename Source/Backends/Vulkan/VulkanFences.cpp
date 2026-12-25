//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanFences.cpp
/// @brief Implements Vulkan fences and frame pacing: each fence is a timeline semaphore, and so is the frame semaphore; `VulkanDevice.h` declares them.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanDevice.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Fences.h"
#include "Core/HandlePool.h"
#include "Core/Records.h"
#include "TestSeams.h"
#include "VulkanCommon.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace rojoRHI {
    namespace {
        constexpr std::array<std::string_view, 3> kQueueNames = { "graphics", "compute", "copy" };

        VkSemaphore semaphoreOf(void* native)
        {
            return static_cast<VkSemaphore>(native);
        }
    } // namespace

    namespace vulkan {
        Result<VkSemaphore> createTimeline(DeviceImpl& impl, uint64_t initial, std::string_view label)
        {
            VkSemaphoreTypeCreateInfo type{ VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
            type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            type.initialValue = initial;
            VkSemaphoreCreateInfo info{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type };
            VkSemaphore semaphore = VK_NULL_HANDLE;
            if (const VkResult result = impl.vkd.vkCreateSemaphore(impl.device, &info, nullptr, &semaphore); result != VK_SUCCESS)
            {
                return std::unexpected(failure(result, std::format("vkCreateSemaphore for \"{}\"", label)));
            }
            setName(impl.vki, impl.device, VK_OBJECT_TYPE_SEMAPHORE, reinterpret_cast<uint64_t>(semaphore), label);
            return semaphore;
        }

        Result<void> FrameState::create(DeviceImpl& impl)
        {
            Result<VkSemaphore> frame = createTimeline(impl, 0, std::format("{}.frame", impl.core.label()));
            if (!frame)
            {
                return std::unexpected(std::move(frame.error()));
            }
            m_frame = *frame;
            for (QueueImpl& queue : impl.queues)
            {
                Result<VkSemaphore> progress =
                    createTimeline(impl, 0, std::format("{}.{}.progress", impl.core.label(), kQueueNames[static_cast<size_t>(queue.type)]));
                if (!progress)
                {
                    return std::unexpected(std::move(progress.error()));
                }
                queue.progress.semaphore = *progress;
            }
#if defined(ROJORHI_VULKAN_PRESENTS)
            if (impl.presentation.spareQueue != VK_NULL_HANDLE)
            {
                Result<VkSemaphore> progress = createTimeline(impl, 0, std::format("{}.spare.progress", impl.core.label()));
                if (!progress)
                {
                    return std::unexpected(std::move(progress.error()));
                }
                impl.presentation.spareProgress = *progress;
            }
#endif
            return {};
        }

        VkSemaphore FrameState::semaphore() const
        {
            return m_frame;
        }

        void FrameState::keep(DeviceImpl& impl, VkSemaphore semaphore)
        {
            // Retirement uses the frame signal for graphics and the queue progress values for Compute and Copy.
            // A compute or copy submission made before the fence's destruction is behind the queue's progress value now.
            Kept kept{ semaphore, {} };
            for (const QueueType type : { QueueType::Compute, QueueType::Copy })
            {
                const size_t index = static_cast<size_t>(type);
                kept.progress[index] = impl.queues[index].progress.value.load(std::memory_order_relaxed);
            }
            std::lock_guard lock(m_mutex);
            if (m_kept.size() == m_kept.capacity())
            {
                core::DeviceCounts::add(impl.core.counts().cpuAllocations);
            }
            m_kept.push_back(kept);
        }

        void FrameState::stopReleasing()
        {
            std::lock_guard lock(m_mutex);
            m_stopped = true;
        }

        void FrameState::releasePassed(DeviceImpl& impl)
        {
            std::lock_guard lock(m_mutex);
            if (m_kept.empty() || m_stopped)
            {
                return;
            }
            std::array<uint64_t, 3> needed = {};
            for (const Kept& kept : m_kept)
            {
                for (size_t i = 0; i < needed.size(); ++i)
                {
                    needed[i] = std::max(needed[i], kept.progress[i]);
                }
            }
            for (size_t i = 0; i < needed.size(); ++i)
            {
                const VkSemaphore progress = impl.queues[i].progress.semaphore;
                if (needed[i] > m_seen[i] && progress != VK_NULL_HANDLE)
                {
                    uint64_t value = 0;
                    requireSuccess(impl.vkd.vkGetSemaphoreCounterValue(impl.device, progress, &value), "vkGetSemaphoreCounterValue of a queue's progress");
                    core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
                    m_seen[i] = std::max(m_seen[i], value);
                }
            }
            std::erase_if(m_kept, [&](const Kept& kept) {
                for (size_t i = 0; i < kept.progress.size(); ++i)
                {
                    if (kept.progress[i] > m_seen[i])
                    {
                        return false;
                    }
                }
                impl.vkd.vkDestroySemaphore(impl.device, kept.semaphore, nullptr);
                return true;
            });
        }

        void FrameState::destroyAll(DeviceImpl& impl)
        {
            // A table that failed before vkDestroySemaphore created no semaphore.
            if (impl.vkd.vkDestroySemaphore == nullptr)
            {
                return;
            }
            std::lock_guard lock(m_mutex);
            for (const Kept& kept : m_kept)
            {
                impl.vkd.vkDestroySemaphore(impl.device, kept.semaphore, nullptr);
            }
            m_kept.clear();
            for (QueueImpl& queue : impl.queues)
            {
                if (queue.progress.semaphore != VK_NULL_HANDLE)
                {
                    impl.vkd.vkDestroySemaphore(impl.device, queue.progress.semaphore, nullptr);
                    queue.progress.semaphore = VK_NULL_HANDLE;
                }
            }
#if defined(ROJORHI_VULKAN_PRESENTS)
            if (impl.presentation.spareProgress != VK_NULL_HANDLE)
            {
                impl.vkd.vkDestroySemaphore(impl.device, impl.presentation.spareProgress, nullptr);
                impl.presentation.spareProgress = VK_NULL_HANDLE;
            }
#endif
            if (m_frame != VK_NULL_HANDLE)
            {
                impl.vkd.vkDestroySemaphore(impl.device, m_frame, nullptr);
                m_frame = VK_NULL_HANDLE;
            }
        }

        size_t FrameState::keptCount() const
        {
            std::lock_guard lock(m_mutex);
            return m_kept.size();
        }

        void assignSubmitLocks(DeviceImpl& impl)
        {
            // The three queue types, then upload and the spare. The spare needs a lock even when it has no aliases.
            constexpr size_t spareIndex = 4;
            std::array<VkQueue, 5> natives{};
            std::array<std::mutex**, 5> locks{};
            for (size_t i = 0; i < impl.queues.size(); ++i)
            {
                natives[i] = impl.queues[i].native;
                locks[i] = &impl.queues[i].submitLock;
            }
            natives[3] = impl.upload.native;
            locks[3] = &impl.upload.submitLock;
#if defined(ROJORHI_VULKAN_PRESENTS)
            natives[spareIndex] = impl.presentation.spareQueue;
            locks[spareIndex] = &impl.presentation.spareSubmitLock;
#endif
            for (size_t i = 0; i < natives.size(); ++i)
            {
                if (locks[i] == nullptr)
                {
                    continue;
                }
                *locks[i] = i == spareIndex && natives[i] != VK_NULL_HANDLE ? &impl.submitLocks[i] : nullptr;
                for (size_t j = 0; j < natives.size(); ++j)
                {
                    if (j != i && natives[i] != VK_NULL_HANDLE && natives[j] == natives[i])
                    {
                        // The lowest index of the queues sharing the VkQueue owns the lock they all take.
                        *locks[i] = &impl.submitLocks[std::min(i, j)];
                        break;
                    }
                }
            }
        }

        VkSemaphoreSubmitInfo nextProgressSignal(const QueueImpl& queue)
        {
            VkSemaphoreSubmitInfo progress{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
            progress.semaphore = queue.progress.semaphore;
            progress.value = queue.progress.value.load(std::memory_order_relaxed) + 1;
            progress.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            return progress;
        }

#if defined(ROJORHI_VULKAN_PRESENTS)
        thread_local const ComputeHandoffCheckpoint* ComputeHandoffCheckpoint::s_checkpoint = nullptr;

        ComputeHandoffCheckpoint::ComputeHandoffCheckpoint(void (*checkpoint)(void*) noexcept, void* context) noexcept
            : m_checkpoint(checkpoint), m_context(context)
        {
            s_checkpoint = this;
        }

        ComputeHandoffCheckpoint::~ComputeHandoffCheckpoint()
        {
            s_checkpoint = nullptr;
        }

        void ComputeHandoffCheckpoint::reach() noexcept
        {
            if (s_checkpoint != nullptr)
            {
                s_checkpoint->m_checkpoint(s_checkpoint->m_context);
            }
        }
#endif

        std::array<std::unique_lock<std::mutex>, 2> lockSubmitQueues(
            QueueImpl& queue, [[maybe_unused]] VkPipelineStageFlags2 swapchainBarrierStages, bool hasCallerWork
        )
        {
            std::array<std::unique_lock<std::mutex>, 2> locks;
            std::mutex* spareLock = nullptr;
#if defined(ROJORHI_VULKAN_PRESENTS)
            if (queue.type == QueueType::Compute && swapchainBarrierStages != 0)
            {
                spareLock = queue.device->presentation.spareSubmitLock;
                if (spareLock != nullptr)
                {
                    ComputeHandoffCheckpoint::reach();
                    locks[0] = std::unique_lock(*spareLock);
                }
            }
#endif
            if (hasCallerWork && queue.submitLock != nullptr && queue.submitLock != spareLock)
            {
                locks[1] = std::unique_lock(*queue.submitLock);
            }
            return locks;
        }

        void submitNative(
            QueueImpl& queue,
            std::span<const VkSemaphoreSubmitInfo> wait,
            std::span<const VkSemaphoreSubmitInfo> signal,
            std::span<const VkCommandBufferSubmitInfo> buffers,
            bool signalProgress,
            std::string_view entry,
            [[maybe_unused]] VkPipelineStageFlags2 swapchainBarrierStages
        )
        {
            DeviceImpl& device = *queue.device;
            const bool hasCallerWork = !wait.empty() || !signal.empty() || !buffers.empty() || signalProgress;
#if defined(ROJORHI_VULKAN_PRESENTS)
            if (queue.type == QueueType::Graphics && device.presentation.spareQueue != VK_NULL_HANDLE)
            {
                submitGraphicsWithAcquires(queue, wait, signal, buffers, entry);
                return;
            }
            // The first barrier on an acquired image starts in Undefined (VU-rojo-present-0014).
            // Copy barriers keep General on both sides (VU-rojo-sync-0026), so only Compute needs the handoff.
            if (queue.type == QueueType::Compute && swapchainBarrierStages != 0)
            {
                wait = submitSpareAcquires(device, wait, swapchainBarrierStages);
            }
#endif
            if (!hasCallerWork && wait.empty())
            {
                return;
            }
            const VkSemaphoreSubmitInfo progress = signalProgress ? nextProgressSignal(queue) : VkSemaphoreSubmitInfo{};
            if (const VkResult result = submitNative(device, queue.native, nullptr, wait, signal, buffers, signalProgress ? &progress : nullptr);
                result != VK_SUCCESS)
            {
                requireSuccess(result, "vkQueueSubmit2 in {}", entry);
            }
            if (signalProgress)
            {
                queue.progress.value.store(progress.value, std::memory_order_relaxed);
            }
        }

        VkResult submitNative(
            DeviceImpl& device,
            VkQueue native,
            std::mutex* submitLock,
            std::span<const VkSemaphoreSubmitInfo> wait,
            std::span<const VkSemaphoreSubmitInfo> signal,
            std::span<const VkCommandBufferSubmitInfo> buffers,
            const VkSemaphoreSubmitInfo* progress
        )
        {
            std::array<VkSubmitInfo2, 2> infos{ VkSubmitInfo2{ VK_STRUCTURE_TYPE_SUBMIT_INFO_2 }, VkSubmitInfo2{ VK_STRUCTURE_TYPE_SUBMIT_INFO_2 } };
            infos[0].waitSemaphoreInfoCount = static_cast<uint32_t>(wait.size());
            infos[0].pWaitSemaphoreInfos = wait.data();
            infos[0].commandBufferInfoCount = static_cast<uint32_t>(buffers.size());
            infos[0].pCommandBufferInfos = buffers.data();
            infos[0].signalSemaphoreInfoCount = static_cast<uint32_t>(signal.size());
            infos[0].pSignalSemaphoreInfos = signal.data();
            infos[1].signalSemaphoreInfoCount = 1;
            infos[1].pSignalSemaphoreInfos = progress;
            const uint32_t count = progress != nullptr ? 2u : 1u;
            std::unique_lock<std::mutex> lock;
            if (submitLock != nullptr)
            {
                lock = std::unique_lock(*submitLock);
            }
            const VkResult result = device.vkd.vkQueueSubmit2(native, count, infos.data(), VK_NULL_HANDLE);
            core::DeviceCounts::add(device.core.counts().nativeSubmitCalls);
            return result;
        }

        bool waitSemaphore(DeviceImpl& impl, VkSemaphore semaphore, uint64_t value, uint64_t timeoutNs, std::string_view entry)
        {
            VkSemaphoreWaitInfo info{ VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
            info.semaphoreCount = 1;
            info.pSemaphores = &semaphore;
            info.pValues = &value;
            const VkResult result = impl.vkd.vkWaitSemaphores(impl.device, &info, timeoutNs);
            core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
            if (result == VK_TIMEOUT)
            {
                return false;
            }
            requireSuccess(result, "vkWaitSemaphores in {}", entry);
            return true;
        }

        void retireFence(void* context, core::FenceRecord& record)
        {
            if (record.native == nullptr)
            {
                return;
            }
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            // The semaphore moves to the kept list; a queue may still wait on or signal it.
            const VkSemaphore semaphore = semaphoreOf(record.native);
            record.native = nullptr;
            impl.frames.keep(impl, semaphore);
            impl.frames.releasePassed(impl);
        }

        void waitFrame(void* context, uint64_t frame)
        {
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            waitSemaphore(impl, impl.frames.semaphore(), frame, UINT64_MAX, "Device::beginFrame");
        }

        void reuseSlot(void* context, uint32_t slot)
        {
            // The frame wait before it has proven the slot's work complete, the compute and copy work the frame joined
            // included.
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            impl.lists.reset(impl, slot);
            impl.frames.releasePassed(impl);
#if defined(ROJORHI_VULKAN_PRESENTS)
            if (const Result<void> retired = vulkan::retireSwapchains(impl, impl.core.frameNumber() - impl.core.framesInFlight()); !retired)
            {
                ROJORHI_LOG_ERROR("{}", retired.error().message);
            }
#endif
        }
    } // namespace vulkan

    void Device::beginFrame() noexcept
    {
        // The core waits for the frame whose slot it reuses through the waitFrame hook, after its own checks.
        DeviceImpl::of(*this).core.beginFrame();
    }

    void Device::endFrame() noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        impl.core.endFrame();
        VkSemaphoreSubmitInfo signal{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
        signal.semaphore = impl.frames.semaphore();
        signal.value = impl.core.frameNumber();
        signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        QueueImpl& graphics = impl.queues[static_cast<size_t>(QueueType::Graphics)];
#if defined(ROJORHI_VULKAN_PRESENTS)
        auto& presentation = impl.presentation;
        if (presentation.spareQueue != VK_NULL_HANDLE)
        {
            // Earlier graphics batches join Compute and Copy via caller fences (VU-rojo-device-0006).
            // The frame signal also follows the spare acquire handoffs. Staged uploads wait before creation returns.
            {
                const std::lock_guard lock(presentation.graphicsQueueLock);
                vulkan::submitGraphicsWithAcquires(graphics, {}, { &signal, 1 }, {}, "Device::endFrame");
            }
            presentation.submittedFrame.store(signal.value, std::memory_order_release);
            return;
        }
#endif
        // Without a spare, use the submit lock for any aliases of the graphics queue.
        const auto locks = vulkan::lockSubmitQueues(graphics, 0);
        vulkan::submitNative(graphics, {}, { &signal, 1 }, {}, false, "Device::endFrame");
#if defined(ROJORHI_VULKAN_PRESENTS)
        impl.presentation.submittedFrame.store(signal.value, std::memory_order_release);
#endif
    }

    Result<Fence> Device::createFence(uint64_t initial, std::string_view label) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::FenceRecord record = core::prepareFence(initial, label);
        Result<VkSemaphore> semaphore = vulkan::createTimeline(impl, initial, record.label);
        if (!semaphore)
        {
            return std::unexpected(std::move(semaphore.error()));
        }
        record.native = *semaphore;
        const Fence handle = impl.core.pool<Fence>().allocate(std::move(record));
        if (handle.bits == 0)
        {
            // The record was not taken, so the semaphore is still this call's.
            impl.vkd.vkDestroySemaphore(impl.device, *semaphore, nullptr);
            return std::unexpected(core::tableFull("fence", impl.core.pool<Fence>().capacity()));
        }
        return handle;
    }

    uint64_t Device::completedValue(Fence fence) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        // The handle rules fire before the payload is read; the pin keeps the semaphore through a destroy on another
        // thread.
        const core::FencePin pin = core::admitQuery(impl.core, fence);
        if (!pin)
        {
            return 0;
        }
        const VkSemaphore semaphore = semaphoreOf(pin.native());
        uint64_t completed = 0;
        vulkan::requireSuccess(impl.vkd.vkGetSemaphoreCounterValue(impl.device, semaphore, &completed), "vkGetSemaphoreCounterValue in Device::completedValue");
        // The core counts the native read and tells the validation tracker what the value orders complete.
        return core::closeQuery(impl.core, pin, fence, completed);
    }

    bool Device::wait(FenceValue value, uint64_t timeoutNs) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        // VU-rojo-queue-0008; a value the core already saw reached needs no native wait. The pin keeps the semaphore
        // through a destroy on another thread, and the wait closes through it, never through the handle.
        core::AdmittedWait admitted = core::admitWait(impl.core, value, timeoutNs);
        if (admitted.reached || !admitted.pin)
        {
            return admitted.reached;
        }
        const VkSemaphore semaphore = semaphoreOf(admitted.pin.native());
        if (!vulkan::waitSemaphore(impl, semaphore, value.value, timeoutNs, "Device::wait"))
        {
            return false;
        }
        // Publishes the reached value to the validation tracker.
        core::closeWait(impl.core, admitted.pin, value);
        return true;
    }

    void Device::destroy(Fence fence) noexcept
    {
        // The fence's retirement keeps its semaphore until every queue has passed the submissions made before this call.
        core::destroyFence(DeviceImpl::of(*this).core, fence);
    }
} // namespace rojoRHI
