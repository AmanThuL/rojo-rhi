//----------------------------------------------------------------------------------------------------------------------
/// @file NullHeapTests.cpp
/// @brief Tests what only the Null backend promises about heaps: its placement requirements and its unrounded size.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Memory.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

using namespace rojoRHI;

TEST_CASE("the Null device places a buffer at 256 bytes and rounds its size up to 256", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const PlacementRequirements small = device.placementRequirements(BufferDesc{ .size = 1 });
    CHECK(small.size == 256);
    CHECK(small.alignment == 256);
    CHECK(device.placementRequirements(BufferDesc{ .size = 256 }).size == 256);
    CHECK(device.placementRequirements(BufferDesc{ .size = 257 }).size == 512);
    destroyDevice(device);
}

TEST_CASE("the Null device's placement requirements do not depend on the memory class", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const PlacementRequirements gpu = device.placementRequirements(BufferDesc{ .size = 300, .memory = Memory::Gpu });
    const PlacementRequirements upload = device.placementRequirements(BufferDesc{ .size = 300, .memory = Memory::Upload });
    CHECK(gpu.size == upload.size);
    CHECK(gpu.alignment == upload.alignment);
    destroyDevice(device);
}

TEST_CASE("the Null device's heap is exactly the size requested", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Heap heap = test::requireCreated(device.createHeap({ .size = 1000 }), "heap");
    CHECK(core::checkedHeap(core::coreOf(device), heap).size == 1000);
    destroyDevice(device);
}
