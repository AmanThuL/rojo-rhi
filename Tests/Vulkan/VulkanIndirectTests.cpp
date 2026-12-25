//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanIndirectTests.cpp
/// @brief Observes Vulkan draw commands, their push data and the draw identifiers that reach shaders.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Recording.h"
#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "VulkanDevice.h"
#include "VulkanRecording.h"
#include "VulkanResources.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kEdge = 256;
    constexpr uint32_t kRowBytes = kEdge * sizeof(float);
    constexpr uint32_t kTexels = kEdge * kEdge;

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

    // Vulkan only borrows the push bytes for the duration of the push command: vkCmdPushDataEXT, or on a sets build
    // vkCmdPushConstants.
    struct Push
    {
        Push() = default;

#if defined(ROJORHI_VULKAN_SETS)
        Push(VkPipelineLayout, VkShaderStageFlags stages, uint32_t offset, uint32_t size, const void* values) : offset(offset), size(size), stages(stages)
        {
            std::memcpy(bytes.data(), values, std::min<size_t>(size, bytes.size()));
        }
#else
        explicit Push(const VkPushDataInfoEXT& info) : offset(info.offset), size(info.data.size)
        {
            std::memcpy(bytes.data(), info.data.address, std::min<size_t>(size, bytes.size()));
        }
#endif

        template<typename T> T at(uint32_t byteOffset) const
        {
            T value;
            std::memcpy(&value, bytes.data() + byteOffset - offset, sizeof(value));
            return value;
        }

        uint32_t offset = 0;
        size_t size = 0;
#if defined(ROJORHI_VULKAN_SETS)
        VkShaderStageFlags stages = 0;
#endif
        std::array<std::byte, 20> bytes = {};
    };

    // Each probe replaces one device entry while it lives and forwards every call to the original entry. An observation
    // is a copy of the structure the command takes, or else its arguments after the command buffer, in their order.
    template<auto Entry, typename Observation, typename Function = std::remove_cvref_t<decltype(std::declval<vulkan::DeviceTable&>().*Entry)>>
    class CommandProbe;

    template<auto Entry, typename Observation, typename... Args> class CommandProbe<Entry, Observation, void(VKAPI_PTR*)(VkCommandBuffer, Args...)>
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
        using Function = void(VKAPI_PTR*)(VkCommandBuffer, Args...);

        static VKAPI_ATTR void VKAPI_CALL observe(VkCommandBuffer commands, Args... args) noexcept
        {
            CommandProbe& probe = *s_probe;
            if (probe.count < probe.calls.size())
            {
                if constexpr (requires { Observation(*args...); })
                {
                    probe.calls[probe.count] = Observation(*args...);
                }
                else
                {
                    probe.calls[probe.count] = Observation{ args... };
                }
                probe.commandBuffers[probe.count] = commands;
            }
            ++probe.count;
            probe.m_native(commands, args...);
        }

        static inline thread_local CommandProbe* s_probe = nullptr;
        Function& m_entry;
        Function m_native;
    };

