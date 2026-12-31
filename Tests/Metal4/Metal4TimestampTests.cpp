//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4TimestampTests.cpp
/// @brief Tests the Metal 4 backend's counter heaps and the timestamps of scopes, render passes and upscales, and that a scope inside a pass writes none.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "Metal4Device.h"
#include "Metal4Recording.h"
#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/Metal4/Metal4Timing.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"
#include "Support/ScopeSpan.h"
#include "Support/UpscaleKit.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <Metal/Metal.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <format>
#include <latch>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace rojoRHI;

namespace {
    std::vector<std::string> g_warnings;

    void collectWarning(MessageSeverity severity, std::string_view message, void*)
    {
        if (severity == MessageSeverity::Warning)
        {
            g_warnings.emplace_back(message);
        }
    }

    // Collects warnings for one case and restores the default sink however the case ends, a skip included.
    struct WarningScope
    {
        WarningScope()
        {
            g_warnings.clear();
            setMessageCallback(collectWarning, nullptr);
        }

        ~WarningScope()
        {
            setMessageCallback(nullptr, nullptr);
        }

        WarningScope(const WarningScope&) = delete;
        WarningScope& operator=(const WarningScope&) = delete;
    };

    // Releases the native device and the counter heaps of storages a case made, however the case ends: Metal limits the
    // counter heaps of a process, so a case that fills them and unwinds without releasing them starves every later one.
    // It names the objects by reference and is declared after all of them, so it unwinds first. A release logs nothing,
    // and the guard is declared after WarningScope all the same, so what it did log would still be collected.
    struct CounterHeapGuard
    {
        MTL::Device*& native;
        std::deque<metal4::Timestamps>& full;
        metal4::Timestamps* late;

        CounterHeapGuard(MTL::Device*& nativeDevice, std::deque<metal4::Timestamps>& storages, metal4::Timestamps* lateStorage = nullptr)
            : native(nativeDevice), full(storages), late(lateStorage)
        {
        }

        ~CounterHeapGuard()
        {
            const metal4::AutoreleasePool pool;
            if (late != nullptr)
            {
                late->release();
            }
            for (metal4::Timestamps& timestamps : full)
            {
                timestamps.release();
            }
            if (native != nullptr)
            {
                native->release();
                native = nullptr;
            }
        }

        CounterHeapGuard(const CounterHeapGuard&) = delete;
        CounterHeapGuard& operator=(const CounterHeapGuard&) = delete;
    };

    size_t refusalWarnings()
    {
        return static_cast<size_t>(std::ranges::count_if(g_warnings, [](const std::string& text) {
            return text.find("Metal refused timestamp heap") != std::string::npos;
        }));
    }

    const metal4::Timestamps& timestampsOf(Device device)
    {
        return DeviceImpl::of(device).timestamps;
    }

    uint32_t slotOf(Device device, CommandList list)
    {
        return static_cast<uint32_t>(core::coreOf(list).frame % core::coreOf(device).framesInFlight());
    }

    bool holdsNoHeap(Device device)
    {
        for (uint32_t slot = 0; slot < core::coreOf(device).framesInFlight(); ++slot)
        {
            for (uint32_t number = 0; number < metal4::Timestamps::kSlotHeaps; ++number)
            {
                if (timestampsOf(device).heap(slot, number) != nullptr)
                {
                    return false;
                }
            }
        }
        return true;
    }

    // Read inside a pool because the getter autoreleases.
    std::string heapLabel(MTL4::CounterHeap* heap)
    {
        const metal4::AutoreleasePool pool;
        return metal4::toStdString(heap->label());
    }

    // The compute lists signal a fence the frame's graphics queue waits on, which joins them into the frame.
    void submitFrame(Device device, std::span<const CommandList> lists)
    {
        const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
        uint64_t value = 0;
        for (CommandList list : lists)
        {
            list.end();
            const QueueType type = core::coreOf(list).type;
            if (type == QueueType::Graphics)
            {
                device.queue(type).submit(std::array{ list });
                continue;
            }
            const std::array<FenceValue, 1> signal{ FenceValue{ fence, ++value } };
            device.queue(type).submit(std::array{ list }, {}, signal);
        }
        const std::array<FenceValue, 1> wait{ FenceValue{ fence, value } };
        const std::array<FenceValue, 1> signal{ FenceValue{ fence, value + 1 } };
        device.queue(QueueType::Graphics).submit({}, value > 0 ? std::span<const FenceValue>(wait) : std::span<const FenceValue>(), signal);
        REQUIRE(device.wait({ fence, value + 1 }, UINT64_MAX));
        device.destroy(fence);
    }

    // A scope's label is copied into the list's frame-arena page; claiming the page first keeps its creation out of a
    // scope's counts.
    void claimArenaPage(CommandList list)
    {
        const std::array<std::byte, 16> bytes{};
        list.uploadFrameData(bytes);
    }

    void recordScopes(CommandList list, uint32_t count)
    {
        for (uint32_t scope = 0; scope < count; ++scope)
        {
            list.beginScope("test.scope");
            list.endScope();
        }
    }

    // Runs empty frames until the next `beginFrame` waits for the open frame, so `Device::scopeTimings` reports its
    // scopes.
    void retireOpenFrame(Device device)
    {
        device.endFrame();
        for (uint32_t frame = 1; frame < core::coreOf(device).framesInFlight(); ++frame)
        {
            device.beginFrame();
            device.endFrame();
        }
        device.beginFrame();
    }

    constexpr uint32_t kEdge = 64;

    struct Drawing
    {
        ShaderLibrary library;
        Pipeline pipeline;
        Texture target;
        Buffer records;
        Buffer counts;

        explicit Drawing(Device device)
        {
            library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.library"), "shader library");
            const std::array colors{ ColorTarget{ .format = Format::RGBA8Unorm } };
            pipeline = test::requireCreated(
                device.createPipeline(
                    GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = colors, .label = "test.pipeline" }
                ),
                "pipeline"
            );
            target = test::requireCreated(
                device.createTexture(
                    TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
                ),
                "texture"
            );
            const std::array<DrawIndirectArgs, 1> draws{ DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 } };
            records = test::requireCreated(
                device.createBuffer(
                    BufferDesc{ .size = sizeof(draws), .usage = BufferUsage::IndirectArgs, .label = "test.records" }, std::as_bytes(std::span(draws))
                ),
                "buffer"
            );
            const std::array<uint32_t, 1> one{ 1 };
            counts = test::requireCreated(
                device.createBuffer(
                    BufferDesc{ .size = sizeof(one), .usage = BufferUsage::IndirectArgs, .label = "test.counts" }, std::as_bytes(std::span(one))
                ),
                "buffer"
            );
        }

        // Moves the new target out of Undefined, once, before the first pass; the move makes no native call.
        void moveTarget(CommandList list) const
        {
            test::moveNewTexture(list, target, Layout::ColorAttachment);
        }

        // Destroys everything the constructor made, for a case that expects no warning at the device's destruction.
        void destroy(Device device) const
        {
            device.destroy(pipeline);
            device.destroy(library);
            device.destroy(target);
            device.destroy(records);
            device.destroy(counts);
        }

        void begin(CommandList list, std::string_view label) const
        {
            const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
            list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = label });
            list.setPipeline(pipeline);
            list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
            list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
        }

        // The counted draw's kernel runs on a compute encoder ahead of the render encoder.
        void counted(Device device, CommandList list) const
        {
            list.drawIndirect(device.address(records), 1, device.address(counts));
        }
    };

    uint64_t hostCallsOfBeginFrame(Device device)
    {
        const uint64_t before = device.counters().nativeHostCalls;
        device.beginFrame();
        return device.counters().nativeHostCalls - before;
    }
} // namespace

TEST_CASE("a scope outside a pass writes two timestamps on the command buffer", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .debugMarkers = true, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const core::CommandListCore& state = core::coreOf(list);
    const uint64_t calls = state.counts.nativeRecordCalls;
    // No encoder is open, so the scope closes none: the debug group, then the begin timestamp.
    list.beginScope("test.scope");
    // The pinned counts include the timestamp writes, so every scope must hold a pair.
    test::requireTimed(list);
    CHECK(state.counts.nativeRecordCalls == calls + 2);
    REQUIRE(state.scopeLog.size() == 1);
    const uint32_t pair = state.scopeLog.back().timestamp;
    CHECK(pair != core::kNoTimestamp);
    CHECK(pair % 2 == 0);
    REQUIRE(CommandListImpl::of(list).state.scopeTimestamps.size() == 1);
    CHECK(CommandListImpl::of(list).state.scopeTimestamps.back() == pair);
    CHECK(timestampsOf(device).heapFor(slotOf(device, list), pair) != nullptr);
    // The end timestamp, then the pop.
    list.endScope();
    CHECK(state.counts.nativeRecordCalls == calls + 4);
    CHECK(state.counts.encodersOpened == 0);
    CHECK(CommandListImpl::of(list).state.scopeTimestamps.empty());
    submitFrame(device, std::array{ list });
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a device that records no scope creates no counter heap", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    const Buffer a = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.a" }), "buffer");
    const Buffer b = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.b" }), "buffer");
    for (int frame = 0; frame < 4; ++frame)
    {
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        list.copyBuffer(a, 0, b, 0, 256);
        submitFrame(device, std::array{ list });
        device.endFrame();
    }
    CHECK(holdsNoHeap(device));
    destroyDevice(device);
}

