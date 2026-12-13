//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12LifetimeTests.cpp
/// @brief Tests that a device releases every native object it created and that a removed device aborts the entries that read it.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "D3D12Device.h"
#include "Support/Death.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <d3d12sdklayers.h>
#include <dxgi1_6.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>

using namespace rojoRHI;

namespace {
    uint64_t alignUp(uint64_t value, uint64_t alignment)
    {
        return (value + alignment - 1) / alignment * alignment;
    }
} // namespace

TEST_CASE("completedValue on a removed device reports removal and aborts", "[d3d12][death]")
{
    ROJORHI_EXPECT_ABORT("Device::completedValue found the D3D12 device removed", [] {
        Result<Device> created = createDevice();
        REQUIRE(created.has_value());
        Result<Fence> fence = created->createFence(0, "test.fence");
        REQUIRE(fence.has_value());
        const std::array<FenceValue, 1> signal{ FenceValue{ *fence, 1 } };
        created->queue(QueueType::Graphics).submit({}, {}, signal);
        DeviceImpl& impl = DeviceImpl::of(*created);
        impl.device()->RemoveDevice();
        (void)created->completedValue(*fence);
    });
}

TEST_CASE("a device with every resource type releases every native object at destruction", "[d3d12]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    Device device = *created;

    const std::array<std::byte, 64> bytes{};
    const Buffer gpu = test::requireCreated(device.createBuffer({ .size = bytes.size(), .memory = Memory::Gpu, .label = "test.gpu" }, bytes), "gpu buffer");
    const Buffer upload = test::requireCreated(device.createBuffer({ .size = 256, .memory = Memory::Upload, .label = "test.upload" }, bytes), "upload buffer");
    const Buffer readback = test::requireCreated(device.createBuffer({ .size = 256, .memory = Memory::Readback, .label = "test.readback" }), "readback buffer");

    // One heap holds a buffer and a texture, the texture at its own alignment after the buffer.
    const BufferDesc placedBuffer{ .size = 256, .usage = BufferUsage::ShaderWrite, .label = "test.placed.buffer" };
    const TextureDesc placedTexture{ .format = Format::RGBA8Unorm, .extent = { 16, 16, 1 }, .usage = TextureUsage::Sampled, .label = "test.placed.texture" };
    const PlacementRequirements bufferRequirements = device.placementRequirements(placedBuffer);
    const PlacementRequirements textureRequirements = device.placementRequirements(placedTexture);
    const uint64_t textureOffset = alignUp(bufferRequirements.size, textureRequirements.alignment);
    const Heap heap =
        test::requireCreated(device.createHeap({ .size = textureOffset + textureRequirements.size, .memory = Memory::Gpu, .label = "test.heap" }), "heap");
    const Buffer placedInHeap = test::requireCreated(device.createBuffer(placedBuffer, {}, { heap, 0 }), "placed buffer");
    const Texture textureInHeap = test::requireCreated(device.createTexture(placedTexture, {}, { heap, textureOffset }), "placed texture");

    const std::array<std::byte, 64> texels{};
    const TextureData level{ .bytes = texels, .bytesPerRow = 16 };
    const Texture textured = test::requireCreated(
        device.createTexture(
            { .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Sampled, .label = "test.textured" }, std::span(&level, 1)
        ),
        "sampled texture"
    );
    const Texture target = test::requireCreated(
        device.createTexture(
            { .format = Format::RGBA8Unorm, .extent = { 8, 8, 1 }, .usage = TextureUsage::RenderTarget | TextureUsage::Sampled, .label = "test.target" }
        ),
        "target texture"
    );

    const ViewIndex view = test::requireCreated(device.createView(textured, {}), "view");
    const SamplerIndex sampler = test::requireCreated(device.createSampler({ .label = "test.sampler" }), "sampler");
    const IndexRange range = test::requireCreated(device.reserveViews(4), "reserved views");
    device.writeView(range, 1, textured, {});
    const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");

    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    (void)list.uploadFrameData(bytes);
    list.end();
    const std::array<CommandList, 1> lists{ list };
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
    device.queue(QueueType::Graphics).submit(lists, {}, signal);
    device.endFrame();
    CHECK(device.wait({ fence, 1 }, UINT64_MAX));

    // Half of the objects go before the device does; the device releases the rest. The view and the range slot that hold
    // views of the textured texture go before it (VU-rojo-texture-0028).
    device.destroy(gpu);
    device.destroy(readback);
    device.destroy(placedInHeap);
    device.destroy(view);
    device.release(range);
    device.destroy(textured);
    device.destroy(fence);
    (void)upload;
    (void)textureInHeap;
    (void)target;
    (void)sampler;
    destroyDevice(device);
}
