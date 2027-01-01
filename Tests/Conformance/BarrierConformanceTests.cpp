//----------------------------------------------------------------------------------------------------------------------
/// @file BarrierConformanceTests.cpp
/// @brief Observes the barriers of chapter 09 on a GPU: hazards whose wrong order leaves different bytes, within and across encoders and lists.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <span>
#include <vector>

using namespace rojoRHI;

namespace {
    // Long enough that a later copy left unordered would overtake it.
    constexpr uint64_t kBig = uint64_t{ 32 } << 20;

    constexpr uint64_t kTail = 256;

    GlobalBarrier copyToCopy()
    {
        return GlobalBarrier{
            .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyRead | Access::CopyWrite
        };
    }

    BufferBarrier tailWrittenToRead(Buffer buffer)
    {
        return BufferBarrier{ .buffer = buffer,
                              .offset = kBig - kTail,
                              .size = kTail,
                              .srcStage = Stage::Copy,
                              .srcAccess = Access::CopyWrite,
                              .dstStage = Stage::Copy,
                              .dstAccess = Access::CopyRead };
    }

    std::vector<std::byte> tailOf(std::span<const std::byte> bytes)
    {
        return { bytes.end() - kTail, bytes.end() };
    }

    std::vector<std::byte> readRange(test::GpuKit& kit, Buffer source, uint64_t offset, uint64_t size, QueueType type = QueueType::Graphics)
    {
        const Buffer readback = kit.buffer(size, Memory::Readback);
        CommandList list = kit.list(type, "test.readRange");
        list.copyBuffer(source, offset, readback, 0, size);
        kit.run(std::array{ list });
        return kit.read(readback);
    }

    std::vector<std::byte> writeSlowSource(test::GpuKit& kit, Buffer upload, uint32_t seed)
    {
        const std::vector<std::byte> bytes = test::pattern(kBig, seed);
        std::byte* pointer = kit.device.cpuPointer(upload);
        REQUIRE(pointer != nullptr);
        std::memcpy(pointer, bytes.data(), bytes.size());
        return tailOf(bytes);
    }

    // `mask` is always zero; it keeps the spin loop in the compiled entry.
    struct DelayRoot
    {
        uint32_t view;
        uint32_t spins;
        uint32_t mask = 0;
        uint32_t pad = 0;
        uint32_t width;
        uint32_t height;
        uint32_t pad0 = 0;
        uint32_t pad1 = 0;
        std::array<float, 4> value{};
    };

    // 4,096 groups of 64 threads.
    constexpr uint32_t kDelayEdge = 512;

    // Long enough that the slow fill's last groups still run when a fill recorded after it, left unordered, has stored
    // every texel.
    constexpr uint32_t kSlowSpins = 1u << 20;

    constexpr std::array<std::byte, 4> kFastTexel{ std::byte{ 0 }, std::byte{ 255 }, std::byte{ 0 }, std::byte{ 255 } };

    void delayedFill(CommandList list, Pipeline pipeline, ViewIndex view, uint32_t spins, const std::array<float, 4>& value)
    {
        list.setPipeline(pipeline);
        list.pushRoot(DelayRoot{ .view = static_cast<uint32_t>(view), .spins = spins, .width = kDelayEdge, .height = kDelayEdge, .value = value });
        list.dispatch(kDelayEdge / 8, kDelayEdge / 8, 1);
    }

    uint32_t texelsOtherThan(std::span<const std::byte> bytes, const std::array<std::byte, 4>& expected)
    {
        uint32_t wrong = 0;
        for (size_t texel = 0; texel < bytes.size() / 4; ++texel)
        {
            if (std::memcmp(bytes.data() + texel * 4, expected.data(), 4) != 0)
            {
                if (wrong == 0)
                {
                    UNSCOPED_INFO(
                        "texel " << texel << " holds " << static_cast<int>(bytes[texel * 4]) << " " << static_cast<int>(bytes[texel * 4 + 1]) << " "
                                 << static_cast<int>(bytes[texel * 4 + 2]) << " " << static_cast<int>(bytes[texel * 4 + 3])
                    );
                }
                ++wrong;
            }
        }
        UNSCOPED_INFO(wrong << " texels differ");
        return wrong;
    }