TEST_CASE("the first scope of a frame slot creates its heap once, a second does not", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const uint32_t slot = slotOf(device, list);
    claimArenaPage(list);
    const uint64_t before = device.counters().nativeCreateCalls;
    list.beginScope("test.first");
    test::requireTimed(list);
    CHECK(device.counters().nativeCreateCalls == before + 1);
    MTL4::CounterHeap* heap = timestampsOf(device).heap(slot, 0);
    REQUIRE(heap != nullptr);
    CHECK(heapLabel(heap) == std::format("rojorhi.timestamps.{}.0", slot));
    CHECK(heap->count() == metal4::Timestamps::kHeapEntries);
    list.endScope();
    list.beginScope("test.second");
    list.endScope();
    CHECK(device.counters().nativeCreateCalls == before + 1);
    CHECK(timestampsOf(device).heap(slot, 0) == heap);
    CHECK(timestampsOf(device).heap(slot, 1) == nullptr);
    CHECK(timestampsOf(device).heap(1 - slot, 0) == nullptr);
    submitFrame(device, std::array{ list });
    device.endFrame();
    // The other slot has its own heap; the first slot, reused two frames later, keeps its heap and claims from index 0 again.
    for (int frame = 0; frame < 2; ++frame)
    {
        device.beginFrame();
        CommandList next = device.acquireCommandList(QueueType::Graphics, "test.next");
        claimArenaPage(next);
        const uint64_t created = device.counters().nativeCreateCalls;
        next.beginScope("test.scope");
        test::requireTimed(next);
        CHECK(device.counters().nativeCreateCalls == created + (slotOf(device, next) == slot ? 0 : 1));
        CHECK(core::coreOf(next).scopeLog.back().timestamp == 0);
        next.endScope();
        submitFrame(device, std::array{ next });
        device.endFrame();
    }
    CHECK(timestampsOf(device).heap(slot, 0) == heap);
    CHECK(timestampsOf(device).heap(1 - slot, 0) != nullptr);
    destroyDevice(device);
}

