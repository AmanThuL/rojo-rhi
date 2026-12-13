//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4NativeHandlesTests.cpp
/// @brief Tests the native lookups the benchmark harness's parity recorder reads: each returns the backend's own object.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "Metal4Device.h"
#include "Metal4Recording.h"
#include "Metal4Resources.h"
#include "NativeHandles.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <Metal/Metal.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

using namespace rojoRHI;

// The parity recorder sees R only through these lookups, so a lookup that answered with another object, or a role that
// left out one of the backend's own, would hide a difference from the gate.
TEST_CASE("the native lookups return the objects the backend made, and null for a destroyed handle", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);

    const Buffer buffer = test::requireCreated(device.createBuffer(BufferDesc{ .size = 256, .memory = Memory::Gpu, .label = "test.buffer" }), "buffer");
    CHECK(metal4::nativeBuffer(device, buffer) == metal4::bufferPayload(impl.core, buffer)->buffer);
    const Texture texture = test::requireCreated(
        device.createTexture(
            TextureDesc{
                .type = TextureType::Tex2D, .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Sampled, .label = "test.texture" }
        ),
        "texture"
    );
    CHECK(metal4::nativeTexture(device, texture) == static_cast<MTL::Texture*>(impl.core.pool<Texture>().native(texture)));
    CHECK(metal4::nativeQueue(device, QueueType::Graphics) == impl.queues[static_cast<size_t>(QueueType::Graphics)].native);
    const Heap heap = test::requireCreated(device.createHeap(HeapDesc{ .size = 65536, .label = "test.heap" }), "heap");
    CHECK(metal4::nativeHeap(device, heap) == static_cast<MTL::Heap*>(impl.core.pool<Heap>().native(heap)));

    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    MTL4::CommandBuffer* const commands = CommandListImpl::of(list).state.commandBuffer;
    const std::array<std::byte, 16> bytes{};
    (void)list.uploadFrameData(bytes);
    const Buffer page = core::coreOf(list).page.buffer;
    list.end();
    const std::array<CommandList, 1> lists = { list };
    device.queue(QueueType::Graphics).submit(lists);
    device.endFrame();

    // The page the list claimed is among the arena's, and the list's command buffer among the pools'.
    const std::vector<MTL::Buffer*> pages = metal4::nativeArenaPages(device);
    CHECK(std::ranges::find(pages, metal4::bufferPayload(impl.core, page)->buffer) != pages.end());
    const std::vector<MTL4::CommandBuffer*> buffers = metal4::nativeCommandLists(device);
    CHECK(std::ranges::find(buffers, commands) != buffers.end());

    device.destroy(buffer);
    device.destroy(texture);
    device.destroy(heap);
    CHECK(metal4::nativeBuffer(device, buffer) == nullptr);
    CHECK(metal4::nativeTexture(device, texture) == nullptr);
    CHECK(metal4::nativeHeap(device, heap) == nullptr);
    destroyDevice(device);
}

// A partial walk, one kind or one slot of several, would still compare equal by presence, so the set is checked exactly.
TEST_CASE("the indirect command buffer lookup returns every slot of every kind the lists hold", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    CHECK(metal4::nativeIndirectCommandBuffers(device).empty());

    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.icbs");
    metal4::IcbPool& icbs = CommandListImpl::of(list).draw.icbs;
    std::vector<const MTL::IndirectCommandBuffer*> taken;
    for (const metal4::IcbKind kind : { metal4::IcbKind::Draw, metal4::IcbKind::Draw, metal4::IcbKind::Indexed, metal4::IcbKind::Mesh })
    {
        taken.push_back(icbs.take(impl.device, impl.core, kind, 1).buffer);
    }
    list.end();
    const std::array<CommandList, 1> lists = { list };
    device.queue(QueueType::Graphics).submit(lists);
    device.endFrame();

    std::vector<const MTL::IndirectCommandBuffer*> found = metal4::nativeIndirectCommandBuffers(device);
    std::ranges::sort(taken);
    std::ranges::sort(found);
    CHECK(found == taken);
    destroyDevice(device);
}

TEST_CASE("the timestamp heap lookup returns the counter heaps a timed scope made", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    CHECK(metal4::nativeTimestampHeaps(device).empty());
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.timed");
    // The heap belongs to the slot of the frame that recorded the list.
    const uint64_t frame = core::coreOf(list).frame;
    list.beginScope("test.scope");
    list.endScope();
    list.end();
    const std::array<CommandList, 1> lists = { list };
    device.queue(QueueType::Graphics).submit(lists);
    device.endFrame();
    const std::vector<MTL4::CounterHeap*> heaps = metal4::nativeTimestampHeaps(device);
    REQUIRE(heaps.size() == 1);
    CHECK(heaps.front()->type() == MTL4::CounterHeapTypeTimestamp);
    const core::DeviceCore& deviceCore = DeviceImpl::of(device).core;
    CHECK(heaps.front() == DeviceImpl::of(device).timestamps.heap(static_cast<uint32_t>(frame % deviceCore.framesInFlight()), 0));
    destroyDevice(device);
}
