//----------------------------------------------------------------------------------------------------------------------
/// @file FenceCoreTests.cpp
/// @brief Tests the pin a host wait or query holds on a fence through a destroy on another thread.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Fences.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <utility>

using namespace rojoRHI;

namespace {
    struct Retired
    {
        int fences = 0;
    };

    void onFence(void* context, core::FenceRecord&)
    {
        ++static_cast<Retired*>(context)->fences;
    }

    Device makeDevice()
    {
#ifdef NDEBUG
        constexpr bool validation = false;
#else
        constexpr bool validation = true;
#endif
        return test::requireCreated(createDevice({ .validation = validation, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    }

    uint32_t pinsOf(core::DeviceCore& core, Fence fence)
    {
        return core.pool<Fence>().pinCount(core::HandlePool<Fence, core::FenceRecord>::slotIndex(fence));
    }

    // Enough frames for the frame open at the destroy to retire.
    void runFrames(Device device, uint32_t count)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            device.beginFrame();
            device.endFrame();
        }
    }
} // namespace

TEST_CASE("a wait admitted before a destroy closes through its pin, and the fence retires after it", "[core]")
{
    Retired retired;
    Device device = makeDevice();
    core::DeviceCore& core = core::coreOf(device);
    core.setRetireHooks(core::RetireHooks{ .context = &retired, .fence = onFence });
    const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");

    core::AdmittedWait admitted = core::admitWait(core, FenceValue{ fence, 1 }, 1'000'000);
    CHECK_FALSE(admitted.reached);
    REQUIRE(admitted.pin);
    CHECK(pinsOf(core, fence) == 1);

    device.destroy(fence);
    runFrames(device, 3);
    CHECK(retired.fences == 0);

    // Through the handle, which the destroy made stale, this would fail VU-rojo-core-0002 in a Debug build.
    core::closeWait(core, admitted.pin, FenceValue{ fence, 1 });
    admitted.pin = core::FencePin{};
    CHECK(pinsOf(core, fence) == 0);
    CHECK(retired.fences == 0);
    runFrames(device, 1);
    CHECK(retired.fences == 1);
    destroyDevice(device);
    CHECK(retired.fences == 1);
}

TEST_CASE("a query admitted before a destroy closes through its pin", "[core]")
{
    Retired retired;
    Device device = makeDevice();
    core::DeviceCore& core = core::coreOf(device);
    core.setRetireHooks(core::RetireHooks{ .context = &retired, .fence = onFence });
    const Fence fence = test::requireCreated(device.createFence(4, "test.fence"), "fence");

    core::FencePin pin = core::admitQuery(core, fence);
    REQUIRE(pin);
    device.destroy(fence);
    runFrames(device, 3);
    CHECK(retired.fences == 0);
    CHECK(core::closeQuery(core, pin, fence, 2) == 4);
    pin = core::FencePin{};
    runFrames(device, 1);
    CHECK(retired.fences == 1);
    destroyDevice(device);
}

TEST_CASE("a wait on a reached value holds no pin", "[core]")
{
    Device device = makeDevice();
    core::DeviceCore& core = core::coreOf(device);
    const Fence fence = test::requireCreated(device.createFence(5, "test.fence"), "fence");
    core::AdmittedWait admitted = core::admitWait(core, FenceValue{ fence, 5 }, 0);
    CHECK(admitted.reached);
    CHECK_FALSE(admitted.pin);
    CHECK(pinsOf(core, fence) == 0);
    device.destroy(fence);
    destroyDevice(device);
}

TEST_CASE("a wait that closes after a destroy still orders the work before it ahead of another queue", "[core]")
{
#ifdef NDEBUG
    SKIP("validation exists only in a Debug build");
#else
    test::PassKit kit(QueueType::Graphics, true);
    core::DeviceCore& core = core::coreOf(kit.device);
    const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite, 256);
    const Buffer other = kit.buffer(BufferUsage::ShaderWrite, 256);
    const Fence fence = test::requireCreated(kit.device.createFence(0, "test.fence"), "fence");
    const std::array<FenceValue, 1> written{ FenceValue{ fence, 1 } };

    core::AdmittedWait admitted = core::admitWait(core, written[0], 1'000'000);
    REQUIRE(admitted.pin);
    kit.list.fillBuffer(buffer, 0, 256, 0);
    kit.list.end();
    const std::array<CommandList, 1> graphics{ kit.list };
    kit.device.queue(QueueType::Graphics).submit(graphics, {}, written);
    kit.device.destroy(fence);
    // The fence's signal history outlives the destroy while the wait holds it, so the wait publishes the value.
    core::closeWait(core, admitted.pin, written[0]);
    admitted.pin = core::FencePin{};

    // Without that history this copy would fail VU-rojo-queue-0005.
    CommandList compute = kit.device.acquireCommandList(QueueType::Compute, "test.compute");
    compute.copyBuffer(buffer, 0, other, 0, 256);
    compute.end();
    const std::array<CommandList, 1> computes{ compute };
    kit.device.queue(QueueType::Compute).submit(computes);
    kit.joinQueues();
    kit.device.endFrame();
    kit.destroyDevice();
#endif
}