TEST_CASE("pairs are claimed without overlap by lists recording on several threads", "[metal4]")
{
    constexpr uint32_t kThreads = 8;
    constexpr uint32_t kScopes = 256;
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    device.beginFrame();
    std::array<CommandList, kThreads> lists{};
    for (CommandList& list : lists)
    {
        list = device.acquireCommandList(QueueType::Graphics, "test.thread");
        claimArenaPage(list);
    }
    const uint32_t slot = slotOf(device, lists[0]);
    const uint64_t before = device.counters().nativeCreateCalls;
    std::latch start(kThreads);
    std::vector<std::thread> threads;
    for (CommandList list : lists)
    {
        threads.emplace_back([&start, list] {
            start.arrive_and_wait();
            recordScopes(list, kScopes);
        });
    }
    for (std::thread& thread : threads)
    {
        thread.join();
    }
    for (CommandList list : lists)
    {
        test::requireTimed(list);
    }
    // The threads raced for the slot's first heap, and one heap was kept.
    CHECK(device.counters().nativeCreateCalls == before + 1);
    CHECK(timestampsOf(device).heap(slot, 0) != nullptr);
    CHECK(timestampsOf(device).heap(slot, 1) == nullptr);
    std::set<uint32_t> pairs;
    for (CommandList list : lists)
    {
        for (const core::ScopeRecord& record : core::coreOf(list).scopeLog)
        {
            CHECK(record.timestamp % 2 == 0);
            CHECK(record.timestamp < metal4::Timestamps::kHeapEntries);
            pairs.insert(record.timestamp);
        }
    }
    CHECK(pairs.size() == kThreads * kScopes);
    submitFrame(device, lists);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a frame with more scopes than the heaps hold reports zero for the rest and warns once", "[metal4]")
{
    // Recorded in full rather than through a smaller capacity: the slot's eight heaps of 4,096 timestamps hold 16,384 pairs.
    constexpr uint32_t kCapacity = metal4::Timestamps::kSlotHeaps * metal4::Timestamps::kHeapEntries / 2;
    // The scope restores the default sink however the case ends, a failed creation included.
    const WarningScope warnings;
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const uint32_t slot = slotOf(device, list);
    recordScopes(list, kCapacity + 1);
    const std::vector<core::ScopeRecord>& log = core::coreOf(list).scopeLog;
    REQUIRE(log.size() == kCapacity + 1);
    CHECK(log[kCapacity - 1].timestamp == 2 * (kCapacity - 1));
    CHECK(log[kCapacity].timestamp == core::kNoTimestamp);
    for (uint32_t number = 0; number < metal4::Timestamps::kSlotHeaps; ++number)
    {
        CHECK(timestampsOf(device).heap(slot, number) != nullptr);
    }
    submitFrame(device, std::array{ list });
    device.endFrame();
    device.beginFrame();
    device.endFrame();
    CHECK(g_warnings.empty());
    device.beginFrame();
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == kCapacity + 1);
    CHECK(report.back().gpuMilliseconds == 0.0);
    CHECK(std::isfinite(report[kCapacity - 1].gpuMilliseconds));
    CHECK(report[kCapacity - 1].gpuMilliseconds >= 0.0);
    REQUIRE(g_warnings.size() == 1);
    CHECK(g_warnings[0].find("frame 1") != std::string::npos);
    CHECK(g_warnings[0].find("1 scope") != std::string::npos);
    CHECK(g_warnings[0].find("claimed timestamp pair(s) were never written") == std::string::npos);
    device.endFrame();
    // The next retired frame recorded no scope, so it warns of nothing.
    device.beginFrame();
    CHECK(g_warnings.size() == 1);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("scopeTimings counts one host call per used heap resolve", "[metal4]")
{
    // A heap holds 2,048 pairs, so 2,049 scopes use two heaps. Each used heap is resolved once at the frame wait and its used
    // range invalidated once when the slot is reused: two host calls per heap beyond a frame without scopes.
    constexpr uint32_t kScopes = metal4::Timestamps::kHeapEntries / 2 + 1;
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    for (const uint32_t scopes : { 0u, kScopes })
    {
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        recordScopes(list, scopes);
        test::requireTimed(list);
        submitFrame(device, std::array{ list });
        device.endFrame();
    }
    // Frame 3 retires the frame without scopes, frame 4 the one with them.
    const uint64_t plain = hostCallsOfBeginFrame(device);
    device.endFrame();
    const uint64_t timed = hostCallsOfBeginFrame(device);
    CHECK(timed == plain + 2 * 2);
    // Reading the report is no further native call.
    const uint64_t before = device.counters().nativeHostCalls;
    CHECK(device.scopeTimings().size() == kScopes);
    CHECK(device.counters().nativeHostCalls == before);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("scopes on two queue types in one frame resolve their slot's heap once", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    for (const bool scoped : { false, true })
    {
        device.beginFrame();
        const std::array<CommandList, 2> lists{ device.acquireCommandList(QueueType::Graphics, "test.graphics"),
                                                device.acquireCommandList(QueueType::Compute, "test.compute") };
        if (scoped)
        {
            recordScopes(lists[0], 1);
            recordScopes(lists[1], 1);
            test::requireTimed(lists[0]);
            test::requireTimed(lists[1]);
        }
        submitFrame(device, lists);
        device.endFrame();
    }
    const uint64_t plain = hostCallsOfBeginFrame(device);
    device.endFrame();
    // The hook runs once for the graphics scopes and once for the compute ones; the heap is resolved at the first call only.
    const uint64_t timed = hostCallsOfBeginFrame(device);
    CHECK(timed == plain + 1 + 1);
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 2);
    CHECK(report[0].queue == QueueType::Graphics);
    CHECK(report[1].queue == QueueType::Compute);
    for (const ScopeTiming& timing : report)
    {
        CHECK(std::isfinite(timing.gpuMilliseconds));
        CHECK(timing.gpuMilliseconds >= 0.0);
    }
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a scope on a Copy list claims a pair and reports a duration of at least zero", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Copy, "test.copy");
    list.beginScope("test.scope");
    list.endScope();
    const uint32_t pair = core::coreOf(list).scopeLog.back().timestamp;
    CHECK(pair != core::kNoTimestamp);
    CHECK(timestampsOf(device).heapFor(slotOf(device, list), pair) != nullptr);
    submitFrame(device, std::array{ list });
    device.endFrame();
    device.beginFrame();
    device.endFrame();
    device.beginFrame();
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 1);
    CHECK(report[0].queue == QueueType::Copy);
    CHECK(std::isfinite(report[0].gpuMilliseconds));
    CHECK(report[0].gpuMilliseconds >= 0.0);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("two live devices each time a scope in heaps of their own", "[metal4]")
{
    std::array<Device, 2> devices{ test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device"),
                                   test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device") };
    std::array<CommandList, 2> lists{};
    for (size_t i = 0; i < devices.size(); ++i)
    {
        devices[i].beginFrame();
        lists[i] = devices[i].acquireCommandList(QueueType::Graphics, "test.list");
        claimArenaPage(lists[i]);
        const uint64_t before = devices[i].counters().nativeCreateCalls;
        lists[i].beginScope("test.scope");
        test::requireTimed(lists[i]);
        lists[i].endScope();
        CHECK(devices[i].counters().nativeCreateCalls == before + 1);
        CHECK(core::coreOf(lists[i]).scopeLog.back().timestamp == 0);
    }
    const uint32_t slot = slotOf(devices[0], lists[0]);
    MTL4::CounterHeap* first = timestampsOf(devices[0]).heap(slot, 0);
    MTL4::CounterHeap* second = timestampsOf(devices[1]).heap(slotOf(devices[1], lists[1]), 0);
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    CHECK(first != second);
    for (size_t i = 0; i < devices.size(); ++i)
    {
        submitFrame(devices[i], std::array{ lists[i] });
        devices[i].endFrame();
        devices[i].beginFrame();
        devices[i].endFrame();
        devices[i].beginFrame();
        const std::span<const ScopeTiming> report = devices[i].scopeTimings();
        REQUIRE(report.size() == 1);
        CHECK(std::isfinite(report[0].gpuMilliseconds));
        CHECK(report[0].gpuMilliseconds >= 0.0);
        devices[i].endFrame();
    }
    for (Device device : devices)
    {
        destroyDevice(device);
    }
}

TEST_CASE("a pair no timestamp was written into reports zero", "[metal4]")
{
    // Metal resolves an unwritten entry of a new heap to zero, and so does an invalidated one; neither is a time.
    // Creating the system device autoreleases objects, so the case holds a pool for its whole body.
    const metal4::AutoreleasePool outer;
    MTL::Device* native = MTL::CreateSystemDefaultDevice();
    REQUIRE(native != nullptr);
    core::DeviceCounts counts;
    metal4::Timestamps timestamps;
    timestamps.create(native);
    const uint32_t pair = timestamps.claim(0, counts);
    REQUIRE(pair == 0);
    const std::array<core::ScopeRecord, 1> records{ core::ScopeRecord{ .label = "test.unwritten", .timestamp = pair } };
    std::array<ScopeTiming, 1> report{ ScopeTiming{ .label = "test.unwritten", .gpuMilliseconds = -1.0, .gpuBeginMilliseconds = -1.0 } };
    timestamps.resolve(0, records, report, counts);
    CHECK(report[0].gpuMilliseconds == 0.0);
    CHECK(report[0].gpuBeginMilliseconds == 0.0);
    timestamps.reuse(0, counts);
    CHECK(timestamps.claim(0, counts) == pair);
    report[0].gpuMilliseconds = -1.0;
    report[0].gpuBeginMilliseconds = -1.0;
    timestamps.resolve(0, records, report, counts);
    CHECK(report[0].gpuMilliseconds == 0.0);
    CHECK(report[0].gpuBeginMilliseconds == 0.0);
    timestamps.reuse(0, counts);
    // One heap, then a resolve and an invalidation in each of the two frames.
    CHECK(counts.nativeCreateCalls.load() == 1);
    CHECK(counts.nativeHostCalls.load() == 2 + 2);
    {
        const metal4::AutoreleasePool pool;
        timestamps.release();
        native->release();
    }
}

TEST_CASE("a claimed pair no timestamp was written into is counted apart in the frame's warning", "[metal4]")
{
    // The scope restores the default sink however the case ends, a failed REQUIRE included.
    const WarningScope warnings;
    // Creating the system device autoreleases objects, so the case holds a pool for its whole body.
    const metal4::AutoreleasePool outer;
    MTL::Device* native = MTL::CreateSystemDefaultDevice();
    REQUIRE(native != nullptr);
    core::DeviceCounts counts;
    metal4::Timestamps timestamps;
    timestamps.create(native);
    const uint32_t pair = timestamps.claim(0, counts);
    REQUIRE(pair == 0);
    const std::array<core::ScopeRecord, 1> records{ core::ScopeRecord{ .label = "test.unwritten", .timestamp = pair } };
    std::array<ScopeTiming, 1> report{ ScopeTiming{ .label = "test.unwritten", .gpuMilliseconds = -1.0 } };
    timestamps.resolve(0, records, report, counts);
    CHECK(report[0].gpuMilliseconds == 0.0);
    CHECK(g_warnings.empty());
    timestamps.reuse(0, counts);
    REQUIRE(g_warnings.size() == 1);
    CAPTURE(g_warnings[0]);
    CHECK(g_warnings[0].find("1 claimed timestamp pair(s) were never written") != std::string::npos);
    CHECK(g_warnings[0].find("scope(s) report no GPU time") == std::string::npos);
    CHECK(g_warnings[0].find("timestamp pairs of a frame slot") == std::string::npos);
    // The reuse reset the count, so a frame that claims nothing warns of nothing.
    timestamps.resolve(0, {}, {}, counts);
    timestamps.reuse(0, counts);
    CHECK(g_warnings.size() == 1);
    {
        const metal4::AutoreleasePool pool;
        timestamps.release();
        native->release();
    }
}

TEST_CASE("a frame whose scopes were all written warns nothing", "[metal4]")
{
    // The scope restores the default sink however the case ends, a failed creation included.
    const WarningScope warnings;
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    recordScopes(list, 1);
    test::requireTimed(list);
    submitFrame(device, std::array{ list });
    retireOpenFrame(device);
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 1);
    CHECK(std::isfinite(report[0].gpuMilliseconds));
    CHECK(report[0].gpuMilliseconds >= 0.0);
    device.endFrame();
    destroyDevice(device);
    CHECK(g_warnings.empty());
}

TEST_CASE("a heap Metal refuses is asked for again after its slot's reuse, and created once there is room", "[metal4]")
{
    // Metal limits the counter heaps of a process or of the system: storages fill slot 0 until Metal refuses a heap.
    constexpr uint32_t kSlotPairs = metal4::Timestamps::kSlotHeaps * metal4::Timestamps::kHeapEntries / 2;
    // The scope restores the default sink however the case ends, a failed REQUIRE included.
    const WarningScope warnings;
    // Creating the system device autoreleases objects, so the case holds a pool for its whole body.
    const metal4::AutoreleasePool outer;
    MTL::Device* native = MTL::CreateSystemDefaultDevice();
    REQUIRE(native != nullptr);
    core::DeviceCounts counts;
    std::deque<metal4::Timestamps> full;
    metal4::Timestamps late;
    // Releases the heaps and the device on every path, a failed REQUIRE included.
    const CounterHeapGuard heaps(native, full, &late);
    bool refused = false;
    while (!refused && full.size() < 8)
    {
        metal4::Timestamps& timestamps = full.emplace_back();
        timestamps.create(native);
        for (uint32_t pair = 0; pair < kSlotPairs && !refused; ++pair)
        {
            refused = timestamps.claim(0, counts) == core::kNoTimestamp;
        }
    }
    REQUIRE(refused);
    late.create(native);
    CHECK(late.claim(0, counts) == core::kNoTimestamp);
    CHECK(late.heap(0, 0) == nullptr);
    // Room for eight heaps again. The refusal holds for the rest of the frame, so the slot claims nothing yet.
    {
        const metal4::AutoreleasePool pool;
        full.front().release();
    }
    CHECK(late.claim(0, counts) == core::kNoTimestamp);
    CHECK(late.heap(0, 0) == nullptr);
    // The slot's reuse clears the refusal: its next claim asks Metal again and gets the heap.
    late.reuse(0, counts);
    const uint64_t created = counts.nativeCreateCalls.load();
    CHECK(late.claim(0, counts) == 0);
    CHECK(late.heap(0, 0) != nullptr);
    CHECK(counts.nativeCreateCalls.load() == created + 1);
    // Recording only noted the refusals: the sink takes a lock, and Release recording takes none.
    CHECK(g_warnings.empty());
    // Each device warns of its first refusal only, once, when the frame begins; a device that met none warns nothing.
    std::vector<metal4::Timestamps*> everyone;
    for (metal4::Timestamps& timestamps : full)
    {
        everyone.push_back(&timestamps);
    }
    everyone.push_back(&late);
    for (metal4::Timestamps* timestamps : everyone)
    {
        timestamps->reportRefusal();
        timestamps->reportRefusal();
    }
    CHECK(g_warnings.size() == 2);
    REQUIRE(!g_warnings.empty());
    CHECK(g_warnings.front().find("Metal refused timestamp heap") != std::string::npos);
}

TEST_CASE("a timestamp heap Metal refuses while a list records warns at the next beginFrame, once", "[metal4]")
{
    // Recording takes no lock but the arena's, and the message sink takes one, so the claim that meets the refusal
    // notes it and the device warns when the next frame begins. Storages fill Metal's heaps until it refuses one.
    constexpr uint32_t kSlotPairs = metal4::Timestamps::kSlotHeaps * metal4::Timestamps::kHeapEntries / 2;
    // The scope restores the default sink however the case ends, a failed creation included.
    const WarningScope warnings;
    const metal4::AutoreleasePool outer;
    MTL::Device* native = MTL::CreateSystemDefaultDevice();
    REQUIRE(native != nullptr);
    core::DeviceCounts counts;
    std::deque<metal4::Timestamps> full;
    // Releases the heaps and the device on every path, a failed creation or REQUIRE included.
    const CounterHeapGuard heaps(native, full);
    bool refused = false;
    while (!refused && full.size() < 8)
    {
        metal4::Timestamps& timestamps = full.emplace_back();
        timestamps.create(native);
        for (uint32_t pair = 0; pair < kSlotPairs && !refused; ++pair)
        {
            refused = timestamps.claim(0, counts) == core::kNoTimestamp;
        }
    }
    REQUIRE(refused);
    // The storages' own refusal is not reported until they are asked to, so the device's warning is the only one counted.
    g_warnings.clear();
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    recordScopes(list, 3);
    // Metal refused the scopes' heap while the list recorded; nothing was said yet, and the scopes go untimed.
    CHECK(refusalWarnings() == 0);
    CHECK(core::coreOf(list).scopeLog.front().timestamp == core::kNoTimestamp);
    submitFrame(device, std::array{ list });
    CHECK(refusalWarnings() == 0);
    device.endFrame();
    CHECK(refusalWarnings() == 0);
    device.beginFrame();
    CHECK(refusalWarnings() == 1);
    // Once per device: later frames that meet the refusal again warn nothing more.
    for (uint32_t frame = 0; frame < 4; ++frame)
    {
        CommandList again = device.acquireCommandList(QueueType::Graphics, "test.again");
        recordScopes(again, 1);
        submitFrame(device, std::array{ again });
        device.endFrame();
        device.beginFrame();
    }
    // Other warnings may follow (a frame whose scopes went untimed says so); only the refusal's count matters.
    CHECK(refusalWarnings() == 1);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a render pass with a counted draw writes both its timestamps on its render encoder and none on the kernels' encoder", "[metal4]")
{
    Device device =
        test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const Drawing drawing(device);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const uint64_t label = test::encoderLabel(list);
    claimArenaPage(list);
    drawing.moveTarget(list);
    const core::CommandListCore& state = core::coreOf(list);
    const metal4::ListState& native = CommandListImpl::of(list).state;
    const metal4::DrawState& draw = CommandListImpl::of(list).draw;
    const uint64_t calls = state.counts.nativeRecordCalls;
    const uint64_t encoders = state.counts.encodersOpened;
    const std::array colors{ ColorAttachment{ .texture = drawing.target, .load = LoadOp::Clear } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
    test::requireTimed(list);
    // The pass's debug group alone: the pass claims its pair, and no encoder of the pass is open to write it on.
    CHECK(state.counts.nativeRecordCalls == calls + 1);
    CHECK(state.counts.encodersOpened == encoders);
    REQUIRE(state.scopeLog.size() == 1);
    const uint32_t pair = state.scopeLog.back().timestamp;
    CHECK(pair != core::kNoTimestamp);
    CHECK(pair % 2 == 0);
    // The begin entry waits for the pass's first encoder.
    CHECK(draw.passBegin == pair);
    REQUIRE(native.scopeTimestamps.size() == 1);
    CHECK(native.scopeTimestamps.back() == pair);
    CHECK(timestampsOf(device).heapFor(slotOf(device, list), pair) != nullptr);
    list.setPipeline(drawing.pipeline);
    list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
    list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
    // A counted draw first: its kernel's compute encoder opens ahead of the render encoder with the encoder's factory and
    // label, and writes no timestamp, since its opening barrier waits for nothing and it may overlap earlier work; the
    // writer kernel waits for the run it starts to end.
    uint64_t before = state.counts.nativeRecordCalls;
    drawing.counted(device, list);
    CHECK(state.counts.encodersOpened == encoders + 1);
    CHECK(CommandListImpl::of(list).encoders.kind() == metal4::EncoderKind::Compute);
    CHECK(state.counts.nativeRecordCalls == before + 1 + label);
    CHECK(draw.passBegin == pair);
    // A second counted draw shares the kernels' encoder, writes no timestamp and joins the run: no call.
    before = state.counts.nativeRecordCalls;
    drawing.counted(device, list);
    CHECK(state.counts.encodersOpened == encoders + 1);
    CHECK(state.counts.nativeRecordCalls == before);
    const uint64_t beforeEnd = state.counts.nativeRecordCalls;
    list.endRenderPass();
    // The run dispatches (pipeline, kernel table, parameters, dispatch) and the kernels' encoder ends; the render encoder
    // opens (factory, label) with the barrier that orders the kernels before the vertex stage, writes the begin timestamp,
    // sets the pipeline, its winding, the viewport and the scissor and draws the two records, binding neither table nor
    // record since the pipeline uses no reserved buffer; then the end timestamp on it and the pop on the command buffer.
    // The render encoder stays open until the list ends.
    CHECK(state.counts.encodersOpened == encoders + 2);
    CHECK(draw.passBegin == core::kNoTimestamp);
    CHECK(state.counts.nativeRecordCalls == beforeEnd + 4 + 1 + 1 + label + 1 + 1 + 4 + 2 + 1 + 1);
    CHECK(CommandListImpl::of(list).encoders.lingering());
    CHECK(native.scopeTimestamps.empty());
    CHECK(native.scopeLabels.empty());
    submitFrame(device, std::array{ list });
    retireOpenFrame(device);
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 1);
    CHECK(report[0].label == "test.pass");
    CHECK(std::isfinite(report[0].gpuMilliseconds));
    CHECK(report[0].gpuMilliseconds > 0.0);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a pass whose encoder opens at endRenderPass writes both its timestamps on that encoder", "[metal4]")
{
    Device device =
        test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const Drawing drawing(device);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const uint64_t label = test::encoderLabel(list);
    claimArenaPage(list);
    drawing.moveTarget(list);
    const core::CommandListCore& state = core::coreOf(list);
    const uint64_t calls = state.counts.nativeRecordCalls;
    const std::array colors{ ColorAttachment{ .texture = drawing.target, .load = LoadOp::Clear } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = "test.empty" });
    test::requireTimed(list);
    CHECK(state.counts.nativeRecordCalls == calls + 1);
    // No encoder opened, so the begin entry still waits.
    CHECK(CommandListImpl::of(list).draw.passBegin == state.scopeLog.back().timestamp);
    const uint64_t encoders = state.counts.encodersOpened;
    list.endRenderPass();
    // renderCommandEncoder and setLabel, the begin and end timestamps on the encoder, then popDebugGroup on the command
    // buffer; the encoder, which runs the pass's clear and store and draws nothing, binds no table and stays open until the
    // list ends.
    CHECK(state.counts.nativeRecordCalls == calls + 1 + 1 + label + 2 + 1);
    CHECK(state.counts.encodersOpened == encoders + 1);
    CHECK(state.scopeLog.back().timestamp != core::kNoTimestamp);
    submitFrame(device, std::array{ list });
    retireOpenFrame(device);
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 1);
    CHECK(report[0].label == "test.empty");
    CHECK(std::isfinite(report[0].gpuMilliseconds));
    CHECK(report[0].gpuMilliseconds >= 0.0);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a pass with a later counted draw writes two timestamps on its single render encoder", "[metal4]")
{
    Device device =
        test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const Drawing drawing(device);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const uint64_t label = test::encoderLabel(list);
    claimArenaPage(list);
    drawing.moveTarget(list);
    const core::CommandListCore& state = core::coreOf(list);
    const uint64_t encoders = state.counts.encodersOpened;
    const metal4::DrawState& draw = CommandListImpl::of(list).draw;
    drawing.begin(list, "test.pass");
    test::requireTimed(list);
    CHECK(draw.passBegin == state.scopeLog.back().timestamp);
    // The first draw opens the pass's render encoder: the factory and the label, the begin timestamp, the pipeline with its
    // winding, the viewport and the scissor, then the draw; the pipeline uses no reserved buffer, so no table.
    uint64_t calls = state.counts.nativeRecordCalls;
    list.draw(3);
    CHECK(state.counts.encodersOpened == encoders + 1);
    CHECK(state.counts.nativeRecordCalls == calls + 1 + label + 1 + 4 + 1);
    CHECK(draw.passBegin == core::kNoTimestamp);
    // The later counted draw queues behind the open encoder without closing it or writing any timestamp.
    calls = state.counts.nativeRecordCalls;
    drawing.counted(device, list);
    CHECK(state.counts.encodersOpened == encoders + 1);
    CHECK(state.counts.nativeRecordCalls == calls);
    // Flushing runs on the same encoder: table, setup root, setup pipeline, setup draw, barrier, restore pipeline, native
    // draw, then the trailing draw.
    list.draw(3);
    CHECK(state.counts.encodersOpened == encoders + 1);
    CHECK(state.counts.nativeRecordCalls == calls + 1 + 6 + 1);
    CHECK(draw.passBegin == core::kNoTimestamp);
    calls = state.counts.nativeRecordCalls;
    list.endRenderPass();
    // The end timestamp on the encoder and the pop on the command buffer; the encoder stays open.
    CHECK(state.counts.nativeRecordCalls == calls + 1 + 1);
    submitFrame(device, std::array{ list });
    retireOpenFrame(device);
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 1);
    CHECK(report[0].label == "test.pass");
    CHECK(std::isfinite(report[0].gpuMilliseconds));
    CHECK(report[0].gpuMilliseconds > 0.0);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a scope that opens a pass's render encoder pushes its group after the pass's begin timestamp and writes none", "[metal4]")
{
    Device device =
        test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const Drawing drawing(device);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const uint64_t label = test::encoderLabel(list);
    claimArenaPage(list);
    drawing.moveTarget(list);
    const core::CommandListCore& state = core::coreOf(list);
    drawing.begin(list, "test.pass");
    uint64_t calls = state.counts.nativeRecordCalls;
    list.beginScope("test.inner");
    test::requireTimed(list);
    // The scope opened the render encoder (factory, label), which wrote the pass's begin timestamp and replayed the pipeline
    // with its winding, the viewport and the scissor before the scope's group; the scope writes no timestamp and claims no
    // pair, and the table waits for the draw.
    CHECK(state.scopeLog.back().timestamp == metal4::kScopeInPass);
    CHECK(state.counts.nativeRecordCalls == calls + 1 + label + 1 + 4 + 1);
    CHECK(CommandListImpl::of(list).draw.passBegin == core::kNoTimestamp);
    list.draw(3);
    calls = state.counts.nativeRecordCalls;
    list.endScope();
    // The scope's pop, on the encoder.
    CHECK(state.counts.nativeRecordCalls == calls + 1);
    calls = state.counts.nativeRecordCalls;
    list.endRenderPass();
    // The pass's end timestamp and the pop on the command buffer; the encoder stays open.
    CHECK(state.counts.nativeRecordCalls == calls + 2);
    submitFrame(device, std::array{ list });
    retireOpenFrame(device);
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 2);
    CHECK(report[0].label == "test.pass");
    CHECK(report[1].label == "test.inner");
    CHECK(std::isfinite(report[0].gpuMilliseconds));
    CHECK(report[0].gpuMilliseconds >= 0.0);
    CHECK(report[0].gpuBeginMilliseconds > 0.0);
    CHECK(report[1].gpuMilliseconds == 0.0);
    CHECK(report[1].gpuBeginMilliseconds == 0.0);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a scope inside a pass writes no timestamp on the single render encoder across a later counted draw", "[metal4]")
{
    Device device =
        test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const Drawing drawing(device);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    claimArenaPage(list);
    drawing.moveTarget(list);
    const core::CommandListCore& state = core::coreOf(list);
    const metal4::ListState& native = CommandListImpl::of(list).state;
    drawing.begin(list, "test.pass");
    const uint32_t passPair = state.scopeLog.back().timestamp;
    REQUIRE(passPair != core::kNoTimestamp);
    // The first draw opens the render encoder, so the scope's calls are its own.
    list.draw(3);
    const uint64_t encoders = state.counts.encodersOpened;
    uint64_t calls = state.counts.nativeRecordCalls;
    list.beginScope("test.inner");
    test::requireTimed(list);
    // pushDebugGroup alone, on the open render encoder, which stays open; no timestamp and no pair.
    CHECK(state.counts.nativeRecordCalls == calls + 1);
    CHECK(state.counts.encodersOpened == encoders);
    CHECK(state.scopeLog.back().timestamp == metal4::kScopeInPass);
    REQUIRE(native.scopeTimestamps.size() == 2);
    CHECK(native.scopeTimestamps.back() == metal4::kScopeInPass);
    // The later counted draw queues and flushes inside the scope on the same encoder without touching the group.
    calls = state.counts.nativeRecordCalls;
    drawing.counted(device, list);
    list.draw(3);
    CHECK(state.counts.nativeRecordCalls - calls == 1 + 6 + 1);
    CHECK(state.counts.encodersOpened == encoders);
    calls = state.counts.nativeRecordCalls;
    list.endScope();
    // popDebugGroup on the render encoder.
    CHECK(state.counts.nativeRecordCalls == calls + 1);
    CHECK(native.scopeTimestamps.size() == 1);
    calls = state.counts.nativeRecordCalls;
    drawing.counted(device, list);
    list.draw(3);
    // The table is already bound on the encoder now, so the flush saves that call.
    CHECK(state.counts.nativeRecordCalls - calls == 6 + 1);
    CHECK(state.counts.encodersOpened == encoders);
    list.beginScope("test.after");
    CHECK(state.scopeLog.back().timestamp == metal4::kScopeInPass);
    list.endScope();
    list.endRenderPass();
    CHECK(native.scopeTimestamps.empty());
    submitFrame(device, std::array{ list });
    retireOpenFrame(device);
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 3);
    const std::array<std::string_view, 3> labels{ "test.pass", "test.inner", "test.after" };
    const std::array<uint32_t, 3> depths{ 0, 1, 1 };
    for (size_t i = 0; i < report.size(); ++i)
    {
        CAPTURE(i);
        CHECK(report[i].label == labels[i]);
        CHECK(report[i].depth == depths[i]);
    }
    CHECK(std::isfinite(report[0].gpuMilliseconds));
    CHECK(report[0].gpuMilliseconds > 0.0);
    CHECK(report[0].gpuBeginMilliseconds > 0.0);
    for (size_t i = 1; i < report.size(); ++i)
    {
        CAPTURE(i);
        CHECK(report[i].gpuMilliseconds == 0.0);
        CHECK(report[i].gpuBeginMilliseconds == 0.0);
    }
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("an upscale writes its two timestamps around the carrier and the MetalFX encode", "[metal4]")
{
    test::UpscaleKit kit(QueueType::Graphics, test::UpscaleKit::defaultDesc(), false, true);
    Device device = kit.kit.device;
    CommandList list = kit.kit.list;
    const uint64_t label = test::encoderLabel(list);
    claimArenaPage(list);
    const core::CommandListCore& state = core::coreOf(list);
    const uint64_t calls = state.counts.nativeRecordCalls;
    kit.params.label = "test.upscale";
    kit.upscale();
    test::requireTimed(list);
    // pushDebugGroup with debug markers, the begin timestamp, the carrier's five calls, the scaler's fourteen setters,
    // encodeToCommandBuffer, the end timestamp and popDebugGroup with debug markers.
    const uint64_t group = test::debugGroup(list);
    CHECK(state.counts.nativeRecordCalls == calls + group + 1 + 4 + label + 14 + 1 + 1 + group);
    const uint32_t pair = state.scopeLog.back().timestamp;
    CHECK(pair != core::kNoTimestamp);
    CHECK(pair % 2 == 0);
    CHECK(CommandListImpl::of(list).state.scopeTimestamps.empty());
    submitFrame(device, std::array{ list });
    retireOpenFrame(device);
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 1);
    CHECK(report[0].label == "test.upscale");
    CHECK(std::isfinite(report[0].gpuMilliseconds));
    CHECK(report[0].gpuMilliseconds > 0.0);
    device.endFrame();
    kit.kit.destroyDevice();
}

TEST_CASE("a frame of passes, scopes inside them and upscales times the passes and upscales, leaves the inner scope at zero and logs no warning", "[metal4]")
{
    const WarningScope warnings;
    {
        test::UpscaleKit kit(QueueType::Graphics, test::UpscaleKit::defaultDesc(), false, true);
        Device device = kit.kit.device;
        CommandList list = kit.kit.list;
        const Drawing drawing(device);
        drawing.moveTarget(list);
        drawing.begin(list, "test.pass");
        list.beginScope("test.inner");
        list.draw(3);
        list.endScope();
        list.endRenderPass();
        kit.params.label = "test.upscale";
        kit.upscale();
        submitFrame(device, std::array{ list });
        retireOpenFrame(device);
        const std::span<const ScopeTiming> report = device.scopeTimings();
        REQUIRE(report.size() == 3);
        CHECK(report[0].label == "test.pass");
        test::checkPassTimed(report[0]);
        CHECK(report[1].label == "test.inner");
        CHECK(report[1].gpuMilliseconds == 0.0);
        CHECK(report[1].gpuBeginMilliseconds == 0.0);
        CHECK(report[2].label == "test.upscale");
        CHECK(std::isfinite(report[2].gpuBeginMilliseconds));
        CHECK(report[2].gpuBeginMilliseconds > 0.0);
        CHECK(std::isfinite(report[2].gpuMilliseconds));
        CHECK(report[2].gpuMilliseconds >= 0.0);
        device.endFrame();
        // A validating device warns at its destruction about every object left alive, which the case would count.
        drawing.destroy(device);
        for (const Texture texture : { kit.params.color, kit.params.depth, kit.params.motion, kit.params.output })
        {
            device.destroy(texture);
        }
        device.destroy(kit.upscaler);
        kit.kit.destroyDevice();
    }
    CHECK(g_warnings.empty());
}

TEST_CASE("nested scopes inside a pass end on the single render encoder after a later counted draw and write no timestamp", "[metal4]")
{
    Device device =
        test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const Drawing drawing(device);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    claimArenaPage(list);
    drawing.moveTarget(list);
    const core::CommandListCore& state = core::coreOf(list);
    const metal4::ListState& native = CommandListImpl::of(list).state;
    drawing.begin(list, "test.pass");
    list.draw(3);
    list.beginScope("test.outer");
    const uint32_t outer = state.scopeLog.back().timestamp;
    list.beginScope("test.inner");
    test::requireTimed(list);
    const uint32_t inner = state.scopeLog.back().timestamp;
    CHECK(outer == metal4::kScopeInPass);
    CHECK(inner == metal4::kScopeInPass);
    // The later counted draw stays on the same encoder that holds both groups.
    const uint64_t encoders = state.counts.encodersOpened;
    drawing.counted(device, list);
    list.draw(3);
    CHECK(state.counts.encodersOpened == encoders);
    REQUIRE(native.scopeTimestamps.size() == 3);
    // Each pop goes on that same encoder, which stays open: the inner scope's first, then the outer's.
    uint64_t calls = state.counts.nativeRecordCalls;
    list.endScope();
    CHECK(state.counts.nativeRecordCalls == calls + 1);
    CHECK(native.scopeTimestamps.size() == 2);
    calls = state.counts.nativeRecordCalls;
    list.endScope();
    CHECK(state.counts.nativeRecordCalls == calls + 1);
    CHECK(state.counts.encodersOpened == encoders);
    CHECK(CommandListImpl::of(list).encoders.kind() == metal4::EncoderKind::Render);
    REQUIRE(native.scopeTimestamps.size() == 1);
    list.endRenderPass();
    submitFrame(device, std::array{ list });
    retireOpenFrame(device);
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 3);
    const std::array<std::string_view, 3> labels{ "test.pass", "test.outer", "test.inner" };
    const std::array<uint32_t, 3> depths{ 0, 1, 2 };
    for (size_t i = 0; i < report.size(); ++i)
    {
        CAPTURE(i);
        CHECK(report[i].label == labels[i]);
        CHECK(report[i].depth == depths[i]);
    }
    CHECK(std::isfinite(report[0].gpuMilliseconds));
    CHECK(report[0].gpuMilliseconds > 0.0);
    CHECK(report[0].gpuBeginMilliseconds > 0.0);
    for (size_t i = 1; i < report.size(); ++i)
    {
        CAPTURE(i);
        CHECK(report[i].gpuMilliseconds == 0.0);
        CHECK(report[i].gpuBeginMilliseconds == 0.0);
    }
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a pass and an upscale past the slot's capacity write no timestamp, report zero and warn once, a scope inside the pass not counted", "[metal4]")
{
    constexpr uint32_t kCapacity = metal4::Timestamps::kSlotHeaps * metal4::Timestamps::kHeapEntries / 2;
    const WarningScope warnings;
    {
        test::UpscaleKit kit(QueueType::Graphics, test::UpscaleKit::defaultDesc(), false, true);
        Device device = kit.kit.device;
        CommandList list = kit.kit.list;
        claimArenaPage(list);
        const Drawing drawing(device);
        const Buffer a = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.a" }), "buffer");
        const Buffer b = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.b" }), "buffer");
        const core::CommandListCore& state = core::coreOf(list);
        // The native calls of each site: the upscale, the pass's begin through its first draw, whose encoder writes the
        // begin timestamp, the in-pass scope's begin and end, and the pass's end. The scope inside the pass writes no
        // timestamp in either round, so it owes no pair and its sites are alike.
        struct Sites
        {
            uint64_t upscale = 0;
            uint64_t begin = 0;
            uint64_t scopeBegin = 0;
            uint64_t scopeEnd = 0;
            uint64_t end = 0;
        };
        // The second round writes a buffer, a target and an upscale output of its own, so it owes no barrier for the first's.
        const Buffer c = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.c" }), "buffer");
        const Texture other = test::requireCreated(
            device.createTexture(
                TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.other" }
            ),
            "texture"
        );
        const Texture output = test::requireCreated(
            device.createTexture(
                TextureDesc{ .format = kit.desc.outputFormat,
                             .extent = { kit.desc.output.width, kit.desc.output.height, 1 },
                             .usage = TextureUsage::Storage | TextureUsage::RenderTarget,
                             .label = "test.output" }
            ),
            "texture"
        );
        drawing.moveTarget(list);
        test::moveNewTexture(list, other, Layout::ColorAttachment);
        test::moveNewTexture(list, output, Layout::ShaderWrite);
        const auto record = [&](const char* suffix, Upscaler upscaler, Buffer destination, Texture target) {
            Sites sites;
            uint64_t calls = state.counts.nativeRecordCalls;
            const auto delta = [&](uint64_t& site) {
                site = state.counts.nativeRecordCalls - calls;
                calls = state.counts.nativeRecordCalls;
            };
            kit.params.label = "test.upscale";
            list.upscale(upscaler, kit.params);
            delta(sites.upscale);
            // The copy takes the compute wait the upscale owes and the pass's encoder its render wait, in both rounds, so the
            // sites of the two rounds owe the same fences.
            list.copyBuffer(a, 0, destination, 0, 256);
            calls = state.counts.nativeRecordCalls;
            const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
            list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = std::string("test.pass") + suffix });
            list.setPipeline(drawing.pipeline);
            list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
            list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
            list.draw(3);
            delta(sites.begin);
            list.beginScope("test.inner");
            delta(sites.scopeBegin);
            list.endScope();
            delta(sites.scopeEnd);
            list.endRenderPass();
            delta(sites.end);
            return sites;
        };
        const Sites timed = record(".timed", kit.upscaler, b, drawing.target);
        // The upscale and the pass claimed two pairs; the rest of the slot's capacity goes to scopes outside a pass.
        recordScopes(list, kCapacity - 2);
        // An upscaler upscales once a frame, so the second round uses another.
        kit.params.output = output;
        const Upscaler second = test::requireCreated(device.createUpscaler(kit.desc), "upscaler");
        const Sites untimed = record(".untimed", second, c, other);
        CHECK(untimed.begin == timed.begin - 1);
        CHECK(untimed.scopeBegin == timed.scopeBegin);
        CHECK(untimed.scopeEnd == timed.scopeEnd);
        CHECK(untimed.end == timed.end - 1);
        CHECK(untimed.upscale == timed.upscale - 2);
        const std::vector<core::ScopeRecord>& log = state.scopeLog;
        REQUIRE(log.size() == kCapacity + 4);
        CHECK(log[log.size() - 3].timestamp == core::kNoTimestamp);
        CHECK(log[log.size() - 2].timestamp == core::kNoTimestamp);
        CHECK(log[log.size() - 1].timestamp == metal4::kScopeInPass);
        submitFrame(device, std::array{ list });
        retireOpenFrame(device);
        const std::span<const ScopeTiming> report = device.scopeTimings();
        REQUIRE(report.size() == kCapacity + 4);
        CHECK(report[0].label == "test.upscale");
        CHECK(report[0].gpuMilliseconds > 0.0);
        CHECK(report[1].label == "test.pass.timed");
        CHECK(report[1].gpuMilliseconds > 0.0);
        CHECK(report[2].label == "test.inner");
        CHECK(report[2].gpuMilliseconds == 0.0);
        CHECK(report[2].gpuBeginMilliseconds == 0.0);
        const std::array<std::string_view, 3> labels{ "test.upscale", "test.pass.untimed", "test.inner" };
        for (size_t i = 0; i < labels.size(); ++i)
        {
            const ScopeTiming& timing = report[kCapacity + 1 + i];
            CAPTURE(i);
            CHECK(timing.label == labels[i]);
            CHECK(timing.gpuMilliseconds == 0.0);
            CHECK(timing.gpuBeginMilliseconds == 0.0);
        }
        // The scope inside the pass is no scope that lost its time: only the upscale and the pass are counted.
        REQUIRE(g_warnings.size() == 1);
        CHECK(g_warnings[0].find("2 scope") != std::string::npos);
        CHECK(g_warnings[0].find("claimed timestamp pair(s) were never written") == std::string::npos);
        device.endFrame();
        device.destroy(c);
        device.destroy(other);
        device.destroy(output);
        device.destroy(second);
        kit.kit.destroyDevice();
    }
}

