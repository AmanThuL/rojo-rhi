//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanSubmitTimingTests.cpp
/// @brief Tests the Vulkan backend's submission timing seam: one report per submission with lists, its times and its costs.
//----------------------------------------------------------------------------------------------------------------------
#if defined(_WIN32)

#include <rojoRHI/RHI.h>

#include "SubmitTiming.h"
#include "Support/RequireCreated.h"
#include "VulkanDevice.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kFramesInFlight = 2;
    constexpr uint64_t kFrameTimeoutNs = 60'000'000'000;

    // Long enough to take measurable GPU time.
    constexpr uint64_t kRegion = uint64_t{ 1 } << 20;

    constexpr uint32_t kPattern = 0x01020304u;

    // In seconds: the calibration's error, which is far below a millisecond on hardware.
    constexpr double kWindowSlack = 0.01;

    // In seconds: the difference of the two queues' calibrations.
    constexpr double kQueueSlack = 0.005;

    Device makeDevice()
    {
        Result<Device> device = createDevice({ .framesInFlight = kFramesInFlight, .pipelineCacheData = false });
        REQUIRE(device.has_value());
        // `setSubmitTiming` aborts on a device without calibrated timestamps.
        if (!device->capabilities().scopeTimings)
        {
            destroyDevice(*device);
            SKIP("the device reports no scope timings");
        }
        return *device;
    }

    // Prove the frame is complete before a later beginFrame can reuse its slot.
    void finishFrame(Device device)
    {
        device.endFrame();
        DeviceImpl& impl = DeviceImpl::of(device);
        REQUIRE(vulkan::waitSemaphore(impl, impl.frames.semaphore(), impl.core.frameNumber(), kFrameTimeoutNs, "submit timing test frame"));
    }

    struct QueryRead
    {
        VkQueryPool pool = VK_NULL_HANDLE;
        uint32_t firstQuery = 0;
        uint32_t queryCount = 0;
    };

    struct Recorder
    {
        std::vector<vulkan::SubmitTime> times;
        std::vector<std::thread::id> threads;
        const std::vector<QueryRead>* reads = nullptr;
        std::vector<size_t> readsAtReport;
    };

    void record(void* user, const vulkan::SubmitTime& time)
    {
        auto& recorder = *static_cast<Recorder*>(user);
        recorder.times.push_back(time);
        recorder.threads.push_back(std::this_thread::get_id());
        if (recorder.reads != nullptr)
        {
            recorder.readsAtReport.push_back(recorder.reads->size());
        }
    }

    // The time base of the seam's reports.
    double cpuSeconds()
    {
        LARGE_INTEGER ticks = {};
        LARGE_INTEGER frequency = {};
        QueryPerformanceCounter(&ticks);
        QueryPerformanceFrequency(&frequency);
        return static_cast<double>(ticks.QuadPart) / static_cast<double>(frequency.QuadPart);
    }

    // The returned list is already ended.
    CommandList filled(Device device, QueueType type, Buffer target, uint64_t region)
    {
        CommandList list = device.acquireCommandList(type, "test.list");
        list.fillBuffer(target, region * kRegion, kRegion, kPattern);
        list.end();
        return list;
    }

    Buffer fillTarget(Device device, uint64_t regions)
    {
        return test::requireCreated(
            device.createBuffer({ .size = regions * kRegion, .usage = BufferUsage::ShaderWrite, .label = "test.target" }), "target buffer"
        );
    }

    struct QueryAvailabilityProbe
    {
        explicit QueryAvailabilityProbe(DeviceImpl& impl) : entry(impl.vkd.vkGetQueryPoolResults), native(entry)
        {
            s_probe = this;
            entry = read;
        }

        ~QueryAvailabilityProbe()
        {
            entry = native;
            s_probe = nullptr;
        }

        size_t unavailableReads = 0;

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL
        read(VkDevice device, VkQueryPool pool, uint32_t first, uint32_t count, size_t size, void* data, VkDeviceSize stride, VkQueryResultFlags flags)
        {
            CHECK(flags == (VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT));
            // Hide just the first submission's end query. The second submission can still complete.
            if (first == 1 && count == 1 && size >= 2 * sizeof(uint64_t))
            {
                ++s_probe->unavailableReads;
                static_cast<uint64_t*>(data)[1] = 0;
                return VK_NOT_READY;
            }
            return s_probe->native(device, pool, first, count, size, data, stride, flags);
        }

        static inline thread_local QueryAvailabilityProbe* s_probe = nullptr;
        PFN_vkGetQueryPoolResults& entry;
        const PFN_vkGetQueryPoolResults native;
    };

    // Mirrors `firstQuery` in `VulkanQueue.cpp`: each claimed pair occupies two consecutive queries in its block.
    uint32_t firstQuery(uint64_t pair)
    {
        return static_cast<uint32_t>(pair % vulkan::SubmitTimingState::kPairs) * 2;
    }

    struct QueryReadRecorder
    {
        explicit QueryReadRecorder(DeviceImpl& impl) : entry(impl.vkd.vkGetQueryPoolResults), native(entry)
        {
            s_recorder = this;
            entry = read;
        }

        ~QueryReadRecorder()
        {
            entry = native;
            s_recorder = nullptr;
        }

        std::vector<QueryRead> reads;

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL
        read(VkDevice device, VkQueryPool pool, uint32_t first, uint32_t count, size_t size, void* data, VkDeviceSize stride, VkQueryResultFlags flags)
        {
            s_recorder->reads.push_back(QueryRead{ .pool = pool, .firstQuery = first, .queryCount = count });
            return s_recorder->native(device, pool, first, count, size, data, stride, flags);
        }

        static inline thread_local QueryReadRecorder* s_recorder = nullptr;
        PFN_vkGetQueryPoolResults& entry;
        const PFN_vkGetQueryPoolResults native;
    };
} // namespace