    // The shader sees a runtime mask, so the zero mask preserves the spin loop and leaves every stored word red.
    struct alignas(16) DelayBufferRoot
    {
        Addr target;
        uint32_t spins;
        uint32_t mask = 0;
        uint32_t words;
        uint32_t value;
        uint32_t pad0 = 0;
        uint32_t pad1 = 0;
    };
    static_assert(sizeof(DelayBufferRoot) == 32 && alignof(DelayBufferRoot) == 16 && offsetof(DelayBufferRoot, value) == 20);

    constexpr uint32_t kDelayBufferGroupSize = 64;
    constexpr uint32_t kAliasRed = 0xFF0000FFu;
    constexpr std::array<std::byte, 4> kNominalDrawn{ std::byte{ 64 }, std::byte{ 128 }, std::byte{ 191 }, std::byte{ 255 } };

    void recordAliasProducer(CommandList& list, Pipeline pipeline, Buffer buffer, Addr target, uint32_t words, uint32_t spins)
    {
        const uint32_t groups = (words + kDelayBufferGroupSize - 1) / kDelayBufferGroupSize;
        const std::array writes{ ResourceAccess{ .buffer = buffer, .stage = Stage::ComputeShader, .access = Access::ShaderWrite } };
        const DelayBufferRoot root{ .target = target, .spins = spins, .words = words, .value = kAliasRed };
        list.setPipeline(pipeline);
        list.pushRoot(root);
        list.declareAccess(writes);
        list.dispatch(groups, 1, 1);
    }

    void recordAliasRender(CommandList& list, Texture texture, Pipeline solid, const TextureBarrier& discardBarrier, bool drawLeft)
    {
        const Rect2D area{ 0, 0, kDelayEdge, kDelayEdge };
        const std::array colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .clear = { 0.0f, 1.0f, 0.0f, 1.0f } } };
        list.barrier({}, {}, std::array{ discardBarrier });
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = area, .label = "test.pass" });
        list.setPipeline(solid);
        list.setViewport(Viewport{ .width = static_cast<float>(kDelayEdge), .height = static_cast<float>(kDelayEdge) });
        list.setScissor(Rect2D{ drawLeft ? 0u : kDelayEdge / 2, 0, kDelayEdge / 2, kDelayEdge });
        list.draw(3);
        list.endRenderPass();
        test::transition(list, texture, Layout::ColorAttachment, Layout::CopySrc);
    }

    uint32_t countWrongAliasPixels(std::span<const std::byte> got, bool drawLeft, const std::array<std::byte, 4>& expectedDrawn, int drawnRgbTolerance = 0)
    {
        REQUIRE(got.size() == size_t{ kDelayEdge } * kDelayEdge * 4);
        uint32_t wrong = 0;
        for (uint32_t y = 0; y < kDelayEdge; ++y)
        {
            for (uint32_t x = 0; x < kDelayEdge; ++x)
            {
                const bool drawn = (x < kDelayEdge / 2) == drawLeft;
                const std::array<std::byte, 4>& expected = drawn ? expectedDrawn : kFastTexel;
                for (size_t channel = 0; channel < 4; ++channel)
                {
                    const int tolerance = drawn && channel < 3 ? drawnRgbTolerance : 0;
                    const int have = std::to_integer<int>(got[(size_t{ y } * kDelayEdge + x) * 4 + channel]);
                    const int want = std::to_integer<int>(expected[channel]);
                    if (have < want - tolerance || have > want + tolerance)
                    {
                        if (wrong == 0)
                        {
                            UNSCOPED_INFO(std::format("first difference at ({}, {}) channel {}: {}, expected {}", x, y, channel, have, want));
                        }
                        ++wrong;
                        break;
                    }
                }
            }
        }
        return wrong;
    }
} // namespace

TEST_CASE("a global barrier orders two copies into one buffer within a list", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const std::vector<std::byte> first = test::pattern(kBig, 1);
    const std::vector<std::byte> second = test::pattern(kTail, 2);
    const Buffer slow = kit.buffer(kBig, Memory::Upload, BufferUsage::None, first);
    const Buffer fast = kit.buffer(kTail, Memory::Upload, BufferUsage::None, second);
    const Buffer target = kit.buffer(kBig, Memory::Gpu);
    CommandList list = kit.list(QueueType::Graphics, "test.list");
    list.copyBuffer(slow, 0, target, 0, kBig);
    list.barrier(std::array{ copyToCopy() });
    list.copyBuffer(fast, 0, target, kBig - kTail, kTail);
    kit.run(std::array{ list });
    // The second write lands last: its bytes, not the first copy's, end the buffer.
    const std::vector<std::byte> targetBytes = readRange(kit, target, kBig - kTail, kTail);
    CHECK(targetBytes == second);
    const std::vector<std::byte> targetBytes2 = readRange(kit, target, 0, kTail);
    CHECK(targetBytes2 == std::vector<std::byte>(first.begin(), first.begin() + kTail));
}

