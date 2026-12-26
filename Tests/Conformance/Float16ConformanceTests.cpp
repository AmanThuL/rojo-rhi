//----------------------------------------------------------------------------------------------------------------------
/// @file Float16ConformanceTests.cpp
/// @brief Checks on a GPU what entries that compute in `half`, and load and store it, give, on values it holds exactly.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    // The threads of `halfMain`.
    constexpr uint32_t kThreads = 8;

    struct alignas(16) Float16Root
    {
        Addr input;
        Addr output;
    };
    static_assert(sizeof(Float16Root) == 16);

    struct HalfVertexRoot
    {
        uint32_t value;
        uint32_t pad0 = 0;
        uint32_t pad1 = 0;
        uint32_t pad2 = 0;
    };

    ShaderLibrary loadLibrary(Device device, std::string_view name)
    {
        const std::vector<std::byte> blob = test::shaderLibraryFile(name);
        return test::requireCreated(device.loadShaderLibrary(blob, name), "shader library");
    }

    std::vector<uint32_t> wordsOf(std::span<const std::byte> bytes)
    {
        std::vector<uint32_t> words(bytes.size() / sizeof(uint32_t));
        std::memcpy(words.data(), bytes.data(), bytes.size());
        return words;
    }
} // namespace

TEST_CASE("a compute entry computes in half through locals, calls and group-shared memory", "[conformance][float16]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireFloat16(kit.device);
    const ShaderLibrary library = loadLibrary(kit.device, "AbiFloat16");
    const Pipeline pipeline =
        test::requireCreated(kit.device.createPipeline(ComputePipelineDesc{ .compute = { library, "halfMain" }, .label = "test.float16" }), "pipeline");
    const std::array<uint32_t, kThreads> input{ 1, 2, 3, 5, 7, 11, 13, 16 };
    const Buffer values = kit.buffer(sizeof(input), Memory::Gpu, BufferUsage::None, std::as_bytes(std::span(input)));
    const Buffer output = kit.buffer(sizeof(input), Memory::Gpu, BufferUsage::ShaderWrite);
    CommandList list = kit.list(QueueType::Graphics, "test.float16");
    list.setPipeline(pipeline);
    list.pushRoot(Float16Root{ .input = kit.device.address(values), .output = kit.device.address(output) });
    list.dispatch(1, 1, 1);
    kit.run(std::array{ list });

    // Each thread adds its neighbour's twice-plus-a-half, doubled, to its own value, and takes a quarter of that.
    std::vector<uint32_t> expected;
    for (uint32_t thread = 0; thread < kThreads; ++thread)
    {
        const float shared = static_cast<float>(input[(thread + 1) % kThreads]) * 2.0f + 0.5f;
        expected.push_back(std::bit_cast<uint32_t>((shared * 2.0f + static_cast<float>(input[thread])) * 0.25f));
    }
    CHECK(wordsOf(kit.readBuffer(output)) == expected);
}

TEST_CASE("an entry loads and stores half through an Addr, each 2 bytes in natural layout", "[conformance][float16]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireFloat16(kit.device);
    const ShaderLibrary library = loadLibrary(kit.device, "AbiFloat16");
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(ComputePipelineDesc{ .compute = { library, "halfMemoryMain" }, .label = "test.halfMemory" }), "pipeline"
    );
    // The binary16 words of two pairs, (1.5, -2) and (0.25, 1024), then of the four (3, -0.5, 100, 0.125).
    const std::array<uint16_t, 8> input{ 0x3E00, 0xC000, 0x3400, 0x6400, 0x4200, 0xB800, 0x5640, 0x3000 };
    const Buffer values = kit.buffer(sizeof(input), Memory::Gpu, BufferUsage::None, std::as_bytes(std::span(input)));
    const Buffer output = kit.buffer(sizeof(input), Memory::Gpu, BufferUsage::ShaderWrite);
    CommandList list = kit.list(QueueType::Graphics, "test.halfMemory");
    list.setPipeline(pipeline);
    list.pushRoot(Float16Root{ .input = kit.device.address(values), .output = kit.device.address(output) });
    list.dispatch(1, 1, 1);
    kit.run(std::array{ list });

    // The second pair doubled, (0.5, 2048); the first swapped, (-2, 1.5); the four reversed and doubled, (0.25, 200, -1, 6).
    const std::array<uint16_t, 8> expected{ 0x3800, 0x6800, 0xC000, 0x3E00, 0x3400, 0x5A40, 0xBC00, 0x4600 };
    const std::vector<std::byte> bytes = kit.readBuffer(output);
    REQUIRE(bytes.size() == sizeof(expected));
    std::array<uint16_t, 8> observed{};
    std::memcpy(observed.data(), bytes.data(), sizeof(observed));
    CHECK(observed == expected);
}

TEST_CASE("16-bit floats kept in a uint need no float16", "[conformance][float16]")
{
    test::requireGpu();
    test::GpuKit kit;
    const ShaderLibrary library = loadLibrary(kit.device, "AbiFloat16");
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(ComputePipelineDesc{ .compute = { library, "storedHalfMain" }, .label = "test.storedHalf" }), "pipeline"
    );
    // 1.5 in the low half and -2 in the high one; the entry swaps them.
    const uint32_t input = 0xC0003E00u;
    const Buffer values = kit.buffer(sizeof(input), Memory::Gpu, BufferUsage::None, std::as_bytes(std::span(&input, 1)));
    const Buffer output = kit.buffer(sizeof(input), Memory::Gpu, BufferUsage::ShaderWrite);
    CommandList list = kit.list(QueueType::Graphics, "test.storedHalf");
    list.setPipeline(pipeline);
    list.pushRoot(Float16Root{ .input = kit.device.address(values), .output = kit.device.address(output) });
    list.dispatch(1, 1, 1);
    kit.run(std::array{ list });
    CHECK(wordsOf(kit.readBuffer(output)) == std::vector<uint32_t>{ 0x3E00C000u });
}

TEST_CASE("a vertex entry computes in half and passes float outputs", "[conformance][float16]")
{
    test::requireGpu();
    constexpr uint32_t kEdge = 4;
    constexpr uint32_t kValue = 3;
    test::GpuKit kit;
    test::requireFloat16(kit.device);
    const ShaderLibrary library = loadLibrary(kit.device, "AbiFloat16Vertex");
    const std::array targets{ ColorTarget{ .format = Format::RGBA32Float } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { library, "halfVertexMain" }, .fragment = { library, "halfFragmentMain" }, .colors = targets, .label = "test.float16Vertex" }
        ),
        "pipeline"
    );
    const Texture target = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::RGBA32Float, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }
        ),
        "target texture"
    );
    CommandList list = kit.list(QueueType::Graphics, "test.float16Vertex");
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
    list.setPipeline(pipeline);
    list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
    list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
    list.pushRoot(HalfVertexRoot{ .value = kValue });
    list.draw(3);
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    // (value, value + 1) halved, then the same pair plus a quarter.
    const std::array<float, 4> texel{ 1.5f, 2.0f, 3.25f, 4.25f };
    std::vector<uint32_t> expected;
    for (uint32_t i = 0; i < kEdge * kEdge; ++i)
    {
        for (const float channel : texel)
        {
            expected.push_back(std::bit_cast<uint32_t>(channel));
        }
    }
    CHECK(wordsOf(kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, Format::RGBA32Float)) == expected);
}