#if defined(ROJORHI_VULKAN_SETS)
    using PushProbe = CommandProbe<&vulkan::DeviceTable::vkCmdPushConstants, Push>;

    // A sets build records the classic commands, which take a buffer and an offset in place of an address range.
    struct DrawCall
    {
        VkBuffer buffer;
        VkDeviceSize offset;
        uint32_t drawCount;
        uint32_t stride;
    };

    struct CountedDrawCall
    {
        VkBuffer buffer;
        VkDeviceSize offset;
        VkBuffer countBuffer;
        VkDeviceSize countOffset;
        uint32_t maxDrawCount;
        uint32_t stride;
    };

    struct IndexBindCall
    {
        VkBuffer buffer;
        VkDeviceSize offset;
        VkIndexType indexType;
    };

    using DrawProbe = CommandProbe<&vulkan::DeviceTable::vkCmdDrawIndirect, DrawCall>;
    using CountedDrawProbe = CommandProbe<&vulkan::DeviceTable::vkCmdDrawIndirectCount, CountedDrawCall>;
    using CountedIndexedDrawProbe = CommandProbe<&vulkan::DeviceTable::vkCmdDrawIndexedIndirectCount, CountedDrawCall>;
    using IndexedDrawProbe = CommandProbe<&vulkan::DeviceTable::vkCmdDrawIndexedIndirect, DrawCall>;
    using IndexBindProbe = CommandProbe<&vulkan::DeviceTable::vkCmdBindIndexBuffer, IndexBindCall>;

    // The stride of a one-record draw: a sets build passes the record's.
    template<typename Record, typename Command> constexpr uint32_t kOneRecordStride = sizeof(Record);

    // `buffer` and `offset` name byte `byteOffset` of `expected`'s own range of its block's buffer.
    void checkRange(Device device, VkBuffer buffer, VkDeviceSize offset, Buffer expected, VkDeviceSize byteOffset)
    {
        const vulkan::NativeBuffer& range = *vulkan::bufferPayload(DeviceImpl::of(device).core, expected);
        CHECK(buffer == range.buffer);
        CHECK(offset == range.offset + byteOffset);
    }

    // The first command follows the drawId at the start of `args`. The command takes no range, so no size is checked.
    void checkDraw(Device device, const DrawCall& draw, Buffer args, VkDeviceSize, uint32_t stride, uint32_t drawCount)
    {
        checkRange(device, draw.buffer, draw.offset, args, 4);
        CHECK(draw.stride == stride);
        CHECK(draw.drawCount == drawCount);
    }

    void checkCountedDraw(Device device, const CountedDrawCall& draw, Buffer args, VkDeviceSize, uint32_t stride, uint32_t maxDrawCount, Buffer count)
    {
        checkRange(device, draw.buffer, draw.offset, args, 4);
        CHECK(draw.stride == stride);
        CHECK(draw.maxDrawCount == maxDrawCount);
        checkRange(device, draw.countBuffer, draw.countOffset, count, 0);
    }

    // The bind takes no size.
    void checkIndexBind(Device device, const IndexBindCall& bind, Buffer indices, VkIndexType type)
    {
        checkRange(device, bind.buffer, bind.offset, indices, 0);
        CHECK(bind.indexType == type);
    }