TEST_CASE("a buffer barrier orders a copy before a copy that reads its result", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const std::vector<std::byte> source = test::pattern(kBig, 3);
    const Buffer slow = kit.buffer(kBig, Memory::Upload, BufferUsage::None, source);
    const Buffer middle = kit.buffer(kBig, Memory::Gpu, BufferUsage::None, test::pattern(kBig, 4));
    const Buffer readback = kit.buffer(kTail, Memory::Readback);
    CommandList list = kit.list(QueueType::Graphics, "test.list");
    list.copyBuffer(slow, 0, middle, 0, kBig);
    list.barrier({}, std::array{ tailWrittenToRead(middle) });
    list.copyBuffer(middle, kBig - kTail, readback, 0, kTail);
    kit.run(std::array{ list });
    const std::vector<std::byte> readbackBytes = kit.read(readback);
    CHECK(readbackBytes == tailOf(source));
}

TEST_CASE("a texture barrier orders a buffer-to-texture copy before a texture-to-buffer copy", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    // The texture's bytes arrive through a slow copy into a staging buffer, so an unordered read finds the old ones.
    constexpr uint32_t kEdge = 2048;
    constexpr uint32_t kRow = kEdge * 4;
    constexpr uint32_t kRows = 4;
    const std::vector<std::byte> initial = test::pattern(uint64_t{ kRow } * kEdge, 5);
    const std::vector<std::byte> source = test::pattern(uint64_t{ kRow } * kEdge, 6);
    const std::array<TextureData, 1> data{ TextureData{ initial, kRow, 0 } };
    const Texture texture = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::Sampled, .label = "test.texture" }, data
        ),
        "texture"
    );
    const Buffer upload = kit.buffer(source.size(), Memory::Upload, BufferUsage::None, source);
    const Buffer staging = kit.buffer(source.size(), Memory::Gpu);
    const Buffer readback = kit.buffer(uint64_t{ kRow } * kRows, Memory::Readback);
    const BufferTextureLayout layout{ .rowPitch = kRow };
    CommandList list = kit.list(QueueType::Graphics, "test.list");
    list.copyBuffer(upload, 0, staging, 0, source.size());
    // A texture made with initial data starts in ShaderRead; nothing on this queue used it, so the move orders no work on
    // the texture.
    list.barrier(
        {},
        std::array{ BufferBarrier{
            .buffer = staging, .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyRead } },
        std::array{ TextureBarrier{
            .texture = texture, .dstStage = Stage::Copy, .dstAccess = Access::CopyWrite, .oldLayout = Layout::ShaderRead, .newLayout = Layout::CopyDst } }
    );
    list.copyBufferToTexture(staging, layout, texture, TextureRegion{ .extent = { kEdge, kEdge, 1 } });
    const TextureBarrier writtenToRead{ .texture = texture,
                                        .srcStage = Stage::Copy,
                                        .srcAccess = Access::CopyWrite,
                                        .dstStage = Stage::Copy,
                                        .dstAccess = Access::CopyRead,
                                        .oldLayout = Layout::CopyDst,
                                        .newLayout = Layout::CopySrc };
    const TextureRegion lastRows{ .offset = { 0, kEdge - kRows, 0 }, .extent = { kEdge, kRows, 1 } };
    SECTION("within one list")
    {
        // On the Apple GPUs tried, texture blits within one encoder ran in order even without the barrier, so this section
        // does not fail when the barrier is dropped; the next one does.
        list.barrier({}, {}, std::array{ writtenToRead });
        list.copyTextureToBuffer(texture, lastRows, readback, layout);
        kit.run(std::array{ list });
    }
    SECTION("the read in the next list")
    {
        CommandList reader = kit.list(QueueType::Graphics, "test.reader");
        reader.barrier({}, {}, std::array{ writtenToRead });
        reader.copyTextureToBuffer(texture, lastRows, readback, layout);
        kit.run(std::array{ list, reader });
    }
    const std::vector<std::byte> readbackBytes = kit.read(readback);
    CHECK(readbackBytes == std::vector<std::byte>(source.end() - uint64_t{ kRow } * kRows, source.end()));
}

