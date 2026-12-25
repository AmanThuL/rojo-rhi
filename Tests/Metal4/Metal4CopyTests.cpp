//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4CopyTests.cpp
/// @brief Tests the native calls Metal 4 copies and fills record on the lazily opened compute encoder.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/Recording.h"
#include "Metal4Device.h"
#include "Metal4Recording.h"
#include "Support/Metal4/Metal4Timing.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <Metal/Metal.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

using namespace rojoRHI;

namespace {
    const metal4::Encoders& encodersOf(CommandList list)
    {
        return CommandListImpl::of(list).encoders;
    }

    // Fails the case when a scope `list` recorded holds no timestamp pair, since the pinned counts include both
    // timestamp writes.
    const core::RecordCounts& countsOf(CommandList list)
    {
        return test::timedCounts(list);
    }

    // Read inside a pool, because the getter autoreleases.
    std::string encoderLabel(CommandList list)
    {
        MTL4::ComputeCommandEncoder* encoder = encodersOf(list).computeEncoder();
        REQUIRE(encoder != nullptr);
        const metal4::AutoreleasePool pool;
        return metal4::toStdString(encoder->label());
    }

    void finish(Device device, CommandList list, QueueType type = QueueType::Graphics)
    {
        list.end();
        const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
        const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
        device.queue(type).submit(std::array{ list }, {}, signal);
        if (type != QueueType::Graphics)
        {
            // The graphics queue waits for the other queue's work before the frame ends (VU-rojo-device-0006).
            device.queue(QueueType::Graphics).submit({}, signal);
        }
        CHECK(device.wait({ fence, 1 }, UINT64_MAX));
        device.endFrame();
    }

    Texture texture8(Device device, TextureType type, uint32_t layers, uint32_t depth = 1)
    {
        return test::requireCreated(
            device.createTexture(
                TextureDesc{ .type = type,
                             .format = Format::RGBA8Unorm,
                             .extent = { 8, 8, depth },
                             .layers = layers,
                             .usage = TextureUsage::Sampled,
                             .label = "test.texture" }
            ),
            "texture"
        );
    }
} // namespace

TEST_CASE("the first copy opens a compute encoder labelled after the list and bound to its table", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const Buffer a = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.a" }), "buffer");
    const Buffer b = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.b" }), "buffer");
    device.beginFrame();
    const CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const uint64_t label = test::encoderLabel(list);
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::None);
    CHECK_FALSE(encodersOf(list).holdsWork());
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.nativeRecordCalls == 2);
    CommandList(list).copyBuffer(a, 0, b, 0, 256);
    REQUIRE(encodersOf(list).kind() == metal4::EncoderKind::Compute);
    REQUIRE(encodersOf(list).computeEncoder() != nullptr);
    CHECK(encodersOf(list).holdsWork());
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.encodersOpened == 1);
    // computeCommandEncoder, setLabel and setArgumentTable open it; copyFromBuffer is the copy.
    CHECK(counts2.nativeRecordCalls == 2 + 2 + label + 1);
    const std::string encoderName = encoderLabel(list);
    CHECK(encoderName == std::string(label != 0 ? "test.list" : ""));
    finish(device, list);
    destroyDevice(device);
}

TEST_CASE("copies share one encoder until a scope boundary closes it, and the next encoder takes the scope's label", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .debugMarkers = true, .pipelineCacheData = false }), "device");
    const Buffer a = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.a" }), "buffer");
    const Buffer b = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.b" }), "buffer");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Compute, "test.list");
    const uint64_t label = test::encoderLabel(list);
    list.copyBuffer(a, 0, b, 0, 64);
    list.copyBuffer(a, 64, b, 64, 64);
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.encodersOpened == 1);
    CHECK(counts.nativeRecordCalls == 2 + 2 + label + 2);
    // The scope closes the encoder (endEncoding) before its debug group and its begin timestamp.
    list.beginScope("test.scope");
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::None);
    CHECK_FALSE(encodersOf(list).holdsWork());
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.nativeRecordCalls == 6 + label + 3);
    list.copyBuffer(a, 128, b, 128, 64);
    const core::RecordCounts& counts3 = countsOf(list);
    CHECK(counts3.encodersOpened == 2);
    const std::string encoderName = encoderLabel(list);
    CHECK(encoderName == std::string(label != 0 ? "test.scope" : ""));
    list.copyBuffer(a, 192, b, 192, 64);
    const core::RecordCounts& counts4 = countsOf(list);
    CHECK(counts4.encodersOpened == 2);
    CHECK(counts4.nativeRecordCalls == 9 + label + 2 + label + 2);
    list.endScope();
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::None);
    const core::RecordCounts& counts5 = countsOf(list);
    CHECK(counts5.nativeRecordCalls == 13 + 2 * label + 3);
    // The last copy writes bytes the first wrote.
    list.barrier(
        std::array{ GlobalBarrier{ .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyWrite } }
    );
    list.copyBuffer(a, 0, b, 0, 64);
    const core::RecordCounts& counts6 = countsOf(list);
    CHECK(counts6.encodersOpened == 3);
    const std::string encoderName2 = encoderLabel(list);
    CHECK(encoderName2 == std::string(label != 0 ? "test.list" : ""));
    finish(device, list, QueueType::Compute);
    destroyDevice(device);
}