#else
    using PushProbe = CommandProbe<&vulkan::DeviceTable::vkCmdPushDataEXT, Push>;

    constexpr VkAddressCommandFlagsKHR kRangeFlags = VK_ADDRESS_COMMAND_FULLY_BOUND_BIT_KHR | VK_ADDRESS_COMMAND_STORAGE_BUFFER_USAGE_BIT_KHR;

    using DrawCall = VkDrawIndirect2InfoKHR;
    using CountedDrawCall = VkDrawIndirectCount2InfoKHR;
    using IndexBindCall = VkBindIndexBuffer3InfoKHR;

    using DrawProbe = CommandProbe<&vulkan::DeviceTable::vkCmdDrawIndirect2KHR, DrawCall>;
    using CountedDrawProbe = CommandProbe<&vulkan::DeviceTable::vkCmdDrawIndirectCount2KHR, CountedDrawCall>;
    using CountedIndexedDrawProbe = CommandProbe<&vulkan::DeviceTable::vkCmdDrawIndexedIndirectCount2KHR, CountedDrawCall>;
    using CountedMeshDrawProbe = CommandProbe<&vulkan::DeviceTable::vkCmdDrawMeshTasksIndirectCount2EXT, CountedDrawCall>;
    using IndexedDrawProbe = CommandProbe<&vulkan::DeviceTable::vkCmdDrawIndexedIndirect2KHR, DrawCall>;
    using MeshDrawProbe = CommandProbe<&vulkan::DeviceTable::vkCmdDrawMeshTasksIndirect2EXT, DrawCall>;
    using IndexBindProbe = CommandProbe<&vulkan::DeviceTable::vkCmdBindIndexBuffer3KHR, IndexBindCall>;

    // The stride of a one-record draw: the range holds the command alone, so its size is the stride.
    template<typename Record, typename Command> constexpr uint32_t kOneRecordStride = sizeof(Command);

    // The first command follows the drawId at the start of `args`.
    void checkDraw(Device device, const DrawCall& draw, Buffer args, VkDeviceSize rangeSize, uint32_t stride, uint32_t drawCount)
    {
        CHECK(draw.addressRange.address == vulkan::decodeAddress(device.address(args)) + 4);
        CHECK(draw.addressRange.size == rangeSize);
        CHECK(draw.addressRange.stride == stride);
        CHECK(draw.addressFlags == kRangeFlags);
        CHECK(draw.drawCount == drawCount);
    }

    void checkCountedDraw(Device device, const CountedDrawCall& draw, Buffer args, VkDeviceSize rangeSize, uint32_t stride, uint32_t maxDrawCount, Buffer count)
    {
        CHECK(draw.addressRange.address == vulkan::decodeAddress(device.address(args)) + 4);
        CHECK(draw.addressRange.size == rangeSize);
        CHECK(draw.addressRange.stride == stride);
        CHECK(draw.addressFlags == kRangeFlags);
        CHECK(draw.maxDrawCount == maxDrawCount);
        CHECK(draw.countAddressRange.address == vulkan::decodeAddress(device.address(count)));
        CHECK(draw.countAddressRange.size == 4u);
        CHECK(draw.countAddressFlags == kRangeFlags);
    }

    void checkIndexBind(Device device, const IndexBindCall& bind, Buffer indices, VkIndexType type)
    {
        CHECK(bind.addressRange.address == vulkan::decodeAddress(device.address(indices)));
        CHECK(bind.addressRange.size == 12u);
        CHECK(bind.addressFlags == kRangeFlags);
        CHECK(bind.indexType == type);
    }
#endif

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

#if !defined(ROJORHI_VULKAN_SETS)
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
#endif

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

    void checkPixels(IndirectTestResources& resources, CommandList list, Buffer readback, const std::vector<ExpectedPixel>& pixels)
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

    // `wanted` records from one call, or as many as the device takes.
    uint32_t drawsPerCall(Device device, uint32_t wanted)
    {
        return std::min(wanted, device.capabilities().limits.maxDrawIndirectCount);
    }

    uint64_t recordCalls(CommandList list)
    {
        return core::coreOf(list).counts.nativeRecordCalls;
    }

    void checkRecordPush(const Push& push, uint32_t offset, VkDeviceAddress address, uint32_t stride)
    {
#if defined(ROJORHI_VULKAN_SETS)
        CHECK(push.stages == vulkan::kShaderStages);
#endif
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
        checkDraw(device, draw, args, sizeof(VkDrawIndirectCommand), kOneRecordStride<DrawIndirectArgs, VkDrawIndirectCommand>, 1);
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
    test::requireIndirectDrawCount();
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
    checkCountedDraw(device, draws.calls[0], args, sizeof(VkDrawIndirectCommand), kOneRecordStride<DrawIndirectArgs, VkDrawIndirectCommand>, 1, counted);
}