TEST_CASE("a device without scopeTimings sends the same debug groups and encoders with no timestamp and no counter heap", "[metal4]")
{
    // One list records a scope, a pass with a scope inside it, a pass whose leading counted draw opens a kernels' encoder
    // first, and an upscale: five scopes, four of which write a pair on a timed device; the scope inside the first pass
    // writes none. With debug markers each also sends one group, pushed once and popped once: the scope outside a pass,
    // the two passes and the upscale on the command buffer, the scope inside the first pass on its render encoder. Five
    // groups, ten calls.
    constexpr uint64_t kScopes = 5;
    constexpr uint64_t kPairs = 4;
    constexpr uint64_t kGroups = 5;
    struct Recorded
    {
        uint64_t calls = 0;
        uint64_t encoders = 0;
        std::vector<uint32_t> timestamps;
    };
    const auto record = [](bool timed, bool markers) {
        test::UpscaleKit kit(QueueType::Graphics, test::UpscaleKit::defaultDesc(), false, timed, markers);
        REQUIRE(CommandListImpl::of(kit.kit.list).state.markers == markers);
        Device device = kit.kit.device;
        CommandList list = kit.kit.list;
        const Drawing drawing(device);
        claimArenaPage(list);
        drawing.moveTarget(list);
        const core::CommandListCore& state = core::coreOf(list);
        const uint64_t calls = state.counts.nativeRecordCalls;
        const uint64_t encoders = state.counts.encodersOpened;
        list.beginScope("test.outer");
        list.endScope();
        drawing.begin(list, "test.pass");
        list.beginScope("test.inner");
        list.draw(3);
        list.endScope();
        list.endRenderPass();
        test::transition(list, drawing.target, Layout::ColorAttachment, Layout::ColorAttachment);
        drawing.begin(list, "test.counted");
        drawing.counted(device, list);
        list.endRenderPass();
        kit.upscale();
        if (timed)
        {
            test::requireTimed(list);
        }
        Recorded recorded{ .calls = state.counts.nativeRecordCalls - calls, .encoders = state.counts.encodersOpened - encoders };
        for (const core::ScopeRecord& scope : state.scopeLog)
        {
            recorded.timestamps.push_back(scope.timestamp);
        }
        CHECK(CommandListImpl::of(list).state.scopeTimestamps.empty());
        CHECK(CommandListImpl::of(list).state.scopeLabels.empty());
        CHECK(holdsNoHeap(device) == !timed);
        submitFrame(device, std::array{ list });
        retireOpenFrame(device);
        CHECK(device.scopeTimings().size() == (timed ? kScopes : 0));
        CHECK(holdsNoHeap(device) == !timed);
        device.endFrame();
        kit.kit.destroyDevice();
        return recorded;
    };
    const Recorded timed = record(true, true);
    const Recorded untimed = record(false, true);
    const Recorded bare = record(false, false);
    // The debug groups and every encoder are the same; only the two timestamp writes of each pair are gone.
    CHECK(untimed.calls == timed.calls - 2 * kPairs);
    CHECK(untimed.encoders == timed.encoders);
    REQUIRE(untimed.timestamps.size() == kScopes);
    for (const uint32_t timestamp : untimed.timestamps)
    {
        CHECK(timestamp == core::kNoTimestamp);
    }
    // The groups are sent, not only equal in both counts: the same recording with no debug markers sends two calls fewer for
    // each group, and one `setLabel` fewer for each encoder, since the encoders carry a label only with debug markers.
    CHECK(bare.encoders == untimed.encoders);
    CHECK(untimed.calls == bare.calls + 2 * kGroups + untimed.encoders);
}