TEST_CASE("a barrier at the start of a list orders the previous list's copy on the queue", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const std::vector<std::byte> source = test::pattern(kBig, 7);
    const Buffer slow = kit.buffer(kBig, Memory::Upload, BufferUsage::None, source);
    const Buffer middle = kit.buffer(kBig, Memory::Gpu, BufferUsage::None, test::pattern(kBig, 8));
    const Buffer readback = kit.buffer(kTail, Memory::Readback);
    CommandList producer = kit.list(QueueType::Graphics, "test.producer");
    producer.copyBuffer(slow, 0, middle, 0, kBig);
    CommandList consumer = kit.list(QueueType::Graphics, "test.consumer");
    consumer.barrier({}, std::array{ tailWrittenToRead(middle) });
    consumer.copyBuffer(middle, kBig - kTail, readback, 0, kTail);
    // Both lists go in one submission, so only the barrier orders them.
    kit.run(std::array{ producer, consumer });
    const std::vector<std::byte> readbackBytes = kit.read(readback);
    CHECK(readbackBytes == tailOf(source));
}

TEST_CASE("a barrier after a copy in the same encoder orders the previous list's copy and its own", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const std::vector<std::byte> earlier = test::pattern(kBig, 11);
    const std::vector<std::byte> own = test::pattern(kBig, 12);
    const Buffer earlierSource = kit.buffer(kBig, Memory::Upload, BufferUsage::None, earlier);
    const Buffer ownSource = kit.buffer(kBig, Memory::Upload, BufferUsage::None, own);
    const Buffer earlierTarget = kit.buffer(kBig, Memory::Gpu, BufferUsage::None, test::pattern(kBig, 13));
    const Buffer ownTarget = kit.buffer(kBig, Memory::Gpu, BufferUsage::None, test::pattern(kBig, 14));
    const Buffer scratch = kit.buffer(kTail, Memory::Gpu, BufferUsage::None, test::pattern(kTail, 15));
    const Buffer scratchTarget = kit.buffer(kTail, Memory::Gpu, BufferUsage::None);
    const Buffer earlierReadback = kit.buffer(kTail, Memory::Readback);
    const Buffer ownReadback = kit.buffer(kTail, Memory::Readback);
    CommandList producer = kit.list(QueueType::Graphics, "test.producer");
    producer.copyBuffer(earlierSource, 0, earlierTarget, 0, kBig);
    // The consumer's encoder has copied before the barrier, so the barrier lies after a command in its destination stage:
    // the work of the producer's encoder is ordered by the barrier's queue-level part, the encoder's own slow copy by its
    // encoder-level part, and only the barrier orders either.
    CommandList consumer = kit.list(QueueType::Graphics, "test.consumer");
    consumer.copyBuffer(scratch, 0, scratchTarget, 0, kTail);
    consumer.copyBuffer(ownSource, 0, ownTarget, 0, kBig);
    consumer.barrier(std::array{ copyToCopy() });
    consumer.copyBuffer(earlierTarget, kBig - kTail, earlierReadback, 0, kTail);
    consumer.copyBuffer(ownTarget, kBig - kTail, ownReadback, 0, kTail);
    kit.run(std::array{ producer, consumer });
    const std::vector<std::byte> earlierReadbackBytes = kit.read(earlierReadback);
    CHECK(earlierReadbackBytes == tailOf(earlier));
    const std::vector<std::byte> ownReadbackBytes = kit.read(ownReadback);
    CHECK(ownReadbackBytes == tailOf(own));
}

TEST_CASE("a barrier at the end of a list orders the next list's copy on the queue", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const std::vector<std::byte> source = test::pattern(kBig, 9);
    const Buffer slow = kit.buffer(kBig, Memory::Upload, BufferUsage::None, source);
    const Buffer middle = kit.buffer(kBig, Memory::Gpu, BufferUsage::None, test::pattern(kBig, 10));
    const Buffer readback = kit.buffer(kTail, Memory::Readback);
    CommandList producer = kit.list(QueueType::Graphics, "test.producer");
    producer.copyBuffer(slow, 0, middle, 0, kBig);
    producer.barrier({}, std::array{ tailWrittenToRead(middle) });
    CommandList consumer = kit.list(QueueType::Graphics, "test.consumer");
    consumer.copyBuffer(middle, kBig - kTail, readback, 0, kTail);
    kit.run(std::array{ producer, consumer });
    const std::vector<std::byte> readbackBytes = kit.read(readback);
    CHECK(readbackBytes == tailOf(source));
}