TEST_CASE("a one-record Vulkan counted draw of each kind passes the tight command size as its stride", "[vulkan]")
{
    test::requireIndirectDrawCount();
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = drawPipeline(device);
#if !defined(ROJORHI_VULKAN_SETS)
    const Pipeline mesh = meshPipeline(device);
#endif
    const Buffer indices = indexBuffer(device);
    const Buffer readback = readbackBuffer(device);
    const Buffer args = input(device, std::array{ DrawIndirectArgs{ .drawId = 11, .vertexCount = 3, .instanceCount = 1 } });
    const Buffer indexedArgs = input(device, std::array{ DrawIndexedIndirectArgs{ .drawId = 19, .indexCount = 3, .instanceCount = 1 } });
#if !defined(ROJORHI_VULKAN_SETS)
    const Buffer meshArgs = input(device, std::array{ DrawMeshTasksIndirectArgs{ .drawId = 27, .x = 1, .y = 1, .z = 1 } });
#endif
    const Buffer counted = input(device, std::array{ 1u });
    const Addr count = device.address(counted);
    CountedDrawProbe draws(device);
    CountedIndexedDrawProbe indexed(device);
#if !defined(ROJORHI_VULKAN_SETS)
    CountedMeshDrawProbe meshes(device);
#endif
    CommandList list = beginPass(resources, pipeline);
    list.drawIndirect(device.address(args), 1, count);
    list.drawIndexedIndirect(indices, IndexType::UInt32, device.address(indexedArgs), 1, count);
#if defined(ROJORHI_VULKAN_SETS)
    checkPixels(resources, list, readback, { { 11, 12 }, { 19, 20 } });
#else
    list.setPipeline(mesh);
    list.drawMeshTasksIndirect(device.address(meshArgs), 1, count);
    checkPixels(resources, list, readback, { { 11, 12 }, { 19, 20 }, { 27, 28 } });
    REQUIRE(meshes.count == 1u);
#endif

    REQUIRE(draws.count == 1u);
    REQUIRE(indexed.count == 1u);
    const auto check = [&](const CountedDrawCall& draw, Buffer record, VkDeviceSize commandSize, uint32_t stride) {
        CAPTURE(commandSize);
        checkCountedDraw(device, draw, record, commandSize, stride, 1, counted);
    };
    check(draws.calls[0], args, sizeof(VkDrawIndirectCommand), kOneRecordStride<DrawIndirectArgs, VkDrawIndirectCommand>);
    check(indexed.calls[0], indexedArgs, sizeof(VkDrawIndexedIndirectCommand), kOneRecordStride<DrawIndexedIndirectArgs, VkDrawIndexedIndirectCommand>);
#if !defined(ROJORHI_VULKAN_SETS)
    check(meshes.calls[0], meshArgs, sizeof(VkDrawMeshTasksIndirectCommandEXT), kOneRecordStride<DrawMeshTasksIndirectArgs, VkDrawMeshTasksIndirectCommandEXT>);
#endif
}

#if !defined(ROJORHI_VULKAN_SETS)
TEST_CASE("a Vulkan indirect mesh draw uses stride 16 and the next direct mesh draw pushes the zero record", "[vulkan]")
{
    IndirectTestResources resources;
    Device device = resources.device;
    if (drawsPerCall(device, 2) < 2)
    {
        SKIP("maxDrawIndirectCount is 1, so no call has a stride between records");
    }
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
    checkDraw(device, draws.calls[0], args, 28, 16, 2);
}
#endif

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
    checkIndexBind(device, binds.calls[0], indices, VK_INDEX_TYPE_UINT16);
    checkIndexBind(device, binds.calls[1], indices, VK_INDEX_TYPE_UINT32);
    checkIndexBind(device, binds.calls[2], other, VK_INDEX_TYPE_UINT32);
    checkIndexBind(device, binds.calls[3], indices, VK_INDEX_TYPE_UINT32);
}