TEST_CASE("a timed queue reports one span per submission that names lists, with serials from 1", "[vulkan]")
{
    Device device = makeDevice();
    const Buffer target = fillTarget(device, 5);
    Queue graphics = device.queue(QueueType::Graphics);
    Recorder recorder;
    vulkan::setSubmitTiming(graphics, record, &recorder);
    device.beginFrame();
    vulkan::SubmitTimingState& timing = *QueueImpl::of(graphics).timings.front();
    // Start two claims short of the generation boundary so lists[1] and lists[3] straddle pools and skip lists[2].
    timing.claimed.store(vulkan::SubmitTimingState::kPairs - 2, std::memory_order_relaxed);
    const std::array<CommandList, 4> lists{ filled(device, QueueType::Graphics, target, 0),
                                            filled(device, QueueType::Graphics, target, 1),
                                            filled(device, QueueType::Graphics, target, 2),
                                            filled(device, QueueType::Graphics, target, 3) };
    struct ListClaim
    {
        uint64_t pair = 0;
        VkQueryPool pool = VK_NULL_HANDLE;
    };
    std::array<ListClaim, 4> claims{};
    for (size_t i = 0; i < lists.size(); ++i)
    {
        const vulkan::ListNative& native = CommandListImpl::of(lists[i]).native;
        claims[i] = ListClaim{ .pair = native.submitPair, .pool = native.submitQueries };
    }
    REQUIRE(claims[1].pool != claims[3].pool);
    REQUIRE(claims[3].pair == claims[1].pair + 2);
    // Three submissions: lists[0] alone, lists[1] with lists[3] (across pools, skipping lists[2]), then lists[2] alone.
    graphics.submit(std::span(lists).subspan(0, 1), {}, {});
    graphics.submit(std::array{ lists[1], lists[3] }, {}, {});
    graphics.submit(std::span(lists).subspan(2, 1), {}, {});
    CHECK(recorder.times.empty());
    std::vector<QueryRead> reads;
    {
        QueryReadRecorder readRecorder(DeviceImpl::of(device));
        recorder.reads = &readRecorder.reads;
        vulkan::drainSubmitTiming(graphics);
        recorder.reads = nullptr;
        reads = std::move(readRecorder.reads);
    }
    REQUIRE(recorder.times.size() == 3);
    REQUIRE(recorder.readsAtReport.size() == 3);
    for (size_t i = 0; i < recorder.times.size(); ++i)
    {
        CAPTURE(i);
        CHECK(recorder.times[i].queue == QueueType::Graphics);
        CHECK(recorder.times[i].serial == i + 1);
        CHECK_FALSE(recorder.times[i].failed);
    }
    const auto readsForReport = [&](size_t reportIndex) {
        const size_t begin = reportIndex == 0 ? 0 : recorder.readsAtReport[reportIndex - 1];
        const size_t end = recorder.readsAtReport[reportIndex];
        REQUIRE(begin <= end);
        REQUIRE(end <= reads.size());
        return std::span<const QueryRead>(reads).subspan(begin, end - begin);
    };
    const auto formatReads = [](std::span<const QueryRead> slice) {
        std::string text;
        for (const QueryRead& entry : slice)
        {
            if (!text.empty())
            {
                text += "; ";
            }
            text += std::format("first={} count={}", entry.firstQuery, entry.queryCount);
        }
        return text;
    };
    const auto readCovers = [](std::span<const QueryRead> slice, VkQueryPool pool, uint32_t query) {
        for (const QueryRead& entry : slice)
        {
            if (entry.pool == pool && query >= entry.firstQuery && query - entry.firstQuery < entry.queryCount)
            {
                return true;
            }
        }
        return false;
    };
    struct SingleReport
    {
        size_t reportIndex = 0;
        size_t listIndex = 0;
    };
    for (const SingleReport entry : { SingleReport{ 0, 0 }, SingleReport{ 2, 2 } })
    {
        const std::span<const QueryRead> slice = readsForReport(entry.reportIndex);
        const std::string readQueries = formatReads(slice);
        const uint32_t start = firstQuery(claims[entry.listIndex].pair);
        const uint32_t end = start + 1;
        CAPTURE(entry.reportIndex, entry.listIndex, start, end, readQueries);
        CHECK(readCovers(slice, claims[entry.listIndex].pool, start));
        CHECK(readCovers(slice, claims[entry.listIndex].pool, end));
    }
    {
        const std::span<const QueryRead> slice = readsForReport(1);
        const std::string readQueries = formatReads(slice);
        const uint32_t firstStart = firstQuery(claims[1].pair);
        const uint32_t firstEnd = firstStart + 1;
        const uint32_t lastEnd = firstQuery(claims[3].pair) + 1;
        CAPTURE(firstStart, firstEnd, lastEnd, readQueries);
        CHECK(readCovers(slice, claims[1].pool, firstStart));
        CHECK(readCovers(slice, claims[3].pool, lastEnd));
        CHECK_FALSE(readCovers(slice, claims[1].pool, firstEnd));
    }
    // A drain reports each submission once.
    vulkan::drainSubmitTiming(graphics);
    CHECK(recorder.times.size() == 3);
    finishFrame(device);

    // Serials continue across drains and frames.
    device.beginFrame();
    graphics.submit(std::array{ filled(device, QueueType::Graphics, target, 4) }, {}, {});
    vulkan::drainSubmitTiming(graphics);
    REQUIRE(recorder.times.size() == 4);
    CHECK(recorder.times[3].serial == 4);
    CHECK_FALSE(recorder.times[3].failed);
    finishFrame(device);
    vulkan::setSubmitTiming(graphics, nullptr, nullptr);
    device.destroy(target);
    destroyDevice(device);
}