TEST_CASE("barriers across a scope boundary order copies in two encoders", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const std::vector<std::byte> source = test::pattern(kBig, 11);
    const Buffer slow = kit.buffer(kBig, Memory::Upload, BufferUsage::None, source);
    const Buffer middle = kit.buffer(kBig, Memory::Gpu, BufferUsage::None, test::pattern(kBig, 12));
    const Buffer readback = kit.buffer(kTail, Memory::Readback);
    CommandList list = kit.list(QueueType::Graphics, "test.list");
    list.beginScope("test.produce");
    list.copyBuffer(slow, 0, middle, 0, kBig);
    SECTION("the barrier between the scopes")
    {
        list.endScope();
        list.barrier({}, std::array{ tailWrittenToRead(middle) });
    }
    SECTION("the barrier inside the producing scope")
    {
        list.barrier({}, std::array{ tailWrittenToRead(middle) });
        list.endScope();
    }
    list.beginScope("test.consume");
    list.copyBuffer(middle, kBig - kTail, readback, 0, kTail);
    list.endScope();
    kit.run(std::array{ list });
    const std::vector<std::byte> readbackBytes = kit.read(readback);
    CHECK(readbackBytes == tailOf(source));
}

TEST_CASE("a chain of 64 copies with a barrier between each ends with the first source's bytes", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    constexpr uint64_t kSize = uint64_t{ 1 } << 20;
    constexpr uint32_t kCopies = 64;
    const std::vector<std::byte> source = test::pattern(kSize, 13);
    std::vector<Buffer> buffers{ kit.buffer(kSize, Memory::Upload, BufferUsage::None, source) };
    for (uint32_t index = 0; index < kCopies; ++index)
    {
        buffers.push_back(kit.buffer(kSize, Memory::Gpu, BufferUsage::None, test::pattern(kSize, 14 + index)));
    }
    CommandList list = kit.list(QueueType::Graphics, "test.list");
    for (uint32_t index = 0; index < kCopies; ++index)
    {
        if (index > 0)
        {
            list.barrier(
                {},
                std::array{ BufferBarrier{ .buffer = buffers[index],
                                           .srcStage = Stage::Copy,
                                           .srcAccess = Access::CopyWrite,
                                           .dstStage = Stage::Copy,
                                           .dstAccess = Access::CopyRead } }
            );
        }
        list.copyBuffer(buffers[index], 0, buffers[index + 1], 0, kSize);
    }
    kit.run(std::array{ list });
    const std::vector<std::byte> buffersBytes = kit.readBuffer(buffers.back());
    CHECK(buffersBytes == source);
}

TEST_CASE("barriers order copies on the Compute and Copy queues as on Graphics", "[conformance]")
{
    test::requireGpu();
    const QueueType type = GENERATE(QueueType::Graphics, QueueType::Compute, QueueType::Copy);
    CAPTURE(static_cast<int>(type));
    test::GpuKit kit;
    const std::vector<std::byte> source = test::pattern(kBig, 15);
    const Buffer slow = kit.buffer(kBig, Memory::Upload, BufferUsage::None, source);
    const Buffer middle = kit.buffer(kBig, Memory::Gpu, BufferUsage::None, test::pattern(kBig, 16));
    const Buffer readback = kit.buffer(kTail, Memory::Readback);
    SECTION("within a list")
    {
        CommandList list = kit.list(type, "test.list");
        list.copyBuffer(slow, 0, middle, 0, kBig);
        list.barrier({}, std::array{ tailWrittenToRead(middle) });
        list.copyBuffer(middle, kBig - kTail, readback, 0, kTail);
        kit.run(std::array{ list });
    }
    SECTION("across lists")
    {
        CommandList producer = kit.list(type, "test.producer");
        producer.copyBuffer(slow, 0, middle, 0, kBig);
        producer.barrier({}, std::array{ tailWrittenToRead(middle) });
        CommandList consumer = kit.list(type, "test.consumer");
        consumer.copyBuffer(middle, kBig - kTail, readback, 0, kTail);
        kit.run(std::array{ producer, consumer });
    }
    const std::vector<std::byte> readbackBytes = kit.read(readback);
    CHECK(readbackBytes == tailOf(source));
}

