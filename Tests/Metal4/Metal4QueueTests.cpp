//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4QueueTests.cpp
/// @brief Tests Metal 4 fences and submission against the native events and queues they drive.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Metal4Device.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <Metal/Metal.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace rojoRHI;

namespace {
    MTL::SharedEvent* eventOf(Device device, Fence fence)
    {
        return static_cast<MTL::SharedEvent*>(DeviceImpl::of(device).core.pool<Fence>().native(fence));
    }

    // Read inside a pool because the getter autoreleases.
    std::string labelOf(MTL::SharedEvent* event)
    {
        const metal4::AutoreleasePool pool;
        return metal4::toStdString(event->label());
    }

    void signalOn(Device device, QueueType type, std::span<const FenceValue> signal)
    {
        device.queue(type).submit({}, {}, signal);
    }

#ifndef NDEBUG
    struct CapturedMessage
    {
        MessageSeverity severity;
        std::string message;
    };

    struct MessageCapture
    {
        std::mutex mutex;
        std::vector<CapturedMessage> messages;
    };

    void collectMessage(MessageSeverity severity, std::string_view message, void* user)
    {
        auto* capture = static_cast<MessageCapture*>(user);
        const std::lock_guard lock(capture->mutex);
        capture->messages.push_back({ severity, std::string(message) });
    }

    // Routes messages to `capture` for its scope and clears the callback on every exit.
    class MessageScope
    {
      public:
        explicit MessageScope(MessageCapture& capture)
        {
            setMessageCallback(collectMessage, &capture);
        }

        MessageScope(const MessageScope&) = delete;
        MessageScope& operator=(const MessageScope&) = delete;

        ~MessageScope()
        {
            setMessageCallback(nullptr, nullptr);
        }
    };

    struct TimingCapture
    {
        std::vector<metal4::CommitTime> times;
    };

    void collectCommitTime(void* user, const metal4::CommitTime& time)
    {
        static_cast<TimingCapture*>(user)->times.push_back(time);
    }
#endif
} // namespace

TEST_CASE("a fence's event starts at the fence's initial value and carries its label", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Fence named = test::requireCreated(device.createFence(7, "test.fence"), "fence");
    MTL::SharedEvent* event = eventOf(device, named);
    REQUIRE(event != nullptr);
    CHECK(event->signaledValue() == 7);
    CHECK(labelOf(event) == "test.fence");
    const Fence unnamed = test::requireCreated(device.createFence(0, ""), "fence");
    CHECK(eventOf(device, unnamed)->signaledValue() == 0);
    CHECK(labelOf(eventOf(device, unnamed)) == "rojorhi.fence.unnamed");
    CHECK(eventOf(device, unnamed) != event);
    destroyDevice(device);
}