TEST_CASE("a submission without lists reports nothing", "[vulkan]")
{
    Device device = makeDevice();
    const Buffer target = fillTarget(device, 1);
    const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
    Queue graphics = device.queue(QueueType::Graphics);
    Recorder recorder;
    vulkan::setSubmitTiming(graphics, record, &recorder);
    device.beginFrame();
    const std::array<FenceValue, 1> value{ FenceValue{ fence, 1 } };
    graphics.submit({}, {}, value);
    graphics.submit({}, value, {});
    vulkan::drainSubmitTiming(graphics);
    CHECK(recorder.times.empty());
    // The fence-only submissions took no serial, so the first with a list takes 1.
    graphics.submit(std::array{ filled(device, QueueType::Graphics, target, 0) }, {}, {});
    vulkan::drainSubmitTiming(graphics);
    REQUIRE(recorder.times.size() == 1);
    CHECK(recorder.times[0].serial == 1);
    CHECK_FALSE(recorder.times[0].failed);
    finishFrame(device);
    // Destroyed while attached: the device releases what the seam allocated.
    device.destroy(fence);
    device.destroy(target);
    destroyDevice(device);
}

TEST_CASE("submission spans start no later than they end and share the CPU time base across queues", "[vulkan]")
{
    Device device = makeDevice();
    const Buffer target = fillTarget(device, 2);
    const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
    Queue graphics = device.queue(QueueType::Graphics);
    Queue compute = device.queue(QueueType::Compute);
    Recorder graphicsTimes;
    Recorder computeTimes;
    vulkan::setSubmitTiming(graphics, record, &graphicsTimes);
    vulkan::setSubmitTiming(compute, record, &computeTimes);
    const double before = cpuSeconds();
    device.beginFrame();
    const CommandList first = filled(device, QueueType::Graphics, target, 0);
    const CommandList second = filled(device, QueueType::Compute, target, 1);
    // The compute list waits for the graphics list, then the graphics queue waits for it, which joins it into the frame.
    const std::array<FenceValue, 1> one{ FenceValue{ fence, 1 } };
    const std::array<FenceValue, 1> two{ FenceValue{ fence, 2 } };
    graphics.submit(std::array{ first }, {}, one);
    compute.submit(std::array{ second }, one, two);
    graphics.submit({}, two, {});
    vulkan::drainSubmitTiming(graphics);
    vulkan::drainSubmitTiming(compute);
    const double after = cpuSeconds();
    finishFrame(device);

    REQUIRE(graphicsTimes.times.size() == 1);
    REQUIRE(computeTimes.times.size() == 1);
    const vulkan::SubmitTime& graphicsTime = graphicsTimes.times[0];
    const vulkan::SubmitTime& computeTime = computeTimes.times[0];
    CHECK(graphicsTime.queue == QueueType::Graphics);
    CHECK(computeTime.queue == QueueType::Compute);
    CHECK(graphicsTime.serial == 1);
    CHECK(computeTime.serial == 1);
    for (const vulkan::SubmitTime& time : { graphicsTime, computeTime })
    {
        CAPTURE(time.queue, time.gpuStartSeconds, time.gpuEndSeconds, before, after);
        CHECK_FALSE(time.failed);
        CHECK(time.gpuStartSeconds <= time.gpuEndSeconds);
        // Both queues' times are QueryPerformanceCounter seconds: each span lies within the CPU's window around it.
        CHECK(time.gpuStartSeconds >= before - kWindowSlack);
        CHECK(time.gpuEndSeconds <= after + kWindowSlack);
    }
    CAPTURE(graphicsTime.gpuEndSeconds, computeTime.gpuStartSeconds);
    CHECK(computeTime.gpuStartSeconds >= graphicsTime.gpuEndSeconds - kQueueSlack);
    vulkan::setSubmitTiming(graphics, nullptr, nullptr);
    vulkan::setSubmitTiming(compute, nullptr, nullptr);
    device.destroy(fence);
    device.destroy(target);
    destroyDevice(device);
}