TEST_CASE("a device without scopeTimings resolves and invalidates nothing at the frame wait", "[metal4]")
{
    // On a timed device the frame wait of a frame with scopes adds a resolve and an invalidation per used heap.
    for (const bool timed : { true, false })
    {
        CAPTURE(timed);
        Device device = test::requireCreated(createDevice({ .scopeTimings = timed, .framesInFlight = 2, .pipelineCacheData = false }), "device");
        for (const uint32_t scopes : { 0u, 3u })
        {
            device.beginFrame();
            CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
            recordScopes(list, scopes);
            submitFrame(device, std::array{ list });
            device.endFrame();
        }
        // Frame 3 retires the frame without scopes, frame 4 the one with them.
        const uint64_t plain = hostCallsOfBeginFrame(device);
        device.endFrame();
        CHECK(hostCallsOfBeginFrame(device) == plain + (timed ? 2 : 0));
        CHECK(device.scopeTimings().size() == (timed ? 3 : 0));
        CHECK(holdsNoHeap(device) == !timed);
        device.endFrame();
        destroyDevice(device);
    }
}

TEST_CASE("requireTimed fails a case whose list recorded a scope without a timestamp pair", "[metal4][!shouldfail]")
{
    // The guard of the count pins must fail, not pass, when a pair is missing: past the slot's capacity none is claimed.
    constexpr uint32_t kCapacity = metal4::Timestamps::kSlotHeaps * metal4::Timestamps::kHeapEntries / 2;
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    recordScopes(list, kCapacity + 1);
    // A failing guard throws here: the list is submitted, the frame closed and the device destroyed before the
    // failure propagates, so its counter heaps are not leaked.
    try
    {
        test::requireTimed(list);
    }
    catch (...)
    {
        submitFrame(device, std::array{ list });
        device.endFrame();
        destroyDevice(device);
        throw;
    }
    submitFrame(device, std::array{ list });
    device.endFrame();
    destroyDevice(device);
}

