//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanIndirectTests.cpp
/// @brief Observes Vulkan draw commands, their push data and the draw identifiers that reach shaders.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Recording.h"
#include "Support/Backend.h"
#include "VulkanDevice.h"
#include "VulkanRecording.h"
#include "VulkanResources.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <span>
#include <string_view>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kEdge = 256;
    constexpr uint32_t kRowBytes = kEdge * sizeof(float);
    constexpr uint32_t kTexels = kEdge * kEdge;
    constexpr VkAddressCommandFlagsKHR kRangeFlags = VK_ADDRESS_COMMAND_FULLY_BOUND_BIT_KHR | VK_ADDRESS_COMMAND_STORAGE_BUFFER_USAGE_BIT_KHR;

    Device makeDevice()
    {
        Result<Device> created = createDevice({ .framesInFlight = 2, .pipelineCacheData = false });
        REQUIRE(created.has_value());
        return *created;
    }

    struct IndirectTestResources
    {
        IndirectTestResources() = default;

        ~IndirectTestResources()
        {
            if (target.bits != 0)
            {
                device.destroy(target);
            }
            if (done.bits != 0)
            {
                device.destroy(done);
            }
            destroyDevice(device);
        }

        IndirectTestResources(const IndirectTestResources&) = delete;
        IndirectTestResources& operator=(const IndirectTestResources&) = delete;

        Device device = makeDevice();
        Texture target = {};
        Fence done = {};
    };

    // Vulkan only borrows the push bytes for the duration of vkCmdPushDataEXT.
    struct Push
    {
        Push() = default;

        explicit Push(const VkPushDataInfoEXT& info) : offset(info.offset), size(info.data.size)
        {
            std::memcpy(bytes.data(), info.data.address, std::min<size_t>(size, bytes.size()));
        }

        template<typename T> T at(uint32_t byteOffset) const
        {
            T value;
            std::memcpy(&value, bytes.data() + byteOffset - offset, sizeof(value));
            return value;
        }

        uint32_t offset = 0;
        size_t size = 0;
        std::array<std::byte, 20> bytes = {};
    };

    // Each probe replaces one device entry while it lives and forwards every call to the original entry.
    template<typename Info, auto Entry, typename Observation = Info> class CommandProbe
    {
      public:
        explicit CommandProbe(Device device) : m_entry(DeviceImpl::of(device).vkd.*Entry), m_native(m_entry)
        {
            s_probe = this;
            m_entry = observe;
        }

        ~CommandProbe()
        {
            m_entry = m_native;
            s_probe = nullptr;
        }

        CommandProbe(const CommandProbe&) = delete;
        CommandProbe& operator=(const CommandProbe&) = delete;

        std::array<Observation, 8> calls = {};
        std::array<VkCommandBuffer, 8> commandBuffers = {};
        size_t count = 0;

      private:
        using Function = void(VKAPI_PTR*)(VkCommandBuffer, const Info*);

        static VKAPI_ATTR void VKAPI_CALL observe(VkCommandBuffer commands, const Info* info) noexcept
        {
            CommandProbe& probe = *s_probe;
            if (probe.count < probe.calls.size())
            {
                probe.calls[probe.count] = Observation(*info);
                probe.commandBuffers[probe.count] = commands;
            }
            ++probe.count;
            probe.m_native(commands, info);
        }

        static inline thread_local CommandProbe* s_probe = nullptr;
        Function& m_entry;
        Function m_native;
    };

    using PushProbe = CommandProbe<VkPushDataInfoEXT, &vulkan::DeviceTable::vkCmdPushDataEXT, Push>;
    using DrawProbe = CommandProbe<VkDrawIndirect2InfoKHR, &vulkan::DeviceTable::vkCmdDrawIndirect2KHR>;
    using CountedDrawProbe = CommandProbe<VkDrawIndirectCount2InfoKHR, &vulkan::DeviceTable::vkCmdDrawIndirectCount2KHR>;
    using CountedIndexedDrawProbe = CommandProbe<VkDrawIndirectCount2InfoKHR, &vulkan::DeviceTable::vkCmdDrawIndexedIndirectCount2KHR>;
    using CountedMeshDrawProbe = CommandProbe<VkDrawIndirectCount2InfoKHR, &vulkan::DeviceTable::vkCmdDrawMeshTasksIndirectCount2EXT>;
    using IndexedDrawProbe = CommandProbe<VkDrawIndirect2InfoKHR, &vulkan::DeviceTable::vkCmdDrawIndexedIndirect2KHR>;
    using MeshDrawProbe = CommandProbe<VkDrawIndirect2InfoKHR, &vulkan::DeviceTable::vkCmdDrawMeshTasksIndirect2EXT>;
    using IndexBindProbe = CommandProbe<VkBindIndexBuffer3InfoKHR, &vulkan::DeviceTable::vkCmdBindIndexBuffer3KHR>;

    ShaderLibrary load(Device device, std::string_view name)
    {
        const Result<ShaderLibrary> created = device.loadShaderLibrary(test::shaderLibraryFile(name), name);
        INFO((created ? "ok" : created.error().message));
        REQUIRE(created.has_value());
        return *created;
    }

    Pipeline create(Device device, GraphicsPipelineDesc desc)
    {
        const std::array colors{ ColorTarget{ .format = Format::R32Float } };
        desc.colors = colors;
        const Result<Pipeline> created = device.createPipeline(desc);
        INFO((created ? "ok" : created.error().message));
        REQUIRE(created.has_value());
        return *created;
    }

    Pipeline drawPipeline(Device device)
    {
        const ShaderLibrary library = load(device, "DrawOracle");
        return create(device, { .vertex = { library, "oracleVertexMain" }, .fragment = { library, "oracleFragmentMain" }, .label = "test.draw" });
    }

    Pipeline meshPipeline(Device device, bool withTask = false)
    {
        const ShaderLibrary library = load(device, "MeshOracle");
        GraphicsPipelineDesc desc{ .mesh = { library, withTask ? "oracleMeshMain" : "oracleMeshOnlyMain" },
                                   .fragment = { library, "meshFragmentMain" },
                                   .label = "test.mesh" };
        if (withTask)
        {
            desc.task = { library, "oracleTaskMain" };
        }
        return create(device, desc);
    }

    template<typename T, size_t N> Buffer input(Device device, const std::array<T, N>& values, BufferUsage usage = BufferUsage::IndirectArgs)
    {
        const auto bytes = std::as_bytes(std::span(values));
        const Result<Buffer> created = device.createBuffer({ .size = bytes.size(), .memory = Memory::Upload, .usage = usage, .label = "test.input" }, bytes);
        REQUIRE(created.has_value());
        return *created;
    }

    Buffer indexBuffer(Device device)
    {
        return input(device, std::array{ 0u, 1u, 2u }, BufferUsage::Index);
    }

    Buffer readbackBuffer(Device device)
    {
        const Result<Buffer> created = device.createBuffer({ .size = kRowBytes * kEdge, .memory = Memory::Readback, .label = "test.readback" });
        REQUIRE(created.has_value());
        return *created;
    }

    CommandList beginPass(IndirectTestResources& resources, Pipeline pipeline)
    {
        Device device = resources.device;
        const Result<Texture> target =
            device.createTexture({ .format = Format::R32Float, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" });
        REQUIRE(target.has_value());
        resources.target = *target;
        const Result<Fence> done = device.createFence(0, "test.done");
        REQUIRE(done.has_value());
        resources.done = *done;

        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.indirect");
        const std::array transition{ TextureBarrier{
            .texture = *target, .dstStage = Stage::ColorAttachment, .dstAccess = Access::ColorAttachmentWrite, .newLayout = Layout::ColorAttachment } };
        list.barrier({}, {}, transition);
        const std::array colors{ ColorAttachment{ .texture = *target, .load = LoadOp::Clear } };
        list.beginRenderPass({ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
        list.setPipeline(pipeline);
        list.setViewport({ .width = kEdge, .height = kEdge });
        list.setScissor({ 0, 0, kEdge, kEdge });
        return list;
    }

    void run(IndirectTestResources& resources, CommandList list)
    {
        list.end();
        const std::array signals{ FenceValue{ resources.done, 1 } };
        resources.device.queue(QueueType::Graphics).submit(std::span(&list, 1), {}, signals);
        resources.device.endFrame();
        REQUIRE(resources.device.wait(signals[0], UINT64_MAX));
    }

    struct ExpectedPixel
    {
        uint32_t cell;
        float red;
    };

    void checkPixels(IndirectTestResources& resources, CommandList list, Buffer readback, std::initializer_list<ExpectedPixel> pixels)
    {
        list.endRenderPass();
        const std::array transition{ TextureBarrier{ .texture = resources.target,
                                                     .srcStage = Stage::ColorAttachment,
                                                     .srcAccess = Access::ColorAttachmentWrite,
                                                     .dstStage = Stage::Copy,
                                                     .dstAccess = Access::CopyRead,
                                                     .oldLayout = Layout::ColorAttachment,
                                                     .newLayout = Layout::CopySrc } };
        list.barrier({}, {}, transition);
        list.copyTextureToBuffer(resources.target, { .extent = { kEdge, kEdge, 1 } }, readback, { .rowPitch = kRowBytes });
        run(resources, list);
        const std::byte* bytes = resources.device.cpuPointer(readback);
        REQUIRE(bytes != nullptr);
        std::array<float, kTexels> actual;
        std::memcpy(actual.data(), bytes, actual.size() * sizeof(float));
        for (const ExpectedPixel& pixel : pixels)
        {
            CAPTURE(pixel.cell);
            CHECK(actual[pixel.cell] == pixel.red);
        }
        CHECK(std::ranges::count_if(actual, [](float value) { return value != 0.0f; }) == static_cast<std::ptrdiff_t>(pixels.size()));
    }

    uint64_t recordCalls(CommandList list)
    {
        return core::coreOf(list).counts.nativeRecordCalls;
    }

    void checkRecordPush(const Push& push, uint32_t offset, VkDeviceAddress address, uint32_t stride)
    {
        REQUIRE(push.offset == offset);
        REQUIRE(push.size == 20u - offset);
        CHECK(push.at<VkDeviceAddress>(8) == address);
        CHECK(push.at<uint32_t>(16) == stride);
    }
} // namespace

TEST_CASE("a lone Vulkan indirect draw pushes the root and record and uses the command at byte 4", "[vulkan]")
{
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = drawPipeline(device);
    const Buffer args = input(device, std::array{ DrawIndirectArgs{ .drawId = 5, .vertexCount = 3, .instanceCount = 1 } });
    const Addr at = device.address(args);
    PushProbe pushes(device);
    DrawProbe draws(device);
    CommandList list = beginPass(resources, pipeline);
    const std::array rootData{ 1u, 2u, 3u, 4u };
    const Addr root = list.uploadFrameData(std::as_bytes(std::span(rootData)), 256);
    list.setRoot(root);
    const uint64_t before = recordCalls(list);
    list.drawIndirect(at, 1);
    const uint64_t afterFirst = recordCalls(list);
    list.drawIndirect(at, 1);
    const uint64_t afterSecond = recordCalls(list);
    const VkCommandBuffer commands = CommandListImpl::of(list).native.commands;
    list.endRenderPass();
    run(resources, list);

    CHECK(afterFirst - before == 2u);
    CHECK(afterSecond - afterFirst == 1u);
    REQUIRE(pushes.count == 1u);
    checkRecordPush(pushes.calls[0], 0, vulkan::decodeAddress(at), 20);
    CHECK(pushes.calls[0].at<VkDeviceAddress>(0) == vulkan::decodeAddress(root));
    CHECK(pushes.commandBuffers[0] == commands);
    REQUIRE(draws.count == 2u);
    CHECK(draws.commandBuffers[0] == commands);
    CHECK(draws.commandBuffers[1] == commands);
    for (const auto& draw : std::span(draws.calls).first(draws.count))
    {
        CHECK(draw.addressRange.address == vulkan::decodeAddress(at) + 4);
        CHECK(draw.addressRange.size == sizeof(VkDrawIndirectCommand));
        CHECK(draw.addressRange.stride == sizeof(VkDrawIndirectCommand));
        CHECK(draw.addressFlags == kRangeFlags);
        CHECK(draw.drawCount == 1u);
    }
}

TEST_CASE("a direct Vulkan draw after an indirect draw pushes the zero record and reads drawId 0", "[vulkan]")
{
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = drawPipeline(device);
    const Buffer readback = readbackBuffer(device);
    const Buffer args = input(device, std::array{ DrawIndirectArgs{ .drawId = 42, .vertexCount = 3, .instanceCount = 1 } });
    PushProbe pushes(device);
    CommandList list = beginPass(resources, pipeline);
    list.drawIndirect(device.address(args), 1);
    list.draw(3);
    checkPixels(resources, list, readback, { { 0, 1 }, { 42, 43 } });

    REQUIRE(pushes.count == 2u);
    checkRecordPush(pushes.calls[0], 0, vulkan::decodeAddress(device.address(args)), 20);
    checkRecordPush(pushes.calls[1], 8, DeviceImpl::of(device).zeroRecord.address, 0);
}

TEST_CASE("a Vulkan counted draw with a GPU count of 0 draws nothing and the next direct draw reads drawId 0", "[vulkan]")
{
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = drawPipeline(device);
    const Buffer readback = readbackBuffer(device);
    const Buffer args = input(device, std::array{ DrawIndirectArgs{ .drawId = 42, .vertexCount = 3, .instanceCount = 1 } });
    const Buffer counted = input(device, std::array{ 0u });
    PushProbe pushes(device);
    CountedDrawProbe draws(device);
    CommandList list = beginPass(resources, pipeline);
    list.drawIndirect(device.address(args), 1, device.address(counted));
    list.draw(3);
    checkPixels(resources, list, readback, { { 0, 1 } });

    REQUIRE(pushes.count == 2u);
    checkRecordPush(pushes.calls[1], 8, DeviceImpl::of(device).zeroRecord.address, 0);
    REQUIRE(draws.count == 1u);
    const VkDrawIndirectCount2InfoKHR& draw = draws.calls[0];
    CHECK(draw.addressRange.address == vulkan::decodeAddress(device.address(args)) + 4);
    CHECK(draw.addressRange.size == sizeof(VkDrawIndirectCommand));
    CHECK(draw.addressRange.stride == sizeof(VkDrawIndirectCommand));
    CHECK(draw.addressFlags == kRangeFlags);
    CHECK(draw.countAddressRange.address == vulkan::decodeAddress(device.address(counted)));
    CHECK(draw.countAddressRange.size == 4u);
    CHECK(draw.countAddressFlags == kRangeFlags);
    CHECK(draw.maxDrawCount == 1u);
}

TEST_CASE("a one-record Vulkan counted draw of each kind passes the tight command size as its stride", "[vulkan]")
{
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = drawPipeline(device);
    const Pipeline mesh = meshPipeline(device);
    const Buffer indices = indexBuffer(device);
    const Buffer readback = readbackBuffer(device);
    const Buffer args = input(device, std::array{ DrawIndirectArgs{ .drawId = 11, .vertexCount = 3, .instanceCount = 1 } });
    const Buffer indexedArgs = input(device, std::array{ DrawIndexedIndirectArgs{ .drawId = 19, .indexCount = 3, .instanceCount = 1 } });
    const Buffer meshArgs = input(device, std::array{ DrawMeshTasksIndirectArgs{ .drawId = 27, .x = 1, .y = 1, .z = 1 } });
    const Buffer counted = input(device, std::array{ 1u });
    const Addr count = device.address(counted);
    CountedDrawProbe draws(device);
    CountedIndexedDrawProbe indexed(device);
    CountedMeshDrawProbe meshes(device);
    CommandList list = beginPass(resources, pipeline);
    list.drawIndirect(device.address(args), 1, count);
    list.drawIndexedIndirect(indices, IndexType::UInt32, device.address(indexedArgs), 1, count);
    list.setPipeline(mesh);
    list.drawMeshTasksIndirect(device.address(meshArgs), 1, count);
    checkPixels(resources, list, readback, { { 11, 12 }, { 19, 20 }, { 27, 28 } });

    REQUIRE(draws.count == 1u);
    REQUIRE(indexed.count == 1u);
    REQUIRE(meshes.count == 1u);
    const auto checkDraw = [count](const VkDrawIndirectCount2InfoKHR& draw, Addr record, VkDeviceSize commandSize) {
        CAPTURE(commandSize);
        CHECK(draw.addressRange.address == vulkan::decodeAddress(record) + 4);
        CHECK(draw.addressRange.size == commandSize);
        CHECK(draw.addressRange.stride == commandSize);
        CHECK(draw.maxDrawCount == 1u);
        CHECK(draw.countAddressRange.address == vulkan::decodeAddress(count));
        CHECK(draw.countAddressRange.size == 4u);
    };
    checkDraw(draws.calls[0], device.address(args), sizeof(VkDrawIndirectCommand));
    checkDraw(indexed.calls[0], device.address(indexedArgs), sizeof(VkDrawIndexedIndirectCommand));
    checkDraw(meshes.calls[0], device.address(meshArgs), sizeof(VkDrawMeshTasksIndirectCommandEXT));
}

TEST_CASE("a Vulkan indirect mesh draw uses stride 16 and the next direct mesh draw pushes the zero record", "[vulkan]")
{
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = meshPipeline(device, true);
    const Buffer readback = readbackBuffer(device);
    const std::array records{ DrawMeshTasksIndirectArgs{ .drawId = 7, .x = 1, .y = 1, .z = 1 },
                              DrawMeshTasksIndirectArgs{ .drawId = 8, .x = 0, .y = 1, .z = 1 } };
    const Buffer args = input(device, records);
    PushProbe pushes(device);
    MeshDrawProbe draws(device);
    CommandList list = beginPass(resources, pipeline);
    const uint64_t before = recordCalls(list);
    list.drawMeshTasks(0, 1, 1);
    list.drawMeshTasks(1, 0, 1);
    list.drawMeshTasks(1, 1, 0);
    const uint64_t afterZeros = recordCalls(list);
    list.drawMeshTasks(1, 1, 1);
    list.drawMeshTasksIndirect(device.address(args), 2);
    // A shift of 16 rows gives this draw its own pixel and preserves the mesh oracle's red value modulo 4096.
    constexpr uint32_t kDirectRow = 16;
    list.setViewport({ .y = kDirectRow, .width = kEdge, .height = kEdge });
    list.drawMeshTasks(1, 1, 1);
    list.setViewport({ .width = kEdge, .height = kEdge });
    const uint64_t beforeRepeat = recordCalls(list);
    list.drawMeshTasks(1, 1, 1);
    const uint64_t afterRepeat = recordCalls(list);
    checkPixels(resources, list, readback, { { 0, 1 }, { 7, 8 }, { kDirectRow * kEdge, 1 } });

    CHECK(afterZeros == before);
    CHECK(afterRepeat - beforeRepeat == 1u);
    const VkDeviceAddress zero = DeviceImpl::of(device).zeroRecord.address;
    const VkDeviceAddress address = vulkan::decodeAddress(device.address(args));
    REQUIRE(pushes.count == 3u);
    checkRecordPush(pushes.calls[0], 0, zero, 0);
    checkRecordPush(pushes.calls[1], 8, address, 16);
    checkRecordPush(pushes.calls[2], 8, zero, 0);
    REQUIRE(draws.count == 1u);
    CHECK(draws.calls[0].addressRange.address == address + 4);
    CHECK(draws.calls[0].addressRange.size == 28u);
    CHECK(draws.calls[0].addressRange.stride == 16u);
    CHECK(draws.calls[0].addressFlags == kRangeFlags);
    CHECK(draws.calls[0].drawCount == 2u);
}

TEST_CASE("Vulkan drawIndexedIndirect shares the index cache with drawIndexed", "[vulkan]")
{
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = drawPipeline(device);
    const Buffer indices = indexBuffer(device);
    const Buffer other = indexBuffer(device);
    const Buffer args = input(device, std::array{ DrawIndexedIndirectArgs{ .indexCount = 3, .instanceCount = 1 } });
    const Addr at = device.address(args);
    IndexBindProbe binds(device);
    CommandList list = beginPass(resources, pipeline);
    list.drawIndexedIndirect(indices, IndexType::UInt16, at, 1);
    list.drawIndexedIndirect(indices, IndexType::UInt16, at, 1);
    list.drawIndexed(indices, IndexType::UInt16, 3);
    list.drawIndexedIndirect(indices, IndexType::UInt32, at, 1);
    list.drawIndexedIndirect(other, IndexType::UInt32, at, 1);
    list.drawIndexedIndirect(other, IndexType::UInt32, at, 1);
    list.drawIndexed(indices, IndexType::UInt32, 3);
    CHECK(binds.count == 4u);
    list.drawIndexedIndirect(indices, IndexType::UInt32, at, 1);
    list.endRenderPass();
    run(resources, list);

    REQUIRE(binds.count == 4u);
    CHECK(binds.calls[0].addressRange.address == vulkan::decodeAddress(device.address(indices)));
    CHECK(binds.calls[0].indexType == VK_INDEX_TYPE_UINT16);
    CHECK(binds.calls[1].addressRange.address == vulkan::decodeAddress(device.address(indices)));
    CHECK(binds.calls[1].indexType == VK_INDEX_TYPE_UINT32);
    CHECK(binds.calls[2].addressRange.address == vulkan::decodeAddress(device.address(other)));
    CHECK(binds.calls[2].indexType == VK_INDEX_TYPE_UINT32);
    CHECK(binds.calls[3].addressRange.address == vulkan::decodeAddress(device.address(indices)));
    CHECK(binds.calls[3].indexType == VK_INDEX_TYPE_UINT32);
    for (const auto& bind : std::span(binds.calls).first(binds.count))
    {
        CHECK(bind.addressRange.size == 12u);
        CHECK(bind.addressFlags == kRangeFlags);
    }
}

TEST_CASE("Vulkan maxCount 0 records nothing", "[vulkan]")
{
#ifndef NDEBUG
    SKIP("Debug builds reject maxCount 0 through VU-rojo-indirect-0003, VU-rojo-indirect-0009 and VU-rojo-indirect-0015");
#else
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = drawPipeline(device);
    const Pipeline mesh = meshPipeline(device);
    const Buffer indices = indexBuffer(device);
    const Buffer args = input(device, std::array{ DrawIndexedIndirectArgs{ .indexCount = 3, .instanceCount = 1 } });
    const Addr at = device.address(args);
    PushProbe pushes(device);
    IndexBindProbe binds(device);
    DrawProbe draws(device);
    IndexedDrawProbe indexed(device);
    MeshDrawProbe meshes(device);
    CommandList list = beginPass(resources, pipeline);
    (void)list.pushRoot(std::array{ 1u, 2u, 3u, 4u });
    const uint64_t beforeDraws = recordCalls(list);
    list.drawIndirect(at, 0);
    list.drawIndexedIndirect(indices, IndexType::UInt32, at, 0);
    const uint64_t afterDraws = recordCalls(list);
    list.setPipeline(mesh);
    const uint64_t beforeMesh = recordCalls(list);
    list.drawMeshTasksIndirect(at, 0);
    const uint64_t afterMesh = recordCalls(list);
    list.endRenderPass();
    run(resources, list);

    CHECK(afterDraws == beforeDraws);
    CHECK(afterMesh == beforeMesh);
    CHECK(pushes.count == 0u);
    CHECK(binds.count == 0u);
    CHECK(draws.count == 0u);
    CHECK(indexed.count == 0u);
    CHECK(meshes.count == 0u);
#endif
}

TEST_CASE("Vulkan counted draws skip a count of 0 and clamp a count above maxCount", "[vulkan]")
{
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = drawPipeline(device);
    const Pipeline mesh = meshPipeline(device);
    const Buffer indices = indexBuffer(device);
    const Buffer readback = readbackBuffer(device);
    const Buffer counts = input(device, std::array{ 0u, 3u });
    const Addr zero = device.address(counts);
    const Addr above = device.address(counts, sizeof(uint32_t));

    // The first two records have a zero count, and the next three have a count clamped to two.
    std::array<DrawIndirectArgs, 5> draws;
    std::array<DrawIndexedIndirectArgs, 5> indexed;
    std::array<DrawMeshTasksIndirectArgs, 5> meshes;
    for (uint32_t i = 0; i < draws.size(); ++i)
    {
        draws[i] = { .drawId = 10 + i, .vertexCount = 3, .instanceCount = 1 };
        indexed[i] = { .drawId = 20 + i, .indexCount = 3, .instanceCount = 1 };
        meshes[i] = { .drawId = 30 + i, .x = 1, .y = 1, .z = 1 };
    }
    const Buffer args = input(device, draws);
    const Buffer indexedArgs = input(device, indexed);
    const Buffer meshArgs = input(device, meshes);
    CommandList list = beginPass(resources, pipeline);
    list.drawIndirect(device.address(args), 2, zero);
    list.drawIndirect(device.address(args, 2 * sizeof(DrawIndirectArgs)), 2, above);
    list.drawIndexedIndirect(indices, IndexType::UInt32, device.address(indexedArgs), 2, zero);
    list.drawIndexedIndirect(indices, IndexType::UInt32, device.address(indexedArgs, 2 * sizeof(DrawIndexedIndirectArgs)), 2, above);
    list.setPipeline(mesh);
    list.drawMeshTasksIndirect(device.address(meshArgs), 2, zero);
    list.drawMeshTasksIndirect(device.address(meshArgs, 2 * sizeof(DrawMeshTasksIndirectArgs)), 2, above);
    checkPixels(resources, list, readback, { { 12, 13 }, { 13, 14 }, { 22, 23 }, { 23, 24 }, { 32, 33 }, { 33, 34 } });
}

TEST_CASE("two Vulkan records of each indirect draw kind return both drawIds", "[vulkan]")
{
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = drawPipeline(device);
    const Pipeline mesh = meshPipeline(device);
    const Buffer indices = indexBuffer(device);
    const Buffer readback = readbackBuffer(device);
    const Buffer args = input(
        device,
        std::array{ DrawIndirectArgs{ .drawId = 17, .vertexCount = 3, .instanceCount = 1 },
                    DrawIndirectArgs{ .drawId = 43, .vertexCount = 3, .instanceCount = 1 } }
    );
    const Buffer indexedArgs = input(
        device,
        std::array{ DrawIndexedIndirectArgs{ .drawId = 23, .indexCount = 3, .instanceCount = 1 },
                    DrawIndexedIndirectArgs{ .drawId = 51, .indexCount = 3, .instanceCount = 1 } }
    );
    const Buffer meshArgs = input(
        device,
        std::array{ DrawMeshTasksIndirectArgs{ .drawId = 29, .x = 1, .y = 1, .z = 1 }, DrawMeshTasksIndirectArgs{ .drawId = 61, .x = 1, .y = 1, .z = 1 } }
    );
    CommandList list = beginPass(resources, pipeline);
    list.drawIndirect(device.address(args), 2);
    list.drawIndexedIndirect(indices, IndexType::UInt32, device.address(indexedArgs), 2);
    list.setPipeline(mesh);
    list.drawMeshTasksIndirect(device.address(meshArgs), 2);
    checkPixels(resources, list, readback, { { 17, 18 }, { 43, 44 }, { 23, 24 }, { 51, 52 }, { 29, 30 }, { 61, 62 } });
}

TEST_CASE("Vulkan indirect draws update the pushed stride when the record address stays the same", "[vulkan]")
{
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = drawPipeline(device);
    const Buffer indices = indexBuffer(device);
    const Buffer readback = readbackBuffer(device);
    // The second non-indexed record starts at byte 20 with drawId 43 and draws three instances of a triangle.
    // The second indexed record starts at byte 24 with drawId 3 and draws one instance.
    const std::array records{ DrawIndexedIndirectArgs{ .drawId = 17, .indexCount = 3, .instanceCount = 1, .firstInstance = 43 },
                              DrawIndexedIndirectArgs{ .drawId = 3, .indexCount = 3, .instanceCount = 1 } };
    const Buffer args = input(device, records);
    const Addr at = device.address(args);
    PushProbe pushes(device);
    CommandList list = beginPass(resources, pipeline);
    list.drawIndirect(at, 2);
    // The indexed draw writes to the next row so it must produce its own pixel even for the shared first drawId.
    list.setViewport({ .y = 1, .width = kEdge, .height = kEdge });
    list.drawIndexedIndirect(indices, IndexType::UInt32, at, 2);
    constexpr uint32_t kInstanceCells = 64 * kEdge;
    checkPixels(
        resources,
        list,
        readback,
        { { 17, 18 }, { 43, 44 }, { kInstanceCells + 43, 44 }, { 2 * kInstanceCells + 43, 44 }, { kEdge + 17, 18 }, { kEdge + 3, 4 } }
    );

    REQUIRE(pushes.count == 2u);
    checkRecordPush(pushes.calls[0], 0, vulkan::decodeAddress(at), 20);
    REQUIRE(pushes.calls[1].offset == 16u);
    REQUIRE(pushes.calls[1].size == sizeof(uint32_t));
    CHECK(pushes.calls[1].at<uint32_t>(16) == 24u);
}
