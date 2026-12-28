//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanQueue.cpp
/// @brief Implements Vulkan submission, fence waits and signals, the sparse stub and submission timing; `VulkanDevice.h` and `SubmitTiming.h` declare them.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanDevice.h"

#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Fences.h"
#include "Core/Memory.h"
#include "Core/Recording.h"
#include "Core/Swapchains.h"
#include "Core/Tracker/References.h"
#include "Core/Tracker/Tracker.h"
#include "SubmitTiming.h"
#include "VulkanCommon.h"
#include "VulkanRecording.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace rojoRHI {
    void Queue::submit(std::span<const CommandList> lists, std::span<const FenceValue> wait, std::span<const FenceValue> signal) noexcept
    {
        QueueImpl& queue = QueueImpl::of(*this);
        DeviceImpl& device = *queue.device;
        core::DeviceCore& core = device.core;
        core::submitLists(core, queue.type, lists);
#if defined(ROJORHI_VULKAN_SETS)
        uint64_t descriptorWrites = 0;
        for (const CommandList list : lists)
        {
            descriptorWrites += CommandListImpl::of(list).native.descriptorWrites;
        }
        if (descriptorWrites != 0)
        {
            core::DeviceCounts::add(core.counts().descriptorWrites, descriptorWrites);
        }
#endif
        VkPipelineStageFlags2 swapchainBarrierStages = 0;
#if defined(ROJORHI_VULKAN_PRESENTS)
        if (queue.type == QueueType::Compute)
        {
            for (const CommandList list : lists)
            {
                swapchainBarrierStages |= CommandListImpl::of(list).native.swapchainBarrierStages;
            }
        }
#endif
        {
            const bool hasCallerWork =
                !lists.empty() || !signal.empty() ||
                (queue.type == QueueType::Graphics ? std::ranges::any_of(wait, [](const FenceValue& entry) { return entry.value != 0; }) : !wait.empty());
            const auto locks = vulkan::lockSubmitQueues(queue, swapchainBarrierStages, hasCallerWork);
            // Take any submit locks before the validation tracker lock, which covers replay and native submission.
            const core::TrackerLock tracked = core::lockTracker(core);
            core::checkSubmitRecords(core, wait, signal);
            core::replayLists(core, queue.type, lists, wait, signal, tracked);
            // The signals are recorded before the queue can reach them, so a value completedValue observes is never above
            // the greatest value submitted for signal (VU-rojo-queue-0008 reads both).
            core::recordSignals(core, signal, core::SignalCompletion::Later);
            // Every list goes in one call, after any prerecorded acquire barriers and between the waits and the signals.
            queue.buffers.clear();
            for (const CommandList list : lists)
            {
                const vulkan::ListNative& native = CommandListImpl::of(list).native;
                VkCommandBufferSubmitInfo info{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO };
                info.commandBuffer = native.commands;
                queue.buffers.push_back(info);
            }
            // checkSubmit has accepted every fence, so their semaphores are read without a lock. The queue's vectors keep
            // their storage, and calls on one queue are serialized by the caller.
            queue.waits.clear();
            for (const FenceValue& entry : wait)
            {
                // Every fence has reached zero, so a wait for it orders nothing.
                if (entry.value == 0)
                {
                    continue;
                }
                VkSemaphoreSubmitInfo info{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
                info.semaphore = static_cast<VkSemaphore>(core.pool<Fence>().native(entry.fence));
                info.value = entry.value;
                info.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                queue.waits.push_back(info);
            }
            queue.signals.clear();
            for (const FenceValue& entry : signal)
            {
                VkSemaphoreSubmitInfo info{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
                info.semaphore = static_cast<VkSemaphore>(core.pool<Fence>().native(entry.fence));
                info.value = entry.value;
                info.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                queue.signals.push_back(info);
            }
            // The frame signal follows the frame's graphics submissions. Their fence waits join Compute and Copy
            // command-list submissions (VU-rojo-device-0006). A fence-only Compute or Copy submission joins no frame,
            // and a join through one of several signals leaves the other signals unordered. Either submission adds a
            // second batch whose queue progress signal follows the caller's signals. A destroyed fence's semaphore
            // is kept until the queue passes this point.
            const bool joined = !lists.empty() && signal.size() <= 1;
            const bool signalsProgress = queue.type != QueueType::Graphics && !joined && (!wait.empty() || !signal.empty());
            vulkan::submitNative(queue, queue.waits, queue.signals, queue.buffers, signalsProgress, "Queue::submit", swapchainBarrierStages);
        }
        if (!lists.empty())
        {
            if (vulkan::SubmitTimingState* timing = queue.timing.load(std::memory_order_relaxed))
            {
                std::atomic_thread_fence(std::memory_order_acquire);
                vulkan::noteSubmitTiming(*timing, lists);
            }
        }
        // The objects the lists name stay counted until replay has read them; the counts go outside the tracker's lock.
        core::releaseSubmitted(lists);
    }

    // A non-empty batch names a sparse resource, which the Vulkan backend cannot yet create.
    void Queue::mapTiles(std::span<const TileMapping> mappings) noexcept
    {
        const QueueImpl& queue = QueueImpl::of(*this);
        core::mapTiles(queue.device->core, queue.type, mappings);
        if (mappings.empty())
        {
            return;
        }
        // When a spare exists, take graphicsQueueLock with a blocking lock around vkQueueBindSparse on the graphics VkQueue.
        // The lock orders the bind with endFrame. Chapter 01 serializes mapTiles with submit and present on the queue.
        // Chain the bind's completion into subsequent graphics batches.
        vulkan::notImplemented("Queue::mapTiles");
    }
} // namespace rojoRHI

namespace rojoRHI::vulkan {
    namespace {
        constexpr std::array<std::string_view, 3> kTypeNames = { "graphics", "compute", "copy" };
        constexpr uint64_t kDrainTimeoutNs = 60'000'000'000;
        constexpr auto kQueryPollInterval = std::chrono::nanoseconds(1'000'000);
        constexpr uint32_t kBlockQueries = SubmitTimingState::kPairs * 2;

        uint32_t firstQuery(uint64_t pair)
        {
            return static_cast<uint32_t>(pair % SubmitTimingState::kPairs) * 2;
        }

        SubmitQueryBlock& createQueryBlock(const DeviceImpl& impl, SubmitTimingState& timing)
        {
            auto& block = *timing.queryBlocks.emplace_back(std::make_unique<SubmitQueryBlock>());
            VkQueryPoolCreateInfo info{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
            info.queryType = VK_QUERY_TYPE_TIMESTAMP;
            info.queryCount = kBlockQueries;
            const std::string name =
                std::format("rojorhi.queue.{}.submitTiming.queries.{}", kTypeNames[static_cast<size_t>(timing.queue)], timing.queryBlocks.size() - 1);
            requireSuccess(impl.vkd.vkCreateQueryPool(impl.device, &info, nullptr, &block.pool), "vkCreateQueryPool for {}", name);
            setName(impl.vki, impl.device, VK_OBJECT_TYPE_QUERY_POOL, reinterpret_cast<uint64_t>(block.pool), name.c_str());
            return block;
        }

        VkQueryPool queryPoolForClaim(const DeviceImpl& impl, SubmitTimingState& timing, uint64_t pair)
        {
            const uint64_t generation = pair / SubmitTimingState::kPairs;
            SubmitQueryBlock* current = timing.currentQueries.load(std::memory_order_acquire);
            if (current->generation.load(std::memory_order_acquire) == generation)
            {
                return current->pool;
            }

            const std::lock_guard lock(timing.queryBlocksMutex);
            current = timing.currentQueries.load(std::memory_order_relaxed);
            const uint64_t currentGeneration = current->generation.load(std::memory_order_relaxed);
            const uint64_t frame = impl.core.frameNumber();
            SubmitQueryBlock* reusable = nullptr;
            for (const auto& block : timing.queryBlocks)
            {
                const uint64_t previous = block->generation.load(std::memory_order_relaxed);
                if (previous == generation)
                {
                    return block->pool;
                }
                // BeginFrame already waited for this frame. Keep the preceding generation, whose tail can still report.
                if (previous + 1 < generation && block->closedFrame != 0 && frame - block->closedFrame >= impl.core.framesInFlight())
                {
                    reusable = block.get();
                }
            }

            // With a steady list count that crosses the same number of boundaries each frame, block demand settles
            // within framesInFlight + 1 frames, which the benchmark's warm-up covers.
            SubmitQueryBlock& block = reusable != nullptr ? *reusable : createQueryBlock(impl, timing);
            // Reset the block before publishing the generation to clear availability from any prior use.
            impl.vkd.vkResetQueryPool(impl.device, block.pool, 0, kBlockQueries);
            block.generation.store(generation, std::memory_order_release);
            if (generation > currentGeneration)
            {
                current->closedFrame = frame;
                block.closedFrame = 0;
                timing.currentQueries.store(&block, std::memory_order_release);
            }
            else
            {
                block.closedFrame = frame;
            }
            return block.pool;
        }

        VkResult calibrate(const DeviceImpl& impl, const SubmitTimingState& timing, SubmitCalibration& calibration)
        {
            constexpr std::array clocks{
                VkCalibratedTimestampInfoKHR{ VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, nullptr, VK_TIME_DOMAIN_DEVICE_KHR },
                VkCalibratedTimestampInfoKHR{ VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, nullptr, VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR },
            };
            std::array<uint64_t, clocks.size()> ticks{};
            uint64_t maxDeviation = 0;
            const VkResult result =
                timing.getCalibratedTimestamps(impl.device, static_cast<uint32_t>(clocks.size()), clocks.data(), ticks.data(), &maxDeviation);
            calibration = { .gpu = ticks[0], .cpu = ticks[1] };
            return result;
        }

        std::unique_ptr<SubmitTimingState> createState(QueueImpl& queue, SubmitTimingCallback callback, void* user)
        {
            DeviceImpl& impl = *queue.device;
            auto timing = std::make_unique<SubmitTimingState>();
            timing->queue = queue.type;
            timing->callback = callback;
            timing->user = user;
            timing->validBits = impl.timestamps.validBits(queue.type);
            timing->gpuTicksPerSecond = impl.timestamps.frequency(queue.type);
            const std::string name = std::format("rojorhi.queue.{}.submitTiming", kTypeNames[static_cast<size_t>(queue.type)]);

            // Resolve the spelling enabled by the floor, leaving ordinary device creation independent of the seam.
            const bool khr = impl.floor.extensions.calibratedTimestamps;
            const char* domainsName = khr ? "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR" : "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT";
            const auto getDomains =
                reinterpret_cast<PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR>(impl.loader.vkGetInstanceProcAddr(impl.instance, domainsName));
            const char* calibrateName = khr ? "vkGetCalibratedTimestampsKHR" : "vkGetCalibratedTimestampsEXT";
            timing->getCalibratedTimestamps = reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(impl.vki.vkGetDeviceProcAddr(impl.device, calibrateName));
            if (getDomains == nullptr || timing->getCalibratedTimestamps == nullptr)
            {
                requireSuccess(VK_ERROR_EXTENSION_NOT_PRESENT, "{} needs {} and {}", name, domainsName, calibrateName);
            }
            const auto domains =
                enumerate<VkTimeDomainKHR>(domainsName, [&](uint32_t* count, VkTimeDomainKHR* data) { return getDomains(impl.physical, count, data); });
            if (!domains)
            {
                requireSuccess(VK_ERROR_INITIALIZATION_FAILED, "{}: {}", name, domains.error().message);
            }
            if (std::ranges::find(*domains, VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR) == domains->end())
            {
                requireSuccess(VK_ERROR_FEATURE_NOT_PRESENT, "{} needs VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR", name);
            }
            if (timing->gpuTicksPerSecond == 0.0)
            {
                return timing;
            }
#if defined(_WIN32)
            LARGE_INTEGER cpuFrequency{};
            QueryPerformanceFrequency(&cpuFrequency);
            timing->cpuTicksPerSecond = static_cast<double>(cpuFrequency.QuadPart);
#else
            requireSuccess(VK_ERROR_FEATURE_NOT_PRESENT, "{} needs QueryPerformanceCounter", name);
#endif
            requireSuccess(calibrate(impl, *timing, timing->calibration), "{} for {}", calibrateName, name);
            SubmitQueryBlock& block = createQueryBlock(impl, *timing);
            impl.vkd.vkResetQueryPool(impl.device, block.pool, 0, kBlockQueries);
            timing->currentQueries.store(&block, std::memory_order_relaxed);
            return timing;
        }

        // A narrow clock needs an anchor near the queries. If the interval between calibrations could hide half a wrap,
        // the remaining timestamps are ambiguous. Keep the new anchor for the next drain.
        bool refreshCalibration(const DeviceImpl& impl, SubmitTimingState& timing)
        {
            if (timing.validBits == 0 || timing.validBits == 64)
            {
                return true;
            }
            SubmitCalibration calibration;
            if (calibrate(impl, timing, calibration) != VK_SUCCESS)
            {
                return false;
            }
            const SubmitCalibration previous = std::exchange(timing.calibration, calibration);
            const double elapsed = static_cast<double>(calibration.cpu - previous.cpu) / timing.cpuTicksPerSecond;
            const double halfWrap = static_cast<double>(uint64_t{ 1 } << (timing.validBits - 1)) / timing.gpuTicksPerSecond;
            return elapsed < halfWrap;
        }

        double cpuSeconds(const SubmitTimingState& timing, uint64_t ticks)
        {
            // Sign-extend the difference at the queue family's timestamp width, so a wrap between the two is harmless.
            const uint32_t shift = 64 - timing.validBits;
            const int64_t sinceCalibration = static_cast<int64_t>((ticks - timing.calibration.gpu) << shift) >> shift;
            return static_cast<double>(timing.calibration.cpu) / timing.cpuTicksPerSecond + static_cast<double>(sinceCalibration) / timing.gpuTicksPerSecond;
        }

        VkResult readQuery(const DeviceImpl& impl, VkQueryPool pool, uint32_t query, std::array<uint64_t, 2>& data)
        {
            constexpr VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
            return impl.vkd.vkGetQueryPoolResults(impl.device, pool, query, 1, sizeof(data), data.data(), sizeof(data), flags);
        }

        std::optional<std::array<uint64_t, 2>> awaitTimestamps(
            const DeviceImpl& impl, SubmitTimingState& timing, const PendingSubmission& entry, uint64_t timeoutNs
        )
        {
            using Clock = std::chrono::steady_clock;
            const auto deadline = Clock::now() + std::chrono::nanoseconds(timeoutNs);
            do
            {
                {
                    const std::lock_guard lock(timing.queryBlocksMutex);
                    if (timing.claimed.load(std::memory_order_relaxed) > std::min(entry.startPair, entry.endPair) + SubmitTimingState::kPairs)
                    {
                        return std::nullopt;
                    }
                    std::array<uint64_t, 2> start{};
                    std::array<uint64_t, 2> end{};
                    const VkResult startResult = readQuery(impl, entry.startPool, firstQuery(entry.startPair), start);
                    const VkResult endResult = readQuery(impl, entry.endPool, firstQuery(entry.endPair) + 1, end);
                    if ((startResult != VK_SUCCESS && startResult != VK_NOT_READY) || (endResult != VK_SUCCESS && endResult != VK_NOT_READY))
                    {
                        return std::nullopt;
                    }
                    if (start[1] != 0 && end[1] != 0)
                    {
                        return std::array{ start[0], end[0] };
                    }
                }
                const auto now = Clock::now();
                if (now >= deadline)
                {
                    break;
                }
                std::this_thread::sleep_until(std::min(deadline, now + kQueryPollInterval));
            } while (Clock::now() < deadline);
            return std::nullopt;
        }

        void report(const DeviceImpl& impl, SubmitTimingState& timing, const PendingSubmission& entry, uint64_t timeoutNs, bool& calibrated)
        {
            SubmitTime time{ .queue = timing.queue, .serial = entry.serial, .gpuStartSeconds = 0.0, .gpuEndSeconds = 0.0, .failed = true };
            // On a wrap of the query ring, an earlier claim can be submitted after a later one. Require that both
            // results are from the requested claims, even when acquisition and submission order differ.
            if (calibrated && entry.timed && timing.writers[entry.startPair % SubmitTimingState::kPairs] == entry.startPair &&
                timing.writers[entry.endPair % SubmitTimingState::kPairs] == entry.endPair)
            {
                if (const auto ticks = awaitTimestamps(impl, timing, entry, timeoutNs))
                {
                    const auto [start, end] = *ticks;
                    calibrated = refreshCalibration(impl, timing);
                    if (const std::optional<uint64_t> duration = scopeDuration(start, end, timing.validBits);
                        calibrated && duration && *duration < (uint64_t{ 1 } << (timing.validBits - 1)))
                    {
                        time.gpuStartSeconds = cpuSeconds(timing, start);
                        time.gpuEndSeconds = time.gpuStartSeconds + static_cast<double>(*duration) / timing.gpuTicksPerSecond;
                        time.failed = false;
                    }
                }
            }
            timing.callback(timing.user, time);
        }
    } // namespace

    void setSubmitTiming(Queue queue, SubmitTimingCallback callback, void* user)
    {
        QueueImpl& impl = QueueImpl::of(queue);
        // A list acquired under the previous attachment can still write to its pool.
        impl.timing.store(nullptr, std::memory_order_relaxed);
        if (callback == nullptr)
        {
            return;
        }
        // Take ownership of the first block before allocating the rest so teardown can reach every created pool.
        impl.timings.emplace_back();
        impl.timings.back() = createState(impl, callback, user);
        SubmitTimingState& timing = *impl.timings.back();
        if (timing.gpuTicksPerSecond != 0.0)
        {
            const uint32_t framesInFlight = impl.device->core.framesInFlight();
            for (uint32_t i = 0; i < framesInFlight; ++i)
            {
                SubmitQueryBlock& block = createQueryBlock(*impl.device, timing);
                // The unsigned reuse checks see an unused block as generation -1, closed a full frame window before zero.
                block.generation.store(UINT64_MAX, std::memory_order_relaxed);
                block.closedFrame = uint64_t{ 0 } - framesInFlight;
            }
        }
        impl.timing.store(&timing, std::memory_order_release);
    }

    void drainSubmitTiming(Queue queue)
    {
        drainSubmitTiming(queue, kDrainTimeoutNs);
    }

    void drainSubmitTiming(Queue queue, uint64_t timeoutNs)
    {
        const QueueImpl& impl = QueueImpl::of(queue);
        SubmitTimingState* timing = impl.timing.load(std::memory_order_acquire);
        if (timing == nullptr || timing->count == 0)
        {
            return;
        }
        bool calibrated = true;
        while (timing->count > 0)
        {
            const PendingSubmission entry = timing->pending[timing->head];
            timing->head = (timing->head + 1) % SubmitTimingState::kPendingSubmissions;
            --timing->count;
            report(*impl.device, *timing, entry, timeoutNs, calibrated);
        }
        for (uint64_t serial = std::exchange(timing->overflowFrom, 0); serial != 0 && serial <= timing->serial; ++serial)
        {
            report(*impl.device, *timing, PendingSubmission{ .serial = serial }, timeoutNs, calibrated);
        }
    }

    void beginSubmitTiming(CommandListImpl& list)
    {
        ListNative& native = list.native;
        DeviceImpl& impl = deviceOf(list);
        SubmitTimingState* timing = impl.queues[static_cast<size_t>(native.type)].timing.load(std::memory_order_relaxed);
        native.submitTiming = nullptr;
        if (timing == nullptr)
        {
            return;
        }
        // See the pool published by the release store at attachment.
        std::atomic_thread_fence(std::memory_order_acquire);
        if (timing->gpuTicksPerSecond == 0.0)
        {
            return;
        }
        native.submitTiming = timing;
        native.submitPair = timing->claimed.fetch_add(1, std::memory_order_relaxed);
        native.submitQueries = queryPoolForClaim(impl, *timing, native.submitPair);
        const uint32_t first = firstQuery(native.submitPair);
        // ALL_COMMANDS matches the scope timer and places the timestamp after earlier commands on this queue.
        impl.vkd.vkCmdWriteTimestamp2(native.commands, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, native.submitQueries, first);
    }

    void endSubmitTiming(CommandListImpl& list)
    {
        const ListNative& native = list.native;
        if (native.submitTiming != nullptr)
        {
            deviceOf(list).vkd.vkCmdWriteTimestamp2(
                native.commands, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, native.submitQueries, firstQuery(native.submitPair) + 1
            );
        }
    }

    void noteSubmitTiming(SubmitTimingState& timing, std::span<const CommandList> lists)
    {
        const uint64_t serial = ++timing.serial;
        // Even a submission beyond the pending ring can supersede an earlier logical pair.
        for (const CommandList list : lists)
        {
            const ListNative& native = CommandListImpl::of(list).native;
            if (native.submitTiming == &timing)
            {
                timing.writers[native.submitPair % SubmitTimingState::kPairs] = native.submitPair;
            }
        }
        if (timing.count == SubmitTimingState::kPendingSubmissions)
        {
            if (timing.overflowFrom == 0)
            {
                timing.overflowFrom = serial;
            }
            return;
        }
        const ListNative& first = CommandListImpl::of(lists.front()).native;
        const ListNative& last = CommandListImpl::of(lists.back()).native;
        timing.pending[(timing.head + timing.count) % SubmitTimingState::kPendingSubmissions] = PendingSubmission{
            .serial = serial,
            .startPair = first.submitPair,
            .endPair = last.submitPair,
            .startPool = first.submitQueries,
            .endPool = last.submitQueries,
            .timed = first.submitTiming == &timing && last.submitTiming == &timing,
        };
        ++timing.count;
    }

    void destroySubmitTimings(DeviceImpl& impl)
    {
        for (QueueImpl& queue : impl.queues)
        {
            for (const auto& timing : queue.timings)
            {
                if (timing)
                {
                    for (const auto& block : timing->queryBlocks)
                    {
                        impl.vkd.vkDestroyQueryPool(impl.device, block->pool, nullptr);
                    }
                }
            }
        }
    }
} // namespace rojoRHI::vulkan