TEST_CASE("Vulkan maxCount 0 records nothing", "[vulkan]")
{
#ifndef NDEBUG
    SKIP("Debug builds reject maxCount 0 through VU-rojo-indirect-0003, VU-rojo-indirect-0009 and VU-rojo-indirect-0015");
#else
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = drawPipeline(device);
#if !defined(ROJORHI_VULKAN_SETS)
    const Pipeline mesh = meshPipeline(device);
#endif
    const Buffer indices = indexBuffer(device);
    const Buffer args = input(device, std::array{ DrawIndexedIndirectArgs{ .indexCount = 3, .instanceCount = 1 } });
    const Addr at = device.address(args);
    PushProbe pushes(device);
    IndexBindProbe binds(device);
    DrawProbe draws(device);
    IndexedDrawProbe indexed(device);
#if !defined(ROJORHI_VULKAN_SETS)
    MeshDrawProbe meshes(device);
#endif
    CommandList list = beginPass(resources, pipeline);
    (void)list.pushRoot(std::array{ 1u, 2u, 3u, 4u });
    const uint64_t beforeDraws = recordCalls(list);
    list.drawIndirect(at, 0);
    list.drawIndexedIndirect(indices, IndexType::UInt32, at, 0);
    const uint64_t afterDraws = recordCalls(list);
#if !defined(ROJORHI_VULKAN_SETS)
    list.setPipeline(mesh);
    const uint64_t beforeMesh = recordCalls(list);
    list.drawMeshTasksIndirect(at, 0);
    CHECK(recordCalls(list) == beforeMesh);
#endif
    list.endRenderPass();
    run(resources, list);

    CHECK(afterDraws == beforeDraws);
    CHECK(pushes.count == 0u);
    CHECK(binds.count == 0u);
    CHECK(draws.count == 0u);
    CHECK(indexed.count == 0u);
#if !defined(ROJORHI_VULKAN_SETS)
    CHECK(meshes.count == 0u);
#endif
#endif
}

TEST_CASE("Vulkan counted draws skip a count of 0 and clamp a count above maxCount", "[vulkan]")
{
    test::requireIndirectDrawCount();
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = drawPipeline(device);
#if !defined(ROJORHI_VULKAN_SETS)
    const Pipeline mesh = meshPipeline(device);
#endif
    const Buffer indices = indexBuffer(device);
    const Buffer readback = readbackBuffer(device);
    const Buffer counts = input(device, std::array{ 0u, 3u });
    const Addr zero = device.address(counts);
    const Addr above = device.address(counts, sizeof(uint32_t));

    // A call of count 0 names the records from 0, and one whose count is above its maxCount those from 2.
    const uint32_t perCall = drawsPerCall(device, 2);
    std::array<DrawIndirectArgs, 5> draws;
    std::array<DrawIndexedIndirectArgs, 5> indexed;
#if !defined(ROJORHI_VULKAN_SETS)
    std::array<DrawMeshTasksIndirectArgs, 5> meshes;
#endif
    for (uint32_t i = 0; i < draws.size(); ++i)
    {
        draws[i] = { .drawId = 10 + i, .vertexCount = 3, .instanceCount = 1 };
        indexed[i] = { .drawId = 20 + i, .indexCount = 3, .instanceCount = 1 };
#if !defined(ROJORHI_VULKAN_SETS)
        meshes[i] = { .drawId = 30 + i, .x = 1, .y = 1, .z = 1 };
#endif
    }
    const Buffer args = input(device, draws);
    const Buffer indexedArgs = input(device, indexed);
#if !defined(ROJORHI_VULKAN_SETS)
    const Buffer meshArgs = input(device, meshes);
#endif
    CommandList list = beginPass(resources, pipeline);
    list.drawIndirect(device.address(args), perCall, zero);
    list.drawIndirect(device.address(args, 2 * sizeof(DrawIndirectArgs)), perCall, above);
    list.drawIndexedIndirect(indices, IndexType::UInt32, device.address(indexedArgs), perCall, zero);
    list.drawIndexedIndirect(indices, IndexType::UInt32, device.address(indexedArgs, 2 * sizeof(DrawIndexedIndirectArgs)), perCall, above);
#if !defined(ROJORHI_VULKAN_SETS)
    list.setPipeline(mesh);
    list.drawMeshTasksIndirect(device.address(meshArgs), perCall, zero);
    list.drawMeshTasksIndirect(device.address(meshArgs, 2 * sizeof(DrawMeshTasksIndirectArgs)), perCall, above);
#endif
    std::vector<ExpectedPixel> expected;
    for (uint32_t i = 0; i < perCall; ++i)
    {
        expected.push_back({ 12 + i, static_cast<float>(13 + i) });
        expected.push_back({ 22 + i, static_cast<float>(23 + i) });
#if !defined(ROJORHI_VULKAN_SETS)
        expected.push_back({ 32 + i, static_cast<float>(33 + i) });
#endif
    }
    checkPixels(resources, list, readback, expected);
}