TEST_CASE("a barrier holds back every later encoder on the queue, not only the first", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Buffer slow = kit.buffer(kBig, Memory::Upload);
    const Buffer target = kit.buffer(kBig, Memory::Gpu, BufferUsage::None, test::pattern(kBig, 17));
    const std::vector<std::byte> unrelated = test::pattern(kTail, 18);
    const Buffer small = kit.buffer(kTail, Memory::Upload, BufferUsage::None, unrelated);
    const Buffer aside = kit.buffer(kTail, Memory::Gpu);
    const Buffer readback = kit.buffer(kTail, Memory::Readback);
    // Each round writes a fresh pattern over the bytes the round before left in the target.
    constexpr uint32_t kRounds = 4;
    SECTION("within one Compute list, encoders split by scope boundaries")
    {
        for (uint32_t round = 0; round < kRounds; ++round)
        {
            CAPTURE(round);
            const std::vector<std::byte> expected = writeSlowSource(kit, slow, 19 + round);
            CommandList list = kit.list(QueueType::Compute, "test.list");
            list.copyBuffer(slow, 0, target, 0, kBig);
            list.barrier({}, std::array{ tailWrittenToRead(target) });
            list.beginScope("test.first");
            list.copyBuffer(small, 0, aside, 0, kTail);
            list.endScope();
            list.beginScope("test.second");
            list.copyBuffer(target, kBig - kTail, readback, 0, kTail);
            list.endScope();
            kit.run(std::array{ list });
            const std::vector<std::byte> readbackBytes = kit.read(readback);
            CHECK(readbackBytes == expected);
        }
    }
    SECTION("across two lists, the barrier at the end of the first")
    {
        for (uint32_t round = 0; round < kRounds; ++round)
        {
            CAPTURE(round);
            const std::vector<std::byte> expected = writeSlowSource(kit, slow, 29 + round);
            CommandList producer = kit.list(QueueType::Compute, "test.producer");
            producer.copyBuffer(slow, 0, target, 0, kBig);
            producer.barrier({}, std::array{ tailWrittenToRead(target) });
            CommandList consumer = kit.list(QueueType::Compute, "test.consumer");
            consumer.copyBuffer(small, 0, aside, 0, kTail);
            consumer.beginScope("test.second");
            consumer.copyBuffer(target, kBig - kTail, readback, 0, kTail);
            consumer.endScope();
            kit.run(std::array{ producer, consumer });
            const std::vector<std::byte> readbackBytes = kit.read(readback);
            CHECK(readbackBytes == expected);
        }
    }
    SECTION("across two lists, the barrier at the start of the second")
    {
        for (uint32_t round = 0; round < kRounds; ++round)
        {
            CAPTURE(round);
            const std::vector<std::byte> expected = writeSlowSource(kit, slow, 39 + round);
            CommandList producer = kit.list(QueueType::Compute, "test.producer");
            producer.copyBuffer(slow, 0, target, 0, kBig);
            CommandList consumer = kit.list(QueueType::Compute, "test.consumer");
            consumer.barrier({}, std::array{ tailWrittenToRead(target) });
            consumer.copyBuffer(small, 0, aside, 0, kTail);
            consumer.beginScope("test.second");
            consumer.copyBuffer(target, kBig - kTail, readback, 0, kTail);
            consumer.endScope();
            kit.run(std::array{ producer, consumer });
            const std::vector<std::byte> readbackBytes = kit.read(readback);
            CHECK(readbackBytes == expected);
        }
    }
    const std::vector<std::byte> asideBytes = readRange(kit, aside, 0, kTail);
    CHECK(asideBytes == unrelated);
}