TEST_CASE("an equal-byte fill is one native fillBuffer", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const Buffer buffer = test::requireCreated(device.createBuffer({ .size = 256, .usage = BufferUsage::ShaderWrite, .label = "test.fill" }), "buffer");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const uint64_t label = test::encoderLabel(list);
    list.fillBuffer(buffer, 0, 128, 0x5A5A5A5Au);
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.encodersOpened == 1);
    CHECK(counts.nativeRecordCalls == 2 + 2 + label + 1);
    list.fillBuffer(buffer, 128, 128, 0u);
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.encodersOpened == 1);
    CHECK(counts2.nativeRecordCalls == 5 + label + 1);
    CHECK(encodersOf(list).holdsWork());
    finish(device, list);
    destroyDevice(device);
}

TEST_CASE("a three-layer buffer-to-texture copy is three native copies and a 3D copy is one", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const Texture array = texture8(device, TextureType::Tex2DArray, 3);
    const Texture volume = texture8(device, TextureType::Tex3D, 1, 4);
    // Read back from a second array, which needs no barrier after the copy into the first.
    const Texture source = texture8(device, TextureType::Tex2DArray, 3);
    const Buffer upload = test::requireCreated(device.createBuffer({ .size = 4 * 2048, .memory = Memory::Upload, .label = "test.upload" }), "upload buffer");
    const Buffer readback =
        test::requireCreated(device.createBuffer({ .size = 2 * 2048, .memory = Memory::Readback, .label = "test.readback" }), "readback buffer");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const uint64_t label = test::encoderLabel(list);
    const BufferTextureLayout layout{ .offset = 0, .rowPitch = 256, .rowsPerImage = 8 };
    test::moveNewTexture(list, array, Layout::CopyDst);
    test::moveNewTexture(list, volume, Layout::CopyDst);
    test::moveNewTexture(list, source, Layout::CopySrc);
    list.copyBufferToTexture(upload, layout, array, TextureRegion{ .layer = 0, .layers = 3, .extent = { 8, 8, 1 } });
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.nativeRecordCalls == 2 + 2 + label + 3);
    list.copyBufferToTexture(upload, layout, volume, TextureRegion{ .extent = { 8, 8, 4 } });
    const core::RecordCounts& counts2 = countsOf(list);
    CHECK(counts2.nativeRecordCalls == 7 + label + 1);
    // The texture-to-buffer direction splits the same way.
    list.copyTextureToBuffer(source, TextureRegion{ .layer = 1, .layers = 2, .extent = { 8, 8, 1 } }, readback, layout);
    const core::RecordCounts& counts3 = countsOf(list);
    CHECK(counts3.nativeRecordCalls == 8 + label + 2);
    CHECK(counts3.encodersOpened == 1);
    finish(device, list);
    device.destroy(source);
    destroyDevice(device);
}

TEST_CASE("end closes the open encoder before it ends the command buffer", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const Buffer a = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.a" }), "buffer");
    const Buffer b = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.b" }), "buffer");
    const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Copy, "test.list");
    list.copyBuffer(a, 0, b, 0, 256);
    const uint64_t before = countsOf(list).nativeRecordCalls;
    list.end();
    // endEncoding, then endCommandBuffer; the counts are read before the submission takes the scopes.
    CHECK(encodersOf(list).kind() == metal4::EncoderKind::None);
    CHECK(encodersOf(list).computeEncoder() == nullptr);
    const core::RecordCounts& counts = countsOf(list);
    CHECK(counts.nativeRecordCalls == before + 2);
    CHECK(counts.encodersOpened == 1);
    // The submission completes under the validation layer.
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
    device.queue(QueueType::Copy).submit(std::array{ list }, {}, signal);
    // The graphics queue waits for the copy before the frame ends (VU-rojo-device-0006).
    device.queue(QueueType::Graphics).submit({}, signal);
    CHECK(device.wait({ fence, 1 }, UINT64_MAX));
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("lists recorded on other threads than their acquisition each open their own encoder", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .scopeTimings = true, .pipelineCacheData = false }), "device");
    const Buffer a = test::requireCreated(device.createBuffer({ .size = 4096, .label = "test.a" }), "buffer");
    const Buffer b = test::requireCreated(device.createBuffer({ .size = 4096, .label = "test.b" }), "buffer");
    device.beginFrame();
    std::array<CommandList, 4> lists{};
    for (CommandList& list : lists)
    {
        list = device.acquireCommandList(QueueType::Graphics, "test.list");
    }
    std::vector<std::thread> threads;
    for (size_t i = 0; i < lists.size(); ++i)
    {
        threads.emplace_back([&lists, a, b, i] {
            for (uint64_t copy = 0; copy < 16; ++copy)
            {
                const uint64_t offset = (i * 16 + copy) * 64;
                lists[i].copyBuffer(a, offset, b, offset, 64);
            }
            lists[i].end();
        });
    }
    for (std::thread& thread : threads)
    {
        thread.join();
    }
    for (CommandList list : lists)
    {
        const core::RecordCounts& counts = countsOf(list);
        CHECK(counts.encodersOpened == 1);
        CHECK(counts.nativeRecordCalls == 2 + 2 + test::encoderLabel(list) + 16 + 2);
    }
    CHECK(encodersOf(lists[0]).computeEncoder() == nullptr);
    const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
    device.queue(QueueType::Graphics).submit(lists, {}, signal);
    CHECK(device.wait({ fence, 1 }, UINT64_MAX));
    device.endFrame();
    destroyDevice(device);
}