namespace {
    // The timestamps the GPU wrote into the first `count` entries of the slot's first heap. Read once the frame's work has
    // completed and before the slot is reused.
    uint32_t writtenEntries(Device device, uint32_t slot, uint32_t count)
    {
        MTL4::CounterHeap* heap = timestampsOf(device).heap(slot, 0);
        REQUIRE(heap != nullptr);
        const metal4::AutoreleasePool pool;
        const NS::Data* data = heap->resolveCounterRange(NS::Range::Make(0, count));
        REQUIRE(data != nullptr);
        REQUIRE(data->length() >= count * sizeof(MTL4::TimestampHeapEntry));
        const auto* entries = static_cast<const MTL4::TimestampHeapEntry*>(data->bytes());
        uint32_t written = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            written += entries[i].timestamp != 0 && entries[i].timestamp != MTL::CounterErrorValue ? 1 : 0;
        }
        return written;
    }

    size_t neverWrittenWarnings()
    {
        return static_cast<size_t>(std::ranges::count_if(g_warnings, [](const std::string& text) { return text.find("never written") != std::string::npos; }));
    }
} // namespace

TEST_CASE(
    "with debug markers off a scope inside a pass sends Metal nothing, claims no pair and reports zero, and a scope past the capacity still warns", "[metal4]"
)
{
    constexpr uint32_t kCapacity = metal4::Timestamps::kSlotHeaps * metal4::Timestamps::kHeapEntries / 2;
    const WarningScope warnings;
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    const Drawing drawing(device);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    claimArenaPage(list);
    drawing.moveTarget(list);
    const core::CommandListCore& state = core::coreOf(list);
    const metal4::ListState& native = CommandListImpl::of(list).state;
    const metal4::DrawState& draw = CommandListImpl::of(list).draw;
    const metal4::Encoders& encoders = CommandListImpl::of(list).encoders;
    REQUIRE_FALSE(native.markers);
    drawing.begin(list, "test.pass");
    const uint32_t passPair = state.scopeLog.back().timestamp;
    REQUIRE(passPair != core::kNoTimestamp);
    // What a scope inside the pass must leave as it was: the native calls, the encoders, the barriers and the pending state.
    const auto checkNothingSent = [&](const core::RecordCounts& before) {
        CHECK(state.counts.nativeRecordCalls == before.nativeRecordCalls);
        CHECK(state.counts.encodersOpened == before.encodersOpened);
        CHECK(state.counts.nativeBarriers == before.nativeBarriers);
        CHECK(native.scopeLabels.empty());
    };
    // No encoder is open yet: the scope opens none, and the pass's begin timestamp still waits for one.
    core::RecordCounts before = state.counts;
    list.beginScope("test.first");
    checkNothingSent(before);
    CHECK(encoders.kind() == metal4::EncoderKind::None);
    CHECK(draw.passBegin == passPair);
    CHECK(state.scopeLog.back().timestamp == metal4::kScopeInPass);
    REQUIRE(native.scopeTimestamps.size() == 2);
    CHECK(native.scopeTimestamps.back() == metal4::kScopeInPass);
    list.endScope();
    checkNothingSent(before);
    CHECK(encoders.kind() == metal4::EncoderKind::None);
    CHECK(native.scopeTimestamps.size() == 1);
    // A draw opens the encoder and a counted draw queues behind it; a scope neither flushes the queue nor sends anything.
    list.draw(3);
    REQUIRE(encoders.kind() == metal4::EncoderKind::Render);
    drawing.counted(device, list);
    REQUIRE(draw.setups.size() == 1);
    before = state.counts;
    list.beginScope("test.second");
    checkNothingSent(before);
    CHECK(draw.setups.size() == 1);
    CHECK(encoders.directRenderEncoder() == nullptr);
    CHECK(state.scopeLog.back().timestamp == metal4::kScopeInPass);
    list.endScope();
    checkNothingSent(before);
    CHECK(draw.setups.size() == 1);
    CHECK(encoders.directRenderEncoder() == nullptr);
    list.draw(3);
    CHECK(encoders.directRenderEncoder() != nullptr);
    list.endRenderPass();
    // The scopes took no pair: the next scope outside a pass gets the one after the pass's.
    recordScopes(list, 1);
    CHECK(state.scopeLog.back().timestamp == passPair + 2);
    // The pass and that scope hold two pairs; the rest of the slot's capacity goes to scopes outside a pass, and one more
    // finds the slot full.
    recordScopes(list, kCapacity - 2);
    CHECK(state.scopeLog.back().timestamp == 2 * (kCapacity - 1));
    recordScopes(list, 1);
    CHECK(state.scopeLog.back().timestamp == core::kNoTimestamp);
    const size_t records = state.scopeLog.size();
    REQUIRE(records == 1 + 2 + kCapacity);
    submitFrame(device, std::array{ list });
    retireOpenFrame(device);
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == records);
    CHECK(report[0].label == "test.pass");
    CHECK(std::isfinite(report[0].gpuMilliseconds));
    CHECK(report[0].gpuMilliseconds > 0.0);
    CHECK(report[0].gpuBeginMilliseconds > 0.0);
    for (size_t i = 1; i <= 2; ++i)
    {
        CAPTURE(i);
        CHECK(report[i].gpuMilliseconds == 0.0);
        CHECK(report[i].gpuBeginMilliseconds == 0.0);
    }
    CHECK(report.back().gpuMilliseconds == 0.0);
    CHECK(report.back().gpuBeginMilliseconds == 0.0);
    // One warning, for the scope past the capacity alone: the scopes inside the pass are counted in none.
    REQUIRE(g_warnings.size() == 1);
    CHECK(g_warnings[0].find("1 scope") != std::string::npos);
    CHECK(g_warnings[0].find("never written") == std::string::npos);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a pass with twelve scopes that each draw keeps its own time and writes exactly two timestamps", "[metal4]")
{
    constexpr uint32_t kScopes = 12;
    // The scopes send a group each with markers and nothing without; neither writes a timestamp.
    const bool markers = GENERATE(false, true);
    CAPTURE(markers);
    Device device =
        test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .debugMarkers = markers, .pipelineCacheData = false }), "device");
    const Drawing drawing(device);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    claimArenaPage(list);
    drawing.moveTarget(list);
    const core::CommandListCore& state = core::coreOf(list);
    const uint32_t slot = slotOf(device, list);
    drawing.begin(list, "test.pass");
    for (uint32_t i = 0; i < kScopes; ++i)
    {
        list.beginScope("test.scope");
        list.draw(3);
        list.endScope();
    }
    list.endRenderPass();
    test::requireTimed(list);
    REQUIRE(state.scopeLog.size() == 1 + kScopes);
    CHECK(state.scopeLog.front().timestamp == 0);
    for (size_t i = 1; i < state.scopeLog.size(); ++i)
    {
        CAPTURE(i);
        CHECK(state.scopeLog[i].timestamp == metal4::kScopeInPass);
    }
    submitFrame(device, std::array{ list });
    // The work is complete: of the first 64 entries of the slot's heap, the pass's two hold a timestamp and no other does.
    CHECK(writtenEntries(device, slot, 64) == 2);
    retireOpenFrame(device);
    const std::span<const ScopeTiming> report = device.scopeTimings();
    REQUIRE(report.size() == 1 + kScopes);
    CHECK(report[0].label == "test.pass");
    CHECK(std::isfinite(report[0].gpuMilliseconds));
    CHECK(report[0].gpuMilliseconds > 0.0);
    CHECK(report[0].gpuBeginMilliseconds > 0.0);
    for (size_t i = 1; i < report.size(); ++i)
    {
        CAPTURE(i);
        CHECK(report[i].depth == 1);
        CHECK(report[i].gpuMilliseconds == 0.0);
        CHECK(report[i].gpuBeginMilliseconds == 0.0);
    }
    device.endFrame();
    destroyDevice(device);
}