TEST_CASE("a barrier from Undefined waits for the writes of its source stage before a later write", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const ShaderLibrary library =
        test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("BarrierOracle"), "BarrierOracle"), "shader library");
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(ComputePipelineDesc{ .compute = { library, "delayedFillMain" }, .label = "test.delayedFill" }), "pipeline"
    );
    const Texture texture = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kDelayEdge, kDelayEdge, 1 }, .usage = TextureUsage::Storage, .label = "test.delayed" }
        ),
        "texture"
    );
    const ViewIndex view = test::requireCreated(kit.device.createView(texture, TextureViewDesc{ .usage = TextureUsage::Storage }), "view");
    // A slow fill, then a discard from Undefined whose source is the compute stage and names no access (VU-rojo-sync-0016),
    // then a fast fill of the same texels. The discard must still wait for the slow fill's stores (VU-rojo-sync-0024): a
    // barrier that did not would let the slow fill's last groups store red over the fast fill's green.
    constexpr uint32_t kRounds = 4;
    for (uint32_t round = 0; round < kRounds; ++round)
    {
        CAPTURE(round);
        CommandList list = kit.list(QueueType::Graphics, "test.delayed");
        const std::array<TextureBarrier, 1> toWrite{ TextureBarrier{ .texture = texture,
                                                                     .dstStage = Stage::ComputeShader,
                                                                     .dstAccess = Access::ShaderWrite,
                                                                     .oldLayout = Layout::Undefined,
                                                                     .newLayout = Layout::ShaderWrite } };
        list.barrier({}, {}, toWrite);
        delayedFill(list, pipeline, view, kSlowSpins, { 1.0f, 0.0f, 0.0f, 1.0f });
        const std::array<TextureBarrier, 1> discard{ TextureBarrier{ .texture = texture,
                                                                     .srcStage = Stage::ComputeShader,
                                                                     .srcAccess = Access::None,
                                                                     .dstStage = Stage::ComputeShader,
                                                                     .dstAccess = Access::ShaderWrite,
                                                                     .oldLayout = Layout::Undefined,
                                                                     .newLayout = Layout::ShaderWrite } };
        list.barrier({}, {}, discard);
        delayedFill(list, pipeline, view, 0, { 0.0f, 1.0f, 0.0f, 1.0f });
        const std::array<TextureBarrier, 1> toCopy{ TextureBarrier{ .texture = texture,
                                                                    .srcStage = Stage::ComputeShader,
                                                                    .srcAccess = Access::ShaderWrite,
                                                                    .dstStage = Stage::Copy,
                                                                    .dstAccess = Access::CopyRead,
                                                                    .oldLayout = Layout::ShaderWrite,
                                                                    .newLayout = Layout::CopySrc } };
        list.barrier({}, {}, toCopy);
        kit.run(std::array{ list });
        const std::vector<std::byte> texels = kit.readTexture(texture, TextureRegion{ .extent = { kDelayEdge, kDelayEdge, 1 } }, Format::RGBA8Unorm);
        REQUIRE(texels.size() == size_t{ kDelayEdge } * kDelayEdge * 4);
        CHECK(texelsOtherThan(texels, kFastTexel) == 0u);
    }
}