TEST_CASE("the seam's timestamps count no native call", "[vulkan]")
{
    Device device = makeDevice();
    const Buffer target = fillTarget(device, kFramesInFlight + 2);
    Queue graphics = device.queue(QueueType::Graphics);
    uint64_t region = 0;
    // The counts of one list's acquisition, fill, end and submission.
    const auto submitOne = [&] {
        const Counters before = device.counters();
        graphics.submit(std::array{ filled(device, QueueType::Graphics, target, region++) }, {}, {});
        const Counters after = device.counters();
        return Counters{ .nativeCreateCalls = after.nativeCreateCalls - before.nativeCreateCalls,
                         .nativeRecordCalls = after.nativeRecordCalls - before.nativeRecordCalls,
                         .nativeSubmitCalls = after.nativeSubmitCalls - before.nativeSubmitCalls,
                         .nativeHostCalls = after.nativeHostCalls - before.nativeHostCalls,
                         .cpuAllocations = after.cpuAllocations - before.cpuAllocations,
                         .gpuAllocations = after.gpuAllocations - before.gpuAllocations };
    };
    // Once every frame slot's pool holds a list named "test.list", an acquisition creates and names nothing.
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        device.beginFrame();
        (void)submitOne();
        finishFrame(device);
    }
    device.beginFrame();
    const Counters untimed = submitOne();
    finishFrame(device);

    Recorder recorder;
    const Counters beforeAttach = device.counters();
    vulkan::setSubmitTiming(graphics, record, &recorder);
    CHECK(device.counters().nativeCreateCalls == beforeAttach.nativeCreateCalls);
    CHECK(device.counters().nativeSubmitCalls == beforeAttach.nativeSubmitCalls);
    CHECK(device.counters().cpuAllocations == beforeAttach.cpuAllocations);
    CHECK(device.counters().nativeHostCalls == beforeAttach.nativeHostCalls);
    CHECK(device.counters().gpuAllocations == beforeAttach.gpuAllocations);
    device.beginFrame();
    const Counters timed = submitOne();
    const Counters beforeDrain = device.counters();
    vulkan::drainSubmitTiming(graphics);
    CHECK(device.counters().nativeHostCalls == beforeDrain.nativeHostCalls);
    CHECK(device.counters().nativeSubmitCalls == beforeDrain.nativeSubmitCalls);
    finishFrame(device);

    REQUIRE(recorder.times.size() == 1);
    CHECK_FALSE(recorder.times[0].failed);
    CHECK(timed.nativeCreateCalls == untimed.nativeCreateCalls);
    CHECK(timed.nativeRecordCalls == untimed.nativeRecordCalls);
    CHECK(untimed.nativeSubmitCalls == 1);
    CHECK(timed.nativeSubmitCalls == untimed.nativeSubmitCalls);
    CHECK(timed.nativeHostCalls == untimed.nativeHostCalls);
    CHECK(timed.cpuAllocations == untimed.cpuAllocations);
    CHECK(timed.gpuAllocations == untimed.gpuAllocations);
    vulkan::setSubmitTiming(graphics, nullptr, nullptr);
    device.destroy(target);
    destroyDevice(device);
}