TEST_CASE("a Vulkan counted draw reads its records and its count from frame data", "[vulkan]")
{
    test::requireIndirectDrawCount();
    IndirectTestResources resources;
    Device device = resources.device;
    const Pipeline pipeline = drawPipeline(device);
    const Buffer readback = readbackBuffer(device);
    CommandList list = beginPass(resources, pipeline);
    // An earlier upload, so neither address is the first byte of its arena page.
    const std::array earlier{ 1u, 2u, 3u, 4u };
    (void)list.uploadFrameData(std::as_bytes(std::span(earlier)));
    const std::array records{ DrawIndirectArgs{ .drawId = 5, .vertexCount = 3, .instanceCount = 1 },
                              DrawIndirectArgs{ .drawId = 9, .vertexCount = 3, .instanceCount = 1 } };
    const Addr args = list.uploadFrameData(std::as_bytes(std::span(records)), 16);
    const std::array drawCount{ 2u };
    const Addr count = list.uploadFrameData(std::as_bytes(std::span(drawCount)), 16);
    const uint32_t perCall = drawsPerCall(device, 2);
    list.drawIndirect(args, perCall, count);
    std::vector<ExpectedPixel> expected{ { 5, 6 } };
    if (perCall == 2)
    {
        expected.push_back({ 9, 10 });
    }
    checkPixels(resources, list, readback, expected);
}

TEST_CASE("two Vulkan records of each indirect draw kind return both drawIds", "[vulkan]")
{
    IndirectTestResources resources;
    Device device = resources.device;
    if (drawsPerCall(device, 2) < 2)
    {
        SKIP("maxDrawIndirectCount is 1, so no call has a stride between records");
    }
    const Pipeline pipeline = drawPipeline(device);
#if !defined(ROJORHI_VULKAN_SETS)
    const Pipeline mesh = meshPipeline(device);
#endif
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
#if !defined(ROJORHI_VULKAN_SETS)
    const Buffer meshArgs = input(
        device,
        std::array{ DrawMeshTasksIndirectArgs{ .drawId = 29, .x = 1, .y = 1, .z = 1 }, DrawMeshTasksIndirectArgs{ .drawId = 61, .x = 1, .y = 1, .z = 1 } }
    );
#endif
    CommandList list = beginPass(resources, pipeline);
    list.drawIndirect(device.address(args), 2);
    list.drawIndexedIndirect(indices, IndexType::UInt32, device.address(indexedArgs), 2);
#if defined(ROJORHI_VULKAN_SETS)
    checkPixels(resources, list, readback, { { 17, 18 }, { 43, 44 }, { 23, 24 }, { 51, 52 } });
#else
    list.setPipeline(mesh);
    list.drawMeshTasksIndirect(device.address(meshArgs), 2);
    checkPixels(resources, list, readback, { { 17, 18 }, { 43, 44 }, { 23, 24 }, { 51, 52 }, { 29, 30 }, { 61, 62 } });
#endif
}

TEST_CASE("Vulkan indirect draws update the pushed stride when the record address stays the same", "[vulkan]")
{
    IndirectTestResources resources;
    Device device = resources.device;
    if (drawsPerCall(device, 2) < 2)
    {
        SKIP("maxDrawIndirectCount is 1, so no call has a stride between records");
    }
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
