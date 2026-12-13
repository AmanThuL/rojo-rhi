//----------------------------------------------------------------------------------------------------------------------
/// @file QueueDeathTests.cpp
/// @brief Death tests for the valid-usage rules of queues and fences in chapter 10.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Death.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>

using namespace rojoRHI;

TEST_CASE("VU-rojo-queue-0003 a fence appears twice in one signal list", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-queue-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
        const std::array<FenceValue, 2> signal{ FenceValue{ fence, 1 }, FenceValue{ fence, 2 } };
        device.queue(QueueType::Graphics).submit({}, {}, signal);
    });
}

TEST_CASE("VU-rojo-queue-0003 a signal value is not above the initial value", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-queue-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const Fence fence = test::requireCreated(device.createFence(5, "test.fence"), "fence");
        const std::array<FenceValue, 1> signal{ FenceValue{ fence, 5 } };
        device.queue(QueueType::Graphics).submit({}, {}, signal);
    });
}

TEST_CASE("VU-rojo-queue-0003 a signal value is not above the last submitted value", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-queue-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
        Queue queue = device.queue(QueueType::Graphics);
        const std::array<FenceValue, 1> first{ FenceValue{ fence, 4 } };
        queue.submit({}, {}, first);
        const std::array<FenceValue, 1> second{ FenceValue{ fence, 3 } };
        queue.submit({}, {}, second);
    });
}

TEST_CASE("VU-rojo-queue-0009 a fence signalled on Compute is signalled on Graphics with no wait between them", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-queue-0009", [] {
        Device device = test::requireCreated(createDevice({ .validation = true, .pipelineCacheData = false }), "device");
        const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
        const std::array<FenceValue, 1> first{ FenceValue{ fence, 1 } };
        const std::array<FenceValue, 1> second{ FenceValue{ fence, 2 } };
        device.queue(QueueType::Compute).submit({}, {}, first);
        device.queue(QueueType::Graphics).submit({}, {}, second);
    });
}

TEST_CASE("VU-rojo-queue-0009 a fence is signalled on Graphics after a wait on a value Compute signalled before its last", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-queue-0009", [] {
        Device device = test::requireCreated(createDevice({ .validation = true, .pipelineCacheData = false }), "device");
        const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
        Queue compute = device.queue(QueueType::Compute);
        const std::array<FenceValue, 1> first{ FenceValue{ fence, 1 } };
        const std::array<FenceValue, 1> later{ FenceValue{ fence, 2 } };
        const std::array<FenceValue, 1> third{ FenceValue{ fence, 3 } };
        compute.submit({}, {}, first);
        compute.submit({}, {}, later);
        // Value 1 is ordered before the graphics signal, but the last signal, value 2, is not.
        device.queue(QueueType::Graphics).submit({}, first, third);
    });
}

TEST_CASE("VU-rojo-queue-0009 a fence is signalled on Graphics after a wait on a sibling fence of Compute's signal", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-queue-0009", [] {
        Device device = test::requireCreated(createDevice({ .validation = true, .pipelineCacheData = false }), "device");
        const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
        const Fence sibling = test::requireCreated(device.createFence(0, "test.sibling"), "sibling fence");
        const std::array<FenceValue, 2> both{ FenceValue{ sibling, 1 }, FenceValue{ fence, 1 } };
        const std::array<FenceValue, 1> siblingDone{ FenceValue{ sibling, 1 } };
        const std::array<FenceValue, 1> second{ FenceValue{ fence, 2 } };
        device.queue(QueueType::Compute).submit({}, {}, both);
        // A submission's signals are not ordered among themselves, so the sibling's value says nothing of the fence's.
        device.queue(QueueType::Graphics).submit({}, siblingDone, second);
    });
}

TEST_CASE("VU-rojo-queue-0009 a fence is signalled on Graphics after the CPU saw only a sibling fence of Compute's signal", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-queue-0009", [] {
        Device device = test::requireCreated(createDevice({ .validation = true, .pipelineCacheData = false }), "device");
        const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
        const Fence sibling = test::requireCreated(device.createFence(0, "test.sibling"), "sibling fence");
        const std::array<FenceValue, 2> both{ FenceValue{ sibling, 1 }, FenceValue{ fence, 1 } };
        const std::array<FenceValue, 1> second{ FenceValue{ fence, 2 } };
        device.queue(QueueType::Compute).submit({}, {}, both);
        if (device.wait({ sibling, 1 }, UINT64_MAX))
        {
            device.queue(QueueType::Graphics).submit({}, {}, second);
        }
    });
}

TEST_CASE("VU-rojo-queue-0009 the CPU saw a fence's value on Compute before Compute signalled it again", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-queue-0009", [] {
        Device device = test::requireCreated(createDevice({ .validation = true, .pipelineCacheData = false }), "device");
        const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
        Queue compute = device.queue(QueueType::Compute);
        const std::array<FenceValue, 1> first{ FenceValue{ fence, 1 } };
        const std::array<FenceValue, 1> later{ FenceValue{ fence, 2 } };
        const std::array<FenceValue, 1> third{ FenceValue{ fence, 3 } };
        compute.submit({}, {}, first);
        if (device.wait({ fence, 1 }, UINT64_MAX))
        {
            // The observation is of value 1; value 2 is the last signal now, and nothing orders Graphics after it.
            compute.submit({}, {}, later);
            device.queue(QueueType::Graphics).submit({}, {}, third);
        }
    });
}

TEST_CASE("VU-rojo-queue-0007 a wait value was above the greatest submitted for signal", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-queue-0007", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
        const std::array<FenceValue, 1> wait{ FenceValue{ fence, 1 } };
        device.queue(QueueType::Compute).submit({}, wait);
    });
}

TEST_CASE("VU-rojo-queue-0008 an unlimited wait names a value above the greatest submitted for signal", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-queue-0008", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
        (void)device.wait({ fence, 1 }, UINT64_MAX);
    });
}

TEST_CASE("VU-rojo-core-0004 a default-constructed Queue submits", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0004", [] {
        Queue queue;
        queue.submit({});
    });
}

TEST_CASE("VU-rojo-core-0001 a null Fence is waited on", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0001", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        (void)device.wait({ Fence{}, 1 }, 0);
    });
}

TEST_CASE("VU-rojo-core-0003 a Buffer's bits are waited on as a Fence", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const Buffer buffer = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.buffer" }), "buffer");
        (void)device.wait({ Fence{ buffer.bits }, 1 }, 0);
    });
}

TEST_CASE("VU-rojo-core-0002 a destroyed Fence is waited on", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0002", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
        device.destroy(fence);
        (void)device.wait({ fence, 1 }, 0);
    });
}