TEST_CASE("completedValue reports what the event has reached once the GPU signals it", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 5 } };
    signalOn(device, QueueType::Compute, signal);
    REQUIRE(eventOf(device, fence)->waitUntilSignaledValue(5, 10'000));
    const Counters before = device.counters();
    CHECK(device.completedValue(fence) == 5);
    CHECK(device.counters().nativeHostCalls == before.nativeHostCalls + 1);
    // The value the call observed is the core's too: a poll needs no native wait.
    const Counters polled = device.counters();
    CHECK(device.wait({ fence, 5 }, 0));
    CHECK(device.counters().nativeHostCalls == polled.nativeHostCalls);
    destroyDevice(device);
}

TEST_CASE("a Release build records no submitted fence value, which only the checks read", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 5 } };
    signalOn(device, QueueType::Compute, signal);
    REQUIRE(eventOf(device, fence)->waitUntilSignaledValue(5, 10'000));
    uint64_t submitted = 0;
    DeviceImpl::of(device).core.pool<Fence>().update(fence, [&](const core::FenceRecord& record) { submitted = record.submitted; });
#ifdef NDEBUG
    // Neither checkSubmit nor recordSignals touched the record: Release takes no fence pool lock to submit.
    CHECK(submitted == 0);
#else
    CHECK(submitted == 5);
#endif
    // The completed value, which Release reads, still comes from the event.
    CHECK(device.completedValue(fence) == 5);
    destroyDevice(device);
}

TEST_CASE("submit commits the residency set only when an allocation joined or left it", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    Queue queue = device.queue(QueueType::Graphics);
    // Device creation leaves its ID tables to the first commit.
    const Counters created = device.counters();
    queue.submit({});
    const Counters first = device.counters();
    CHECK(first.nativeHostCalls == created.nativeHostCalls + 1);
    queue.submit({});
    const Counters unchanged = device.counters();
    CHECK(unchanged.nativeHostCalls == first.nativeHostCalls);
    const Buffer buffer = test::requireCreated(device.createBuffer({ .size = 256 }), "buffer");
    const Counters joined = device.counters();
    queue.submit({});
    CHECK(device.counters().nativeHostCalls == joined.nativeHostCalls + 1);
    device.destroy(buffer);
    for (int frame = 0; frame < 3; ++frame)
    {
        device.beginFrame();
        device.endFrame();
    }
    const Counters left = device.counters();
    queue.submit({});
    CHECK(device.counters().nativeHostCalls == left.nativeHostCalls + 1);
    const Counters settled = device.counters();
    queue.submit({});
    CHECK(device.counters().nativeHostCalls == settled.nativeHostCalls);
    destroyDevice(device);
}

TEST_CASE("Device::wait with a finite timeout returns false for a value nothing will signal", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Fence fence = test::requireCreated(device.createFence(3, "test.fence"), "fence");
    const Counters before = device.counters();
    CHECK_FALSE(device.wait({ fence, 4 }, 1'000'000));
    CHECK(device.counters().nativeHostCalls == before.nativeHostCalls + 1);
    CHECK(device.completedValue(fence) == 3);
    // A value already reached is answered by the core, with no native wait.
    const Counters reached = device.counters();
    CHECK(device.wait({ fence, 3 }, 1'000'000));
    CHECK(device.counters().nativeHostCalls == reached.nativeHostCalls);
    destroyDevice(device);
}

TEST_CASE("a submission's waits and signals each count one native call", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Fence a = test::requireCreated(device.createFence(2, "test.a"), "fence");
    const Fence b = test::requireCreated(device.createFence(0, "test.b"), "fence");
    const Fence c = test::requireCreated(device.createFence(0, "test.c"), "fence");
    const Fence d = test::requireCreated(device.createFence(0, "test.d"), "fence");
    Queue queue = device.queue(QueueType::Copy);
    const Counters start = device.counters();
    queue.submit({});
    const Counters empty = device.counters();
    const std::array<FenceValue, 2> wait{ FenceValue{ a, 2 }, FenceValue{ a, 1 } };
    const std::array<FenceValue, 3> signal{ FenceValue{ b, 1 }, FenceValue{ c, 1 }, FenceValue{ d, 1 } };
    queue.submit({}, wait, signal);
    const Counters carried = device.counters();
    // A submission with no list commits no command buffer: an empty one makes no native call.
    CHECK(empty.nativeSubmitCalls == start.nativeSubmitCalls);
    // Two waits, three signals and the signal of the queue's progress event, which releases the events it holds.
    CHECK(carried.nativeSubmitCalls == empty.nativeSubmitCalls + 6);
    for (const Fence fence : { b, c, d })
    {
        CHECK(device.wait({ fence, 1 }, UINT64_MAX));
    }
    destroyDevice(device);
}

TEST_CASE("a queue wait on a fence's initial value passes at once on the GPU", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Fence started = test::requireCreated(device.createFence(4, "test.started"), "fence");
    const Fence done = test::requireCreated(device.createFence(0, "test.done"), "fence");
    const std::array<FenceValue, 1> wait{ FenceValue{ started, 4 } };
    const std::array<FenceValue, 1> signal{ FenceValue{ done, 1 } };
    device.queue(QueueType::Copy).submit({}, wait, signal);
    CHECK(device.wait({ done, 1 }, UINT64_MAX));
    CHECK(eventOf(device, done)->signaledValue() == 1);
    destroyDevice(device);
}

TEST_CASE("a queue waits on the GPU for a value another queue signals", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Fence first = test::requireCreated(device.createFence(0, "test.first"), "fence");
    const Fence second = test::requireCreated(device.createFence(0, "test.second"), "fence");
    const std::array<FenceValue, 1> firstSignal{ FenceValue{ first, 1 } };
    const std::array<FenceValue, 1> secondSignal{ FenceValue{ second, 1 } };
    // The compute queue waits for a value submitted for signal on the copy queue before signalling its own fence.
    signalOn(device, QueueType::Copy, firstSignal);
    device.queue(QueueType::Compute).submit({}, firstSignal, secondSignal);
    CHECK(device.wait({ second, 1 }, UINT64_MAX));
    CHECK(eventOf(device, first)->signaledValue() >= 1);
    CHECK(device.completedValue(first) == 1);
    destroyDevice(device);
}

TEST_CASE("lists of a frame submitted on three queues from three threads join the graphics queue", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const std::array<QueueType, 3> types{ QueueType::Graphics, QueueType::Compute, QueueType::Copy };
    std::array<Fence, 3> fences{};
    for (size_t i = 0; i < fences.size(); ++i)
    {
        fences[i] = test::requireCreated(device.createFence(0, "test.fence"), "fence");
    }
    for (uint64_t frame = 1; frame <= 8; ++frame)
    {
        device.beginFrame();
        std::vector<std::thread> threads;
        for (size_t i = 0; i < types.size(); ++i)
        {
            threads.emplace_back([&, i] {
                CommandList list = device.acquireCommandList(types[i], "test.list");
                list.end();
                const std::array<CommandList, 1> lists{ list };
                const std::array<FenceValue, 1> signal{ FenceValue{ fences[i], frame } };
                device.queue(types[i]).submit(lists, {}, signal);
            });
        }
        for (std::thread& thread : threads)
        {
            thread.join();
        }
        // The frame's compute and copy work joins the graphics queue before the frame ends.
        const std::array<FenceValue, 2> join{ FenceValue{ fences[1], frame }, FenceValue{ fences[2], frame } };
        device.queue(QueueType::Graphics).submit({}, join);
        device.endFrame();
    }
    for (const Fence fence : fences)
    {
        CHECK(device.wait({ fence, 8 }, UINT64_MAX));
    }
    destroyDevice(device);
}

TEST_CASE("destroyDevice straight after submissions drains every signal first", "[metal4]")
{
    for (int round = 0; round < 20; ++round)
    {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        // One fence per queue: signals of one fence from two queues with nothing between them have no single result
        // (VU-rojo-queue-0009).
        std::array<MTL::SharedEvent*, 3> events{};
        for (uint64_t queue = 0; queue < events.size(); ++queue)
        {
            const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
            events[queue] = eventOf(device, fence);
            // Kept alive past the device, so the value the drain reached can be read.
            events[queue]->retain();
            const std::array<FenceValue, 1> signal{ FenceValue{ fence, queue + 1 } };
            signalOn(device, static_cast<QueueType>(queue), signal);
        }
        destroyDevice(device);
        const metal4::AutoreleasePool pool;
        for (uint64_t queue = 0; queue < events.size(); ++queue)
        {
            CHECK(events[queue]->signaledValue() == queue + 1);
            events[queue]->release();
        }
    }
}

TEST_CASE("a queue's native wait holds back its signal until another queue signals the value", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    const Fence x = test::requireCreated(device.createFence(0, "test.x"), "fence");
    const Fence y = test::requireCreated(device.createFence(0, "test.y"), "fence");
    MTL::SharedEvent* raw = impl.device->newSharedEvent();
    REQUIRE(raw != nullptr);
    // The copy queue cannot signal x before the test releases it.
    impl.queues[static_cast<size_t>(QueueType::Copy)].native->wait(raw, 1);
    const std::array<FenceValue, 1> xSignal{ FenceValue{ x, 1 } };
    const std::array<FenceValue, 1> ySignal{ FenceValue{ y, 1 } };
    signalOn(device, QueueType::Copy, xSignal);
    device.queue(QueueType::Compute).submit({}, xSignal, ySignal);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(eventOf(device, y)->signaledValue() == 0);
    CHECK(device.completedValue(y) == 0);
    raw->setSignaledValue(1);
    CHECK(device.wait({ y, 1 }, UINT64_MAX));
    CHECK(device.completedValue(x) == 1);
    destroyDevice(device);
    const metal4::AutoreleasePool pool;
    raw->release();
}

TEST_CASE("a fence destroyed while a fence-only submission outside a frame uses it keeps its event until the queue passes it", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    QueueImpl& compute = impl.queues[static_cast<size_t>(QueueType::Compute)];
    const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
    MTL::SharedEvent* event = eventOf(device, fence);
    MTL::SharedEvent* raw = impl.device->newSharedEvent();
    REQUIRE(raw != nullptr);
    compute.native->wait(raw, 1);
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
    signalOn(device, QueueType::Compute, signal);
    device.destroy(fence);
    // The fence retires with the second frame slot after the call; the blocked queue still waits to signal its event.
    for (int frame = 0; frame < 3; ++frame)
    {
        device.beginFrame();
        device.endFrame();
    }
    CHECK(impl.core.pool<Fence>().native(fence) == nullptr);
    {
        std::lock_guard lock(impl.retiringMutex);
        REQUIRE(impl.retiringEvents.size() == 1);
        CHECK(impl.retiringEvents.front().event == event);
    }
    raw->setSignaledValue(1);
    REQUIRE(compute.progress->waitUntilSignaledValue(compute.progressValue.load(), 10'000));
    CHECK(event->signaledValue() == 1);
    // The next reuse of a frame slot releases what every queue has passed.
    device.beginFrame();
    device.endFrame();
    {
        std::lock_guard lock(impl.retiringMutex);
        CHECK(impl.retiringEvents.empty());
    }
    destroyDevice(device);
    const metal4::AutoreleasePool pool;
    raw->release();
}

TEST_CASE("destroying a fence no submission named keeps nothing and reads no progress", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    device.destroy(test::requireCreated(device.createFence(0, "test.fence"), "fence"));
    const Counters before = device.counters();
    for (int frame = 0; frame < 3; ++frame)
    {
        device.beginFrame();
        device.endFrame();
    }
    // Only the frame wait of the third frame is a host call.
    CHECK(device.counters().nativeHostCalls == before.nativeHostCalls + 1);
    {
        std::lock_guard lock(impl.retiringMutex);
        CHECK(impl.retiringEvents.empty());
    }
    destroyDevice(device);
}

TEST_CASE("fences destroyed without any frame keep a bounded number of events", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    QueueImpl& compute = impl.queues[static_cast<size_t>(QueueType::Compute)];
    size_t greatest = 0;
    for (int round = 0; round < 200; ++round)
    {
        const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
        const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
        signalOn(device, QueueType::Compute, signal);
        // The queue has passed the submission, so the destroy that keeps the event may release it at once.
        REQUIRE(compute.progress->waitUntilSignaledValue(compute.progressValue.load(), 10'000));
        device.destroy(fence);
        std::lock_guard lock(impl.retiringMutex);
        greatest = std::max(greatest, impl.retiringEvents.size());
    }
    CHECK(greatest <= 1);
    destroyDevice(device);
}

TEST_CASE("a fence-only submission signals queue progress on the compute and copy queues only", "[metal4]")
{
    const QueueType type = GENERATE(QueueType::Graphics, QueueType::Compute, QueueType::Copy);
    CAPTURE(type);
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
    const Counters before = device.counters();
    signalOn(device, type, signal);
    const uint64_t progress = type == QueueType::Graphics ? 0 : 1;
    // The signal, then the progress signal of a queue no frame joins outside its lists.
    CHECK(device.counters().nativeSubmitCalls == before.nativeSubmitCalls + 1 + progress);
    CHECK(impl.queues[static_cast<size_t>(type)].progressValue.load() == progress);
    CHECK(device.wait({ fence, 1 }, UINT64_MAX));
    destroyDevice(device);
}

TEST_CASE("submissions with lists signal no queue progress, whatever fences they name", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    const Fence computeDone = test::requireCreated(device.createFence(0, "test.computeDone"), "fence");
    const Fence graphicsDone = test::requireCreated(device.createFence(0, "test.graphicsDone"), "fence");
    device.beginFrame();
    CommandList compute = device.acquireCommandList(QueueType::Compute, "test.compute");
    compute.end();
    CommandList graphics = device.acquireCommandList(QueueType::Graphics, "test.graphics");
    graphics.end();
    const std::array<CommandList, 1> computeLists{ compute };
    const std::array<CommandList, 1> graphicsLists{ graphics };
    const std::array<FenceValue, 1> computeSignal{ FenceValue{ computeDone, 1 } };
    const std::array<FenceValue, 1> graphicsSignal{ FenceValue{ graphicsDone, 1 } };
    const Counters before = device.counters();
    device.queue(QueueType::Compute).submit(computeLists, {}, computeSignal);
    const Counters computed = device.counters();
    // The graphics submission joins the frame's compute work.
    device.queue(QueueType::Graphics).submit(graphicsLists, computeSignal, graphicsSignal);
    const Counters joined = device.counters();
    device.endFrame();
    // The commit and the signal, then the wait, the commit and the signal.
    CHECK(computed.nativeSubmitCalls == before.nativeSubmitCalls + 2);
    CHECK(joined.nativeSubmitCalls == computed.nativeSubmitCalls + 3);
    for (const QueueImpl& queue : impl.queues)
    {
        CHECK(queue.progressValue.load() == 0);
    }
    CHECK(device.wait({ graphicsDone, 1 }, UINT64_MAX));
    destroyDevice(device);
}

TEST_CASE("a fence a frame's compute lists signal, destroyed in the frame, keeps its event until the frame retires", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
    MTL::SharedEvent* event = eventOf(device, fence);
    // The test's own reference, so the value reached can be read after the fence retires.
    event->retain();
    MTL::SharedEvent* raw = impl.device->newSharedEvent();
    REQUIRE(raw != nullptr);
    // The compute queue cannot run the frame's submission before the test releases it.
    impl.queues[static_cast<size_t>(QueueType::Compute)].native->wait(raw, 1);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Compute, "test.list");
    list.end();
    const std::array<CommandList, 1> lists{ list };
    // The submission's one signal is the one the frame joins through, so the join orders all its native calls.
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
    device.queue(QueueType::Compute).submit(lists, {}, signal);
    device.queue(QueueType::Graphics).submit({}, signal);
    device.destroy(fence);
    device.endFrame();
    device.beginFrame();
    device.endFrame();
    // The fence retires with the first frame, which the held compute queue keeps from completing: no event is kept beside
    // the fence's own reference.
    {
        std::lock_guard lock(impl.retiringMutex);
        CHECK(impl.retiringEvents.empty());
    }
    CHECK(impl.core.pool<Fence>().native(fence) == event);
    CHECK(event->signaledValue() == 0);
    raw->setSignaledValue(1);
    // The third frame waits for the first, whose graphics work waited for the compute signal, then retires the fence.
    device.beginFrame();
    CHECK(event->signaledValue() == 1);
    CHECK(impl.core.pool<Fence>().native(fence) == nullptr);
    device.endFrame();
    destroyDevice(device);
    const metal4::AutoreleasePool pool;
    event->release();
    raw->release();
}

TEST_CASE("a fence a graphics submission outside a frame signals keeps its event until the next frame retires", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
    MTL::SharedEvent* event = eventOf(device, fence);
    // The test's own reference, so the value reached can be read after the fence retires.
    event->retain();
    MTL::SharedEvent* raw = impl.device->newSharedEvent();
    REQUIRE(raw != nullptr);
    // The graphics queue cannot signal the fence before the test releases it.
    impl.queues[static_cast<size_t>(QueueType::Graphics)].native->wait(raw, 1);
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
    signalOn(device, QueueType::Graphics, signal);
    device.destroy(fence);
    for (int frame = 0; frame < 2; ++frame)
    {
        device.beginFrame();
        device.endFrame();
    }
    // The fence retires with the first frame, whose frame signal follows the held fence signal on the graphics queue.
    {
        std::lock_guard lock(impl.retiringMutex);
        CHECK(impl.retiringEvents.empty());
    }
    CHECK(impl.core.pool<Fence>().native(fence) == event);
    CHECK(event->signaledValue() == 0);
    raw->setSignaledValue(1);
    device.beginFrame();
    CHECK(event->signaledValue() == 1);
    CHECK(impl.core.pool<Fence>().native(fence) == nullptr);
    device.endFrame();
    destroyDevice(device);
    const metal4::AutoreleasePool pool;
    event->release();
    raw->release();
}

TEST_CASE("a compute or copy submission with lists and two signals signals queue progress", "[metal4]")
{
    const QueueType type = GENERATE(QueueType::Compute, QueueType::Copy);
    CAPTURE(type);
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    const Fence joined = test::requireCreated(device.createFence(0, "test.joined"), "fence");
    const Fence other = test::requireCreated(device.createFence(0, "test.other"), "fence");
    device.beginFrame();
    CommandList list = device.acquireCommandList(type, "test.list");
    list.end();
    const std::array<CommandList, 1> lists{ list };
    const std::array<FenceValue, 2> signal{ FenceValue{ joined, 1 }, FenceValue{ other, 1 } };
    const Counters before = device.counters();
    device.queue(type).submit(lists, {}, signal);
    // The commit, the two signals and the progress signal: a join through the first signal leaves the second unordered.
    CHECK(device.counters().nativeSubmitCalls == before.nativeSubmitCalls + 4);
    CHECK(impl.queues[static_cast<size_t>(type)].progressValue.load() == 1);
    const std::array<FenceValue, 1> join{ FenceValue{ joined, 1 } };
    device.queue(QueueType::Graphics).submit({}, join);
    device.endFrame();
    CHECK(device.wait({ other, 1 }, UINT64_MAX));
    destroyDevice(device);
}

TEST_CASE("formatCommitError names the queue, the undefined results and the error's domain, code and description", "[metal4]")
{
#ifdef NDEBUG
    SKIP("only Debug builds report failed submissions from commit feedback");
#else
    constexpr int64_t timeoutCode = static_cast<int64_t>(MTL4::CommandQueueErrorTimeout);
    const std::string graphics = metal4::formatCommitError(QueueType::Graphics, "MTL4CommandQueueErrorDomain", timeoutCode, "execution timed out");
    CHECK(graphics.find("graphics queue") != std::string::npos);
    CHECK(graphics.find("failed a submission") != std::string::npos);
    CHECK(graphics.find("undefined") != std::string::npos);
    CHECK(graphics.find("MTL4CommandQueueErrorDomain " + std::to_string(timeoutCode)) != std::string::npos);
    CHECK(graphics.find("execution timed out") != std::string::npos);

    constexpr int64_t internalCode = static_cast<int64_t>(MTL4::CommandQueueErrorInternal);
    const std::string compute = metal4::formatCommitError(QueueType::Compute, "MTL4CommandQueueErrorDomain", internalCode, "internal error");
    CHECK(compute.find("compute queue") != std::string::npos);
    CHECK(compute.find("MTL4CommandQueueErrorDomain " + std::to_string(internalCode)) != std::string::npos);

    const std::string copy = metal4::formatCommitError(QueueType::Copy, "", -1, "");
    CHECK(copy.find("copy queue") != std::string::npos);
    CHECK(copy.find("unknown domain") != std::string::npos);
    CHECK(copy.find("-1") != std::string::npos);
    CHECK(copy.find("no error description") != std::string::npos);
#endif
}

TEST_CASE("handleCommitFeedback reports failures only when requested and forwards CommitTime once", "[metal4]")
{
#ifdef NDEBUG
    SKIP("only Debug builds report failed submissions from commit feedback");
#else
    constexpr int64_t timeoutCode = static_cast<int64_t>(MTL4::CommandQueueErrorTimeout);
    const metal4::CommitErrorParts timeout{ "MTL4CommandQueueErrorDomain", timeoutCode, "execution timed out" };
    const metal4::CommitTime failedTime{ QueueType::Graphics, 7, 1.25, 2.5, true };
    const metal4::CommitTime okTime{ QueueType::Compute, 9, 3.0, 4.5, false };

    MessageCapture capture;
    const MessageScope scope(capture);

    SECTION("a failed submission with reporting on emits one Error naming the queue")
    {
        metal4::handleCommitFeedback(nullptr, nullptr, failedTime, true, timeout);
        REQUIRE(capture.messages.size() == 1);
        CHECK(capture.messages[0].severity == MessageSeverity::Error);
        CHECK(capture.messages[0].message.find("graphics queue") != std::string::npos);
        CHECK(capture.messages[0].message.find("MTL4CommandQueueErrorDomain " + std::to_string(timeoutCode)) != std::string::npos);
        CHECK(capture.messages[0].message.find("execution timed out") != std::string::npos);
    }

    SECTION("a failed submission with reporting off emits no message")
    {
        metal4::handleCommitFeedback(nullptr, nullptr, failedTime, false, timeout);
        CHECK(capture.messages.empty());
    }

    SECTION("a successful submission emits no message")
    {
        metal4::handleCommitFeedback(nullptr, nullptr, okTime, true, std::nullopt);
        CHECK(capture.messages.empty());
    }

    SECTION("a timing callback runs once with failed set for a failed submission and reporting on")
    {
        TimingCapture timing;
        metal4::handleCommitFeedback(collectCommitTime, &timing, failedTime, true, timeout);
        REQUIRE(capture.messages.size() == 1);
        CHECK(capture.messages[0].severity == MessageSeverity::Error);
        CHECK(capture.messages[0].message.find("graphics queue") != std::string::npos);
        REQUIRE(timing.times.size() == 1);
        CHECK(timing.times[0].queue == failedTime.queue);
        CHECK(timing.times[0].serial == failedTime.serial);
        CHECK(timing.times[0].gpuStartSeconds == failedTime.gpuStartSeconds);
        CHECK(timing.times[0].gpuEndSeconds == failedTime.gpuEndSeconds);
        CHECK(timing.times[0].failed);
    }

    SECTION("a timing callback runs once with failed set for a failed submission and reporting off")
    {
        TimingCapture timing;
        metal4::handleCommitFeedback(collectCommitTime, &timing, failedTime, false, timeout);
        CHECK(capture.messages.empty());
        REQUIRE(timing.times.size() == 1);
        CHECK(timing.times[0].queue == failedTime.queue);
        CHECK(timing.times[0].serial == failedTime.serial);
        CHECK(timing.times[0].gpuStartSeconds == failedTime.gpuStartSeconds);
        CHECK(timing.times[0].gpuEndSeconds == failedTime.gpuEndSeconds);
        CHECK(timing.times[0].failed);
    }

    SECTION("a timing callback runs once with failed clear for a successful submission and reporting on")
    {
        TimingCapture timing;
        metal4::handleCommitFeedback(collectCommitTime, &timing, okTime, true, std::nullopt);
        CHECK(capture.messages.empty());
        REQUIRE(timing.times.size() == 1);
        CHECK(timing.times[0].queue == okTime.queue);
        CHECK(timing.times[0].serial == okTime.serial);
        CHECK(timing.times[0].gpuStartSeconds == okTime.gpuStartSeconds);
        CHECK(timing.times[0].gpuEndSeconds == okTime.gpuEndSeconds);
        CHECK_FALSE(timing.times[0].failed);
    }

    SECTION("a timing callback runs once with failed clear for a successful submission and reporting off")
    {
        TimingCapture timing;
        metal4::handleCommitFeedback(collectCommitTime, &timing, okTime, false, std::nullopt);
        CHECK(capture.messages.empty());
        REQUIRE(timing.times.size() == 1);
        CHECK(timing.times[0].queue == okTime.queue);
        CHECK(timing.times[0].serial == okTime.serial);
        CHECK(timing.times[0].gpuStartSeconds == okTime.gpuStartSeconds);
        CHECK(timing.times[0].gpuEndSeconds == okTime.gpuEndSeconds);
        CHECK_FALSE(timing.times[0].failed);
    }
#endif
}