TEST_CASE("submission timing reuses preallocated query blocks when successive frames cross generations", "[vulkan]")
{
    Device device = makeDevice();
    Queue graphics = device.queue(QueueType::Graphics);
    Recorder recorder;
    vulkan::setSubmitTiming(graphics, record, &recorder);
    vulkan::SubmitTimingState& timing = *QueueImpl::of(graphics).timings.front();
    REQUIRE(timing.queryBlocks.size() == kFramesInFlight + 1);

    for (uint64_t generation = 0; generation <= kFramesInFlight + 1; ++generation)
    {
        CAPTURE(generation);
        device.beginFrame();
        if (generation != 0)
        {
            // Skip interior query pairs so two real lists can straddle each generation boundary.
            timing.claimed.store(generation * vulkan::SubmitTimingState::kPairs - 1, std::memory_order_relaxed);
        }
        std::array<CommandList, 2> lists;
        for (CommandList& list : lists)
        {
            list = device.acquireCommandList(QueueType::Graphics, "test.list");
            list.end();
        }
        graphics.submit(lists, {}, {});
        finishFrame(device);
        vulkan::drainSubmitTiming(graphics);
        CHECK(timing.queryBlocks.size() == kFramesInFlight + 1);
        REQUIRE(recorder.times.size() == generation + 1);
        CHECK_FALSE(recorder.times.back().failed);
    }
    destroyDevice(device);
}