namespace {
    enum class Skipped : uint8_t
    {
        LeadingCounted,
        LaterCountedInScope,
        LaterCountedAfterScope,
        LeadingMesh,
        LaterMeshInScope,
        LaterMeshAfterScope,
        PlainNoInstances,
    };

    // Records one render pass whose only draw the GPU skips and checks what the report says of it. Every draw command is
    // valid and would draw: a counted draw has a record of a triangle or a mesh group and a count buffer that holds 0, and
    // the plain one a record of a triangle with no instance. The pass's begin must be above zero, its duration finite and not
    // negative, and no pair may be reported as never written. A later draw follows a scope on a device with debug markers,
    // which opens the encoder first.
    //
    // `maxCount` is 1 or 4, and the record buffers hold 4 valid records either way, because above 1 the backend takes another
    // path: at 1 a counted draw writes one native record and Metal draws it indirectly; above 1 it encodes into an indirect
    // command buffer that Metal executes with a range, or, with the `records` option and a later draw, writes `maxCount`
    // native records and draws each. A leading counted draw runs its setup kernel on a compute encoder ahead of the render
    // encoder, so the render encoder holds only the replayed draw. A later one queues behind the open render encoder, and
    // the flush records on that encoder, ahead of the replayed draw, a point draw of the setup pipeline with rasterization
    // off (one point at 1, `maxCount` points above 1) and a barrier after the vertex stage, which for a mesh draw also holds
    // back the object and mesh stages. The `InScope` kinds draw inside the marked scope, so the scope's end flushes; the
    // `AfterScope` kinds draw after that scope has closed, so the pass's end flushes.
    void passThatDrawsNothing(Skipped kind, uint32_t maxCount)
    {
        CAPTURE(maxCount);
        const bool mesh = kind == Skipped::LeadingMesh || kind == Skipped::LaterMeshInScope || kind == Skipped::LaterMeshAfterScope;
        const bool inScope = kind == Skipped::LaterCountedInScope || kind == Skipped::LaterMeshInScope;
        const bool afterScope = kind == Skipped::LaterCountedAfterScope || kind == Skipped::LaterMeshAfterScope;
        const bool later = inScope || afterScope;
        if (mesh)
        {
            test::requireMeshTasksIndirect();
        }
        const WarningScope warnings;
        Device device =
            test::requireCreated(createDevice({ .scopeTimings = true, .framesInFlight = 2, .debugMarkers = later, .pipelineCacheData = false }), "device");
        const Drawing drawing(device);
        const auto buffer = [&](std::span<const std::byte> bytes, const char* label) {
            return test::requireCreated(
                device.createBuffer(BufferDesc{ .size = bytes.size(), .usage = BufferUsage::IndirectArgs, .label = label }, bytes), "buffer"
            );
        };
        const uint32_t none = 0;
        const Buffer zeroCount = buffer(std::as_bytes(std::span(&none, 1)), "test.zero");
        const std::array<DrawIndirectArgs, 1> noInstances{ DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 0 } };
        const Buffer plain = buffer(std::as_bytes(std::span(noInstances)), "test.plain");
        const std::array<DrawIndirectArgs, 4> triangles{ DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 },
                                                         DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 },
                                                         DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 },
                                                         DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 } };
        const Buffer drawRecords = buffer(std::as_bytes(std::span(triangles)), "test.records4");
        const std::array<DrawMeshTasksIndirectArgs, 4> group{ DrawMeshTasksIndirectArgs{ .drawId = 0, .x = 1, .y = 1, .z = 1 },
                                                              DrawMeshTasksIndirectArgs{ .drawId = 1, .x = 1, .y = 1, .z = 1 },
                                                              DrawMeshTasksIndirectArgs{ .drawId = 2, .x = 1, .y = 1, .z = 1 },
                                                              DrawMeshTasksIndirectArgs{ .drawId = 3, .x = 1, .y = 1, .z = 1 } };
        const Buffer meshRecords = buffer(std::as_bytes(std::span(group)), "test.mesh");
        Pipeline meshPipeline;
        if (mesh)
        {
            const std::array colors{ ColorTarget{ .format = Format::RGBA8Unorm } };
            meshPipeline = test::requireCreated(
                device.createPipeline(
                    GraphicsPipelineDesc{
                        .mesh = { drawing.library, "msMain" }, .fragment = { drawing.library, "fsMain" }, .colors = colors, .label = "test.meshOnly" }
                ),
                "pipeline"
            );
        }
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        claimArenaPage(list);
        drawing.moveTarget(list);
        drawing.begin(list, "test.pass");
        if (mesh)
        {
            list.setPipeline(meshPipeline);
        }
        if (later)
        {
            list.beginScope("test.marked");
        }
        if (afterScope)
        {
            list.endScope();
        }
        switch (kind)
        {
        case Skipped::LeadingCounted:
        case Skipped::LaterCountedInScope:
        case Skipped::LaterCountedAfterScope: list.drawIndirect(device.address(drawRecords), maxCount, device.address(zeroCount)); break;
        case Skipped::LeadingMesh:
        case Skipped::LaterMeshInScope:
        case Skipped::LaterMeshAfterScope: list.drawMeshTasksIndirect(device.address(meshRecords), maxCount, device.address(zeroCount)); break;
        case Skipped::PlainNoInstances: list.drawIndirect(device.address(plain), 1); break;
        }
        if (inScope)
        {
            list.endScope();
        }
        list.endRenderPass();
        submitFrame(device, std::array{ list });
        retireOpenFrame(device);
        const std::span<const ScopeTiming> report = device.scopeTimings();
        REQUIRE(report.size() == (later ? 2u : 1u));
        CHECK(report[0].label == "test.pass");
        CHECK(report[0].gpuBeginMilliseconds > 0.0);
        CHECK(std::isfinite(report[0].gpuMilliseconds));
        CHECK(report[0].gpuMilliseconds >= 0.0);
        if (later)
        {
            CHECK(report[1].gpuMilliseconds == 0.0);
            CHECK(report[1].gpuBeginMilliseconds == 0.0);
        }
        device.endFrame();
        destroyDevice(device);
        CHECK(neverWrittenWarnings() == 0);
    }
} // namespace