// Observes whether a discard of a render target waits for a slow dispatch's writes to the same heap bytes; a wrong
// order can leave bytes that differ from the clear or drawn color. Each round draws the other half so that contents of
// the round before show; a clean run proves no ordering.
TEST_CASE("a texture placed over heap bytes a slow dispatch wrote renders after a discard", "[conformance]")
{
    test::requireGpu();
#ifndef NDEBUG
    constexpr bool kValidation = true;
#else
    constexpr bool kValidation = false;
#endif
    test::GpuKit kit(2, false, kValidation);

    constexpr uint32_t kRounds = 4;
    const TextureDesc textureDesc{ .type = TextureType::Tex2D,
                                   .format = Format::RGBA8Unorm,
                                   .extent = { kDelayEdge, kDelayEdge, 1 },
                                   .usage = TextureUsage::RenderTarget,
                                   .label = "test.alias.texture" };
    const PlacementRequirements textureReq = kit.device.placementRequirements(textureDesc);
    REQUIRE(textureReq.size != 0);
    REQUIRE(textureReq.alignment != 0);
    const BufferDesc bufferDesc{ .size = textureReq.size, .memory = Memory::Gpu, .usage = BufferUsage::ShaderWrite };
    const PlacementRequirements bufferReq = kit.device.placementRequirements(bufferDesc);
    REQUIRE(bufferReq.size != 0);
    REQUIRE(bufferReq.alignment != 0);
    const Heap heap = test::requireCreated(
        kit.device.createHeap(HeapDesc{ .size = std::max(textureReq.size, bufferReq.size), .memory = Memory::Gpu, .label = "test.alias.heap" }), "heap"
    );
    const Placement placement{ .heap = heap, .offset = 0 };
    const Buffer buffer = kit.buffer(bufferDesc.size, bufferDesc.memory, bufferDesc.usage, {}, placement);
    const Texture texture = test::requireCreated(kit.device.createTexture(textureDesc, {}, placement), "texture");

    // The dispatch writes every word of the placement, whose bytes may also hold the texture's compression metadata.
    const uint32_t words = static_cast<uint32_t>(bufferDesc.size / sizeof(uint32_t));
    REQUIRE(words != 0);
    const Addr target = kit.device.address(buffer);
    const ShaderLibrary barrierOracle =
        test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("BarrierOracle"), "BarrierOracle"), "BarrierOracle");
    const Pipeline delayedBufferFill = test::requireCreated(
        kit.device.createPipeline(ComputePipelineDesc{ .compute = { barrierOracle, "delayedBufferFillMain" }, .label = "test.delayedBufferFill" }),
        "delayedBufferFillMain pipeline"
    );
    const ShaderLibrary drawOracle = test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "DrawOracle");
    const std::array targets{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Pipeline solid = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { drawOracle, "fullscreenVertexMain" }, .fragment = { drawOracle, "solidFragmentMain" }, .colors = targets, .label = "test.solid" }
        ),
        "solid pipeline"
    );

    const TextureBarrier discard{ .texture = texture,
                                  .srcStage = Stage::ComputeShader,
                                  .srcAccess = Access::None,
                                  .dstStage = Stage::ColorAttachment,
                                  .dstAccess = Access::ColorAttachmentWrite,
                                  .oldLayout = Layout::Undefined,
                                  .newLayout = Layout::ColorAttachment };
    const TextureRegion region{ .extent = textureDesc.extent };

    {
        CommandList list = kit.list(QueueType::Graphics, "test.alias.producer");
        recordAliasProducer(list, delayedBufferFill, buffer, target, words, kSlowSpins);
        kit.run(std::array{ list });
        const std::vector<std::byte> got = kit.readBuffer(buffer);
        REQUIRE(got.size() == bufferDesc.size);
        uint32_t index = 0;
        for (; index < words; ++index)
        {
            uint32_t word = 0;
            std::memcpy(&word, got.data() + size_t{ index } * sizeof(word), sizeof(word));
            if (word != kAliasRed)
            {
                UNSCOPED_INFO(std::format("first difference at word {}: {:#010x}, expected {:#010x}", index, word, kAliasRed));
                break;
            }
        }
        REQUIRE(index == words);
    }
    kit.nextFrame();
    std::array<std::byte, 4> drawnColor{};
    {
        // The buffer readback's copy is the last use of the aliased bytes before the discard.
        TextureBarrier controlDiscard = discard;
        controlDiscard.srcStage = Stage::Copy;
        CommandList list = kit.list(QueueType::Graphics, "test.alias.discard");
        recordAliasRender(list, texture, solid, controlDiscard, true);
        kit.run(std::array{ list });
        const std::vector<std::byte> got = kit.readTexture(texture, region, Format::RGBA8Unorm);
        INFO("Control failed in the render path after the host wait completed.");
        REQUIRE(countWrongAliasPixels(got, true, kNominalDrawn, 1) == 0);
        std::copy_n(got.begin(), drawnColor.size(), drawnColor.begin());
        REQUIRE(countWrongAliasPixels(got, true, drawnColor) == 0);
    }
    kit.nextFrame();

    // The texture readback is the last use of the aliased bytes before each round reuses the buffer.
    const std::array reuse{ GlobalBarrier{
        .srcStage = Stage::Copy, .srcAccess = Access::CopyRead, .dstStage = Stage::ComputeShader, .dstAccess = Access::ShaderWrite } };
    for (uint32_t round = 0; round < kRounds; ++round)
    {
        CAPTURE(round);
        const bool drawLeft = round % 2 != 0;
        CommandList list = kit.list(QueueType::Graphics, "test.alias.discard");
        list.barrier(reuse);
        recordAliasProducer(list, delayedBufferFill, buffer, target, words, kSlowSpins);
        recordAliasRender(list, texture, solid, discard, drawLeft);
        kit.run(std::array{ list });
        const std::vector<std::byte> got = kit.readTexture(texture, region, Format::RGBA8Unorm);
        CHECK(countWrongAliasPixels(got, drawLeft, drawnColor) == 0);
        kit.nextFrame();
    }

    kit.device.destroy(solid);
    kit.device.destroy(delayedBufferFill);
    kit.device.destroy(drawOracle);
    kit.device.destroy(barrierOracle);
    kit.device.destroy(texture);
    kit.device.destroy(buffer);
    kit.device.destroy(heap);
}