TEST_CASE("a detached queue reports nothing and its lists write no timestamp", "[vulkan]")
{
    Device device = makeDevice();
    const Buffer target = fillTarget(device, 7);
    const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
    Queue graphics = device.queue(QueueType::Graphics);
    Recorder recorder;
    device.beginFrame();
    vulkan::setSubmitTiming(graphics, record, &recorder);
    const CommandList timed = filled(device, QueueType::Graphics, target, 0);
    CHECK(CommandListImpl::of(timed).native.submitTiming != nullptr);
    graphics.submit(std::array{ timed }, {}, {});
    const CommandList previous = filled(device, QueueType::Graphics, target, 4);
    // Detaching discards the submission not yet reported, and a list acquired afterwards claims no query.
    vulkan::setSubmitTiming(graphics, nullptr, nullptr);
    const CommandList untimed = filled(device, QueueType::Graphics, target, 1);
    CHECK(CommandListImpl::of(untimed).native.submitTiming == nullptr);
    CHECK(QueueImpl::of(graphics).timings.front()->claimed.load() == 2);
    graphics.submit(std::array{ untimed }, {}, {});
    vulkan::drainSubmitTiming(graphics);
    CHECK(recorder.times.empty());

    // A queue never attached reports nothing either, and its lists claim no query. Its fill writes the buffer the graphics
    // fills wrote, so it waits for them: two queues never write one resource at once.
    const CommandList computeList = filled(device, QueueType::Compute, target, 2);
    CHECK(CommandListImpl::of(computeList).native.submitTiming == nullptr);
    const std::array<FenceValue, 1> graphicsDone{ FenceValue{ fence, 1 } };
    graphics.submit({}, {}, graphicsDone);
    const std::array<FenceValue, 1> computeDone{ FenceValue{ fence, 2 } };
    device.queue(QueueType::Compute).submit(std::array{ computeList }, graphicsDone, computeDone);
    graphics.submit({}, computeDone, {});
    vulkan::drainSubmitTiming(device.queue(QueueType::Compute));
    CHECK(recorder.times.empty());

    // Either endpoint can fail: the first was acquired while detached and the last still writes to the old attachment.
    const CommandList early = filled(device, QueueType::Graphics, target, 3);
    vulkan::setSubmitTiming(graphics, record, &recorder);
    const CommandList currentFirst = filled(device, QueueType::Graphics, target, 5);
    const CommandList currentLast = filled(device, QueueType::Graphics, target, 6);
    graphics.submit(std::array{ early, currentLast }, {}, {});
    graphics.submit(std::array{ currentFirst, previous }, {}, {});
    vulkan::drainSubmitTiming(graphics);
    REQUIRE(recorder.times.size() == 2);
    for (size_t i = 0; i < recorder.times.size(); ++i)
    {
        CHECK(recorder.times[i].serial == i + 1);
        CHECK(recorder.times[i].failed);
        CHECK(recorder.times[i].gpuStartSeconds == 0.0);
        CHECK(recorder.times[i].gpuEndSeconds == 0.0);
    }
    finishFrame(device);
    vulkan::setSubmitTiming(graphics, nullptr, nullptr);
    device.destroy(fence);
    device.destroy(target);
    destroyDevice(device);
}

TEST_CASE("drainSubmitTiming reports on the calling thread", "[vulkan]")
{
    Device device = makeDevice();
    const Buffer target = fillTarget(device, 2);
    Queue graphics = device.queue(QueueType::Graphics);
    Recorder recorder;
    vulkan::setSubmitTiming(graphics, record, &recorder);
    device.beginFrame();
    graphics.submit(std::array{ filled(device, QueueType::Graphics, target, 0) }, {}, {});
    graphics.submit(std::array{ filled(device, QueueType::Graphics, target, 1) }, {}, {});
    // Start the drain on a separate thread after submitting, then join before inspecting the callbacks.
    std::thread::id drainer;
    std::thread thread([&] {
        drainer = std::this_thread::get_id();
        vulkan::drainSubmitTiming(graphics);
    });
    thread.join();
    finishFrame(device);
    REQUIRE(recorder.threads.size() == 2);
    CHECK(drainer != std::this_thread::get_id());
    CHECK(recorder.threads[0] == drainer);
    CHECK(recorder.threads[1] == drainer);
    vulkan::setSubmitTiming(graphics, nullptr, nullptr);
    device.destroy(target);
    destroyDevice(device);
}