TEST_CASE("a pass whose leading counted draw has a count of 0 on the GPU keeps its time", "[metal4]")
{
    passThatDrawsNothing(Skipped::LeadingCounted, GENERATE(1u, 4u));
}

TEST_CASE("a pass whose later counted draw has a count of 0 on the GPU, inside a marked scope, keeps its time", "[metal4]")
{
    passThatDrawsNothing(Skipped::LaterCountedInScope, GENERATE(1u, 4u));
}

TEST_CASE("a pass whose later counted draw has a count of 0 on the GPU, after a marked scope, keeps its time", "[metal4]")
{
    passThatDrawsNothing(Skipped::LaterCountedAfterScope, GENERATE(1u, 4u));
}

TEST_CASE("a pass whose leading counted mesh draw has a count of 0 on the GPU keeps its time", "[metal4]")
{
    passThatDrawsNothing(Skipped::LeadingMesh, GENERATE(1u, 4u));
}

TEST_CASE("a pass whose later counted mesh draw has a count of 0 on the GPU, inside a marked scope, keeps its time", "[metal4]")
{
    passThatDrawsNothing(Skipped::LaterMeshInScope, GENERATE(1u, 4u));
}

TEST_CASE("a pass whose later counted mesh draw has a count of 0 on the GPU, after a marked scope, keeps its time", "[metal4]")
{
    passThatDrawsNothing(Skipped::LaterMeshAfterScope, GENERATE(1u, 4u));
}

TEST_CASE("a pass whose only draw is a plain indirect draw of no instance keeps its time", "[metal4]")
{
    passThatDrawsNothing(Skipped::PlainNoInstances, 1);
}