TEST_CASE("a submit timing availability timeout reports failure and drains the next submission", "[vulkan]")
{
    Device device = makeDevice();
    Queue graphics = device.queue(QueueType::Graphics);
    Recorder recorder;
    vulkan::setSubmitTiming(graphics, record, &recorder);
    device.beginFrame();
    for (uint32_t i = 0; i < 2; ++i)
    {
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        list.end();
        graphics.submit(std::array{ list }, {}, {});
    }
    finishFrame(device);
    {
        QueryAvailabilityProbe probe(DeviceImpl::of(device));
        vulkan::drainSubmitTiming(graphics, 0);
        CHECK(probe.unavailableReads == 1);
    }

    REQUIRE(recorder.times.size() == 2);
    CHECK(recorder.times[0].serial == 1);
    CHECK(recorder.times[0].failed);
    CHECK(recorder.times[0].gpuStartSeconds == 0.0);
    CHECK(recorder.times[0].gpuEndSeconds == 0.0);
    CHECK(recorder.times[1].serial == 2);
    CHECK_FALSE(recorder.times[1].failed);
    vulkan::drainSubmitTiming(graphics);
    CHECK(recorder.times.size() == 2);
    destroyDevice(device);
}

TEST_CASE("a submission past the seam's ring or whose queries were claimed again reports failed, with contiguous serials", "[vulkan]")
{
    Device device = makeDevice();
    Queue graphics = device.queue(QueueType::Graphics);
    Recorder recorder;
    vulkan::setSubmitTiming(graphics, record, &recorder);

    // One submission more than the ring holds between two drains, of one empty list each, over several frames: the ring's
    // submissions report their spans and the one past it reports failed, with the next serial.
    constexpr uint32_t kRingFrames = 41;
    constexpr uint32_t kRingSubmissions = 25;
    static_assert(kRingFrames * kRingSubmissions == vulkan::SubmitTimingState::kPendingSubmissions + 1);
    for (uint32_t frame = 0; frame < kRingFrames; ++frame)
    {
        device.beginFrame();
        for (uint32_t submission = 0; submission < kRingSubmissions; ++submission)
        {
            CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
            list.end();
            graphics.submit(std::array{ list }, {}, {});
        }
        finishFrame(device);
    }
    vulkan::drainSubmitTiming(graphics);
    REQUIRE(recorder.times.size() == vulkan::SubmitTimingState::kPendingSubmissions + 1);
    for (size_t i = 0; i < recorder.times.size(); ++i)
    {
        CAPTURE(i);
        CHECK(recorder.times[i].serial == i + 1);
        CHECK(recorder.times[i].failed == (i == vulkan::SubmitTimingState::kPendingSubmissions));
        if (recorder.times[i].failed)
        {
            CHECK(recorder.times[i].gpuStartSeconds == 0.0);
            CHECK(recorder.times[i].gpuEndSeconds == 0.0);
        }
    }

    // More lists than the seam has query pairs, one submission of all of a frame's lists per frame, with no drain between:
    // only the first submission's pairs were claimed again before the drain read them, so only it reports failed. The
    // ring part already claimed 1025 pairs; the check does not depend on where this part starts, since a pair is claimed
    // again only kPairs claims after it.
    recorder.times.clear();
    constexpr uint32_t kPairFrames = 64;
    constexpr uint32_t kPairLists = 65;
    // The lists after the first frame's claim its pairs again; those after the second frame's do not reach its pairs.
    static_assert(kPairFrames * kPairLists > vulkan::SubmitTimingState::kPairs);
    static_assert(kPairFrames * kPairLists <= vulkan::SubmitTimingState::kPairs + kPairLists);
    std::array<CommandList, kPairLists> lists;
    for (uint32_t frame = 0; frame < kPairFrames; ++frame)
    {
        device.beginFrame();
        for (CommandList& list : lists)
        {
            list = device.acquireCommandList(QueueType::Graphics, "test.list");
            list.end();
        }
        graphics.submit(lists, {}, {});
        finishFrame(device);
    }
    vulkan::drainSubmitTiming(graphics);
    REQUIRE(recorder.times.size() == kPairFrames);
    for (size_t i = 0; i < recorder.times.size(); ++i)
    {
        CAPTURE(i);
        CHECK(recorder.times[i].serial == vulkan::SubmitTimingState::kPendingSubmissions + 2 + i);
        CHECK(recorder.times[i].failed == (i == 0));
        if (recorder.times[i].failed)
        {
            CHECK(recorder.times[i].gpuStartSeconds == 0.0);
            CHECK(recorder.times[i].gpuEndSeconds == 0.0);
        }
    }
    vulkan::setSubmitTiming(graphics, nullptr, nullptr);
    destroyDevice(device);
}

#endif
