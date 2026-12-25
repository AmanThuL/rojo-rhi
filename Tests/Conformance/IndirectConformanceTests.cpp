//----------------------------------------------------------------------------------------------------------------------
/// @file IndirectConformanceTests.cpp
/// @brief Observes counted draws on a GPU through the draw oracle: records, counts, drawIds, splits, state, roots, passes and threads.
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
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kEdge = 256;

    // An RGBA16Float target holds every oracle value exactly while each drawId plus one is at most 2048.
    constexpr uint32_t kHalfExact = 2047;

    constexpr Viewport kFull{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) };
    constexpr Rect2D kFullRect{ 0, 0, kEdge, kEdge };

    enum class CountKind : uint8_t
    {
        Null,
        Full,
        Quarter,
        Zero,
        Above,
    };

    std::string_view nameOf(CountKind kind)
    {
        switch (kind)
        {
        case CountKind::Null: return "null";
        case CountKind::Full: return "full";
        case CountKind::Quarter: return "quarter";
        case CountKind::Zero: return "zero";
        case CountKind::Above: return "above";
        }
        return "";
    }

    uint32_t countOf(CountKind kind, uint32_t maxCount)
    {
        switch (kind)
        {
        case CountKind::Null:
        case CountKind::Full: return maxCount;
        case CountKind::Quarter: return maxCount / 4;
        case CountKind::Zero: return 0;
        case CountKind::Above: return maxCount + 3;
        }
        return 0;
    }

    // A permutation of the records for a `maxCount` that 7919 does not divide. For a power of two no record keeps its place.
    uint32_t drawIdOf(uint32_t i, uint32_t maxCount)
    {
        return static_cast<uint32_t>((uint64_t{ 7919 } * i + 13) % maxCount);
    }

    // `value` must be zero or a normal half-precision value held exactly.
    uint16_t halfOf(float value)
    {
        if (value == 0.0f)
        {
            return 0;
        }
        const auto bits = std::bit_cast<uint32_t>(value);
        const uint32_t sign = (bits >> 16) & 0x8000u;
        const auto exponent = static_cast<uint32_t>(static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15);
        return static_cast<uint16_t>(sign | (exponent << 10) | ((bits >> 13) & 0x3FFu));
    }

    // Four float channels per texel; an `R32Float` target keeps only the first.
    struct Image
    {
        explicit Image(Format targetFormat) : format(targetFormat)
        {
        }

        // `cell` is the oracle's pixel of a drawId plus 16,384 times the instance.
        void set(uint32_t cell, const std::array<float, 4>& value)
        {
            texels[cell] = value;
        }

        std::vector<std::byte> bytes() const
        {
            std::vector<std::byte> out;
            for (const std::array<float, 4>& texel : texels)
            {
                if (format == Format::R32Float)
                {
                    const auto* first = reinterpret_cast<const std::byte*>(&texel[0]);
                    out.insert(out.end(), first, first + sizeof(float));
                    continue;
                }
                for (const float channel : texel)
                {
                    const uint16_t half = halfOf(channel);
                    const auto* first = reinterpret_cast<const std::byte*>(&half);
                    out.insert(out.end(), first, first + sizeof(half));
                }
            }
            return out;
        }

        Format format;
        std::vector<std::array<float, 4>> texels = std::vector<std::array<float, 4>>(size_t{ kEdge } * kEdge);
    };

    std::string differences(const std::vector<std::byte>& actual, const Image& expected)
    {
        const std::vector<std::byte> want = expected.bytes();
        if (actual.size() != want.size())
        {
            return std::format("{} bytes read back, expected {}", actual.size(), want.size());
        }
        const size_t texelBytes = expected.format == Format::R32Float ? 4 : 8;
        std::string text;
        uint32_t found = 0;
        for (size_t texel = 0; texel < want.size() / texelBytes; ++texel)
        {
            const size_t at = texel * texelBytes;
            if (std::memcmp(&actual[at], &want[at], texelBytes) == 0)
            {
                continue;
            }
            if (++found <= 8)
            {
                uint64_t got = 0;
                uint64_t wanted = 0;
                std::memcpy(&got, &actual[at], texelBytes);
                std::memcpy(&wanted, &want[at], texelBytes);
                text += std::format("({}, {}): {:016x}, expected {:016x}\n", texel % kEdge, texel / kEdge, got, wanted);
            }
        }
        if (found > 0)
        {
            text += std::format("{} texels differ", found);
        }
        return text;
    }

    ShaderLibrary loadLibrary(Device device, std::string_view name)
    {
        const std::vector<std::byte> blob = test::shaderLibraryFile(name);
        return test::requireCreated(device.loadShaderLibrary(blob, name), "shader library");
    }

    std::array<float, 4> oracleValue(uint32_t drawId, uint32_t base = 0)
    {
        return { static_cast<float>(drawId + 1), 1.0f, static_cast<float>(base + 1), 1.0f };
    }

    template<class T> std::vector<std::byte> bytesOf(std::span<T> values)
    {
        const std::span<const std::byte> bytes = std::as_bytes(values);
        return { bytes.begin(), bytes.end() };
    }

    struct Oracle
    {
        explicit Oracle(test::GpuKit& created) : kit(created), library(loadLibrary(created.device, "DrawOracle"))
        {
        }

        Pipeline pipeline(Format format, const BlendState& blend = {}, std::string_view fragment = "oracleFragmentMain") const
        {
            const std::array targets{ ColorTarget{ .format = format, .blend = blend } };
            Result<Pipeline> made = kit.device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { library, "oracleVertexMain" }, .fragment = { library, fragment }, .colors = targets, .label = "test.oracle" }
            );
            if (!made)
            {
                FAIL(made.error().message);
            }
            return *made;
        }

        Texture target(Format format) const
        {
            return test::requireCreated(
                kit.device.createTexture(
                    TextureDesc{ .type = TextureType::Tex2D,
                                 .format = format,
                                 .extent = { kEdge, kEdge, 1 },
                                 .usage = TextureUsage::RenderTarget,
                                 .label = "test.target" }
                ),
                "texture"
            );
        }

        static void begin(CommandList list, Texture texture, Pipeline bound)
        {
            test::transition(list, texture, Layout::Undefined, Layout::ColorAttachment);
            const std::array colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear } };
            list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kFullRect, .label = "test.pass" });
            list.setPipeline(bound);
            list.setViewport(kFull);
            list.setScissor(kFullRect);
        }

        std::vector<std::byte> read(Texture texture, Format format) const
        {
            return kit.readTexture(texture, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format);
        }

        Buffer count(uint32_t value) const
        {
            return kit.buffer(sizeof(value), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&value, 1)));
        }

        test::GpuKit& kit;
        ShaderLibrary library;
    };

    // Record i draws three vertices and one instance from first vertex 0, with drawId `drawIdOf(i, maxCount)` plus
    // `firstDrawId` and first instance 1000 plus i.
    std::vector<DrawIndirectArgs> drawRecords(uint32_t maxCount, uint32_t firstDrawId = 0)
    {
        std::vector<DrawIndirectArgs> records;
        records.reserve(maxCount);
        for (uint32_t i = 0; i < maxCount; ++i)
        {
            records.push_back(
                DrawIndirectArgs{ .drawId = firstDrawId + drawIdOf(i, maxCount), .vertexCount = 3, .instanceCount = 1, .firstInstance = 1000 + i }
            );
        }
        return records;
    }

    Image drawnImage(std::span<const DrawIndirectArgs> records, uint32_t drawn, Image image)
    {
        for (uint32_t i = 0; i < drawn; ++i)
        {
            image.set(records[i].drawId, oracleValue(records[i].drawId));
        }
        return image;
    }

    // `RGBA16Float` also shows the instance and the first vertex while it holds every value exactly; past that, `R32Float`
    // holds the drawId alone.
    Format formatFor(uint32_t maxCount)
    {
        return maxCount <= kHalfExact ? Format::RGBA16Float : Format::R32Float;
    }
} // namespace

TEST_CASE("drawIndirect draws min(count, maxCount) records", "[conformance]")
{
    test::requireGpu();
    const uint32_t wanted = GENERATE(1u, 16u, 256u, 4096u, 65536u);
    const auto kind = GENERATE(CountKind::Null, CountKind::Full, CountKind::Quarter, CountKind::Zero, CountKind::Above);
    test::GpuKit kit;
    if (kind != CountKind::Null)
    {
        test::requireIndirectDrawCount(kit.device);
    }
    const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
    CAPTURE(maxCount, nameOf(kind));
    const Oracle oracle(kit);
    const Format format = formatFor(maxCount);
    const Pipeline pipeline = oracle.pipeline(format);
    const Texture target = oracle.target(format);
    const std::vector<DrawIndirectArgs> records = drawRecords(maxCount);
    const Buffer args = kit.buffer(records.size() * sizeof(DrawIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records)));
    const uint32_t count = countOf(kind, maxCount);
    const Buffer counted = kind == CountKind::Null ? Buffer{} : oracle.count(count);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    Oracle::begin(list, target, pipeline);
    list.drawIndirect(kit.device.address(args), maxCount, kind == CountKind::Null ? Addr{} : kit.device.address(counted));
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::string difference = differences(oracle.read(target, format), drawnImage(records, std::min(count, maxCount), Image(format)));
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("drawIndirect at the maxDrawIndirectCount limit draws the records its count names", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireIndirectDrawCount(kit.device);
    const uint32_t limit = kit.device.capabilities().limits.maxDrawIndirectCount;
    const uint64_t bytes = uint64_t{ limit } * sizeof(DrawIndirectArgs);
    if (bytes > kit.device.capabilities().limits.maxBufferSize)
    {
        SKIP("maxDrawIndirectCount records exceed maxBufferSize");
    }
    CAPTURE(limit);
    // Three drawn records, or as many as the limit allows, at the start of a buffer of `limit` records; the rest are
    // undefined and never read.
    const uint32_t three = test::withinIndirectLimit(kit.device, 3);
    const std::vector<DrawIndirectArgs> drawn = drawRecords(three);
    Result<Buffer> created = kit.device.createBuffer(
        BufferDesc{ .size = bytes, .memory = Memory::Gpu, .usage = BufferUsage::IndirectArgs, .label = "test.limitRecords" }, bytesOf(std::span(drawn))
    );
    if (!created)
    {
        SKIP("the device could not make a buffer of maxDrawIndirectCount records: " << created.error().message);
    }
    const Buffer args = *created;
    const Oracle oracle(kit);
    const Format format = formatFor(4);
    const Pipeline pipeline = oracle.pipeline(format);
    const Texture target = oracle.target(format);
    const Buffer counted = oracle.count(three);
    CommandList list = kit.list(QueueType::Graphics, "test.indirectLimit");
    Oracle::begin(list, target, pipeline);
    list.drawIndirect(kit.device.address(args), limit, kit.device.address(counted));
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::string difference = differences(oracle.read(target, format), drawnImage(drawn, three, Image(format)));
    kit.device.destroy(args);
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("drawIndexedIndirect draws min(count, maxCount) records with firstIndex, baseVertex invisible", "[conformance]")
{
    test::requireGpu();
    const uint32_t wanted = GENERATE(1u, 256u, 65536u);
    const IndexType type = GENERATE(IndexType::UInt16, IndexType::UInt32);
    const auto kind = GENERATE(CountKind::Null, CountKind::Quarter, CountKind::Above);
    test::GpuKit kit;
    if (kind != CountKind::Null)
    {
        test::requireIndirectDrawCount(kit.device);
    }
    const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
    CAPTURE(maxCount, static_cast<uint32_t>(type), nameOf(kind));
    const Oracle oracle(kit);
    const Format format = formatFor(maxCount);
    const Pipeline pipeline = oracle.pipeline(format);
    const Texture target = oracle.target(format);
    // Index k holds k + 6. Record i reads three of them from 3 (i mod 4) with baseVertex -6, 0 or 21, which vertexIndex
    // excludes: each triangle's vertices are the index values, consecutive from firstIndex + 6, a multiple of 3 and the
    // oracle's flat first vertex, which a lost firstIndex or an added baseVertex changes.
    constexpr std::array<int32_t, 3> kBaseVertices{ -6, 0, 21 };
    std::vector<std::byte> indexBytes;
    for (uint32_t k = 0; k < 12; ++k)
    {
        const uint32_t value = k + 6;
        if (type == IndexType::UInt16)
        {
            const auto narrow = static_cast<uint16_t>(value);
            indexBytes.insert(indexBytes.end(), reinterpret_cast<const std::byte*>(&narrow), reinterpret_cast<const std::byte*>(&narrow) + 2);
        }
        else
        {
            indexBytes.insert(indexBytes.end(), reinterpret_cast<const std::byte*>(&value), reinterpret_cast<const std::byte*>(&value) + 4);
        }
    }
    const Buffer indices = kit.buffer(indexBytes.size(), Memory::Gpu, BufferUsage::Index, indexBytes);
    std::vector<DrawIndexedIndirectArgs> records;
    Image expected(format);
    const uint32_t count = countOf(kind, maxCount);
    for (uint32_t i = 0; i < maxCount; ++i)
    {
        const uint32_t firstIndex = 3 * (i % 4);
        const int32_t baseVertex = kBaseVertices[i % 3];
        const uint32_t drawId = drawIdOf(i, maxCount);
        records.push_back(
            DrawIndexedIndirectArgs{
                .drawId = drawId, .indexCount = 3, .instanceCount = 1, .firstIndex = firstIndex, .baseVertex = baseVertex, .firstInstance = 1000 + i }
        );
        if (i < count)
        {
            expected.set(drawId, oracleValue(drawId, firstIndex + 6));
        }
    }
    const Buffer args = kit.buffer(records.size() * sizeof(DrawIndexedIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records)));
    const Buffer counted = kind == CountKind::Null ? Buffer{} : oracle.count(count);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    Oracle::begin(list, target, pipeline);
    list.drawIndexedIndirect(indices, type, kit.device.address(args), maxCount, kind == CountKind::Null ? Addr{} : kit.device.address(counted));
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::string difference = differences(oracle.read(target, format), expected);
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("records and a count written by the GPU earlier in the list are read after the barrier", "[conformance]")
{
    test::requireGpu();
    const uint32_t wanted = GENERATE(1u, 64u);
    test::GpuKit kit;
    test::requireIndirectDrawCount(kit.device);
    const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
    CAPTURE(maxCount);
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    const Pipeline pipeline = oracle.pipeline(format);
    const Texture target = oracle.target(format);
    const std::vector<DrawIndirectArgs> records = drawRecords(maxCount);
    const uint64_t bytes = records.size() * sizeof(DrawIndirectArgs);
    const Buffer staged = kit.buffer(bytes, Memory::Upload, BufferUsage::None, bytesOf(std::span(records)));
    // The records and the count start as zeroes, which draw nothing: only the GPU's writes make them draw.
    const std::vector<std::byte> zeroes(bytes, std::byte{ 0 });
    const Buffer args = kit.buffer(bytes, Memory::Gpu, BufferUsage::IndirectArgs, zeroes);
    // The fill kernel writes the count, so its buffer takes shader writes.
    const uint32_t zero = 0;
    const Buffer counted = kit.buffer(sizeof(zero), Memory::Gpu, BufferUsage::IndirectArgs | BufferUsage::ShaderWrite, std::as_bytes(std::span(&zero, 1)));
    const uint32_t count = test::withinIndirectLimit(kit.device, maxCount == 1 ? 1 : 37);
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    list.copyBuffer(staged, 0, args, 0, bytes);
    // A pattern whose bytes differ runs the fill kernel, a dispatch, rather than a blit fill.
    list.fillBuffer(counted, 0, sizeof(uint32_t), count);
    const std::array writes{
        BufferBarrier{
            .buffer = args, .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::IndirectArgs, .dstAccess = Access::IndirectArgs },
        BufferBarrier{
            .buffer = counted, .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::IndirectArgs, .dstAccess = Access::IndirectArgs },
    };
    list.barrier({}, writes);
    Oracle::begin(list, target, pipeline);
    list.drawIndirect(kit.device.address(args), maxCount, kit.device.address(counted));
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::string difference = differences(oracle.read(target, format), drawnImage(records, std::min(count, maxCount), Image(format)));
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("a pass draws counted draws recorded before and after a direct draw and keeps its attachments and state", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    // Every draw writes its oracle value times the blend constants (0.5, 2, 0.25, 1), all of them exact in half precision; an
    // encoder that lost the constants writes zero, the clear value.
    const BlendState constant{
        .enable = true, .srcColor = BlendFactor::Constant, .dstColor = BlendFactor::Zero, .srcAlpha = BlendFactor::Constant, .dstAlpha = BlendFactor::Zero
    };
    const Pipeline pipeline = oracle.pipeline(format, constant);
    const Texture target = oracle.target(format);
    // Before the direct draw, drawIds 0 to 15; after it, drawIds 16 to 31, then drawId 8 alone through the writer kernel.
    const std::vector<DrawIndirectArgs> before = drawRecords(16);
    const std::vector<DrawIndirectArgs> after = drawRecords(16, 16);
    const std::vector<DrawIndirectArgs> lone = drawRecords(1, 8);
    const uint32_t sixteen = test::withinIndirectLimit(kit.device, 16);
    const Buffer beforeArgs = kit.buffer(sizeof(DrawIndirectArgs) * 16, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(before)));
    const Buffer afterArgs = kit.buffer(sizeof(DrawIndirectArgs) * 16, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(after)));
    const Buffer loneArgs = kit.buffer(sizeof(DrawIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(lone)));
    // The viewport and scissor of the counted draws after the direct one: shifted 32 texels right and 128 down, and clipped to
    // the 56 columns from 0 of the lower half, so drawIds 24 and above fall outside.
    constexpr uint32_t kShiftX = 32;
    constexpr uint32_t kShiftY = 128;
    constexpr Viewport kShifted{
        .x = static_cast<float>(kShiftX), .y = static_cast<float>(kShiftY), .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge)
    };
    constexpr Rect2D kClipped{ 0, kShiftY, 56, kEdge - kShiftY };
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    Oracle::begin(list, target, pipeline);
    list.setBlendConstants(0.5f, 2.0f, 0.25f, 1.0f);
    list.drawIndirect(kit.device.address(beforeArgs), sixteen);
    // The direct draw, moved 64 rows down, opens the render encoder; the state set on it after stays in force, and the counted
    // draws after it split the pass twice. Each resumed encoder must load what the one before stored and hold the pipeline,
    // the blend constants, the viewport and the scissor.
    list.setViewport(Viewport{ .y = 64.0f, .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
    list.draw(3);
    list.setViewport(kShifted);
    list.setScissor(kClipped);
    list.drawIndirect(kit.device.address(afterArgs), sixteen);
    list.draw(3, 1, 3);
    list.drawIndirect(kit.device.address(loneArgs), 1);
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const auto blended = [](const std::array<float, 4>& value) { return std::array{ value[0] * 0.5f, value[1] * 2.0f, value[2] * 0.25f, value[3] }; };
    Image expected(format);
    for (const DrawIndirectArgs& record : std::span(before).first(sixteen))
    {
        expected.set(record.drawId, blended(oracleValue(record.drawId)));
    }
    expected.set(64 * kEdge, blended(oracleValue(0)));
    for (const DrawIndirectArgs& record : std::span(after).first(sixteen))
    {
        if (record.drawId + kShiftX < kClipped.width)
        {
            expected.set(kShiftY * kEdge + kShiftX + record.drawId, blended(oracleValue(record.drawId)));
        }
    }
    expected.set(kShiftY * kEdge + kShiftX, blended(oracleValue(0)));
    expected.set(kShiftY * kEdge + kShiftX + lone[0].drawId, blended(oracleValue(lone[0].drawId)));
    const std::string difference = differences(oracle.read(target, format), expected);
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("direct, lone, written and counted draws interleaved in one pass each read their own drawId", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    const Pipeline pipeline = oracle.pipeline(format);
    const Texture target = oracle.target(format);
    // On Metal 4 a lone record with a null count binds itself for a native draw, a record of maxCount 1 with a count runs the
    // writer kernel and binds itself, sixteen records run the indirect command buffer, whose commands bind their own records,
    // and a direct draw binds the zero record back. A drawId left bound by the draw before would land a triangle in another's
    // pixel, and a direct draw that read a record's drawId would leave its own pixel empty.
    const std::vector<DrawIndirectArgs> counted = drawRecords(16);
    const std::array<DrawIndirectArgs, 3> lone{ DrawIndirectArgs{ .drawId = 100, .vertexCount = 3, .instanceCount = 1, .firstInstance = 900 },
                                                DrawIndirectArgs{ .drawId = 102, .vertexCount = 3, .instanceCount = 1, .firstInstance = 7 },
                                                DrawIndirectArgs{ .drawId = 103, .vertexCount = 3, .instanceCount = 1 } };
    const DrawIndexedIndirectArgs loneIndexed{ .drawId = 101, .indexCount = 3, .instanceCount = 1, .firstInstance = 77 };
    const std::array<uint16_t, 3> indices{ 0, 1, 2 };
    const Buffer countedArgs = kit.buffer(sizeof(DrawIndirectArgs) * 16, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(counted)));
    const Buffer loneArgs = kit.buffer(sizeof(lone), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span<const DrawIndirectArgs>(lone)));
    const Buffer indexedArgs = kit.buffer(sizeof(loneIndexed), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&loneIndexed, 1)));
    const Buffer indexBuffer = kit.buffer(sizeof(indices), Memory::Gpu, BufferUsage::Index, bytesOf(std::span<const uint16_t>(indices)));
    const Buffer one = oracle.count(1);
    const uint32_t sixteen = test::withinIndirectLimit(kit.device, 16);
    // A direct draw moved `row` rows down lands on drawId 0's pixel of that row.
    const auto direct = [](CommandList list, uint32_t row, auto draw) {
        list.setViewport(Viewport{ .y = static_cast<float>(row), .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
        draw();
        list.setViewport(kFull);
    };
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    Oracle::begin(list, target, pipeline);
    list.drawIndirect(kit.device.address(loneArgs), 1);
    direct(list, 64, [&] { list.draw(3); });
    list.drawIndirect(kit.device.address(countedArgs), sixteen);
    list.drawIndexedIndirect(indexBuffer, IndexType::UInt16, kit.device.address(indexedArgs), 1);
    direct(list, 65, [&] { list.drawIndexed(indexBuffer, IndexType::UInt16, 3); });
    list.drawIndirect(kit.device.address(loneArgs, sizeof(DrawIndirectArgs)), 1, test::countWhereSupported(kit.device, kit.device.address(one)));
    list.drawIndirect(kit.device.address(loneArgs, 2 * sizeof(DrawIndirectArgs)), 1);
    direct(list, 66, [&] { list.draw(3); });
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    Image expected = drawnImage(counted, sixteen, Image(format));
    for (const uint32_t drawId : { 100u, 101u, 102u, 103u })
    {
        expected.set(drawId, oracleValue(drawId));
    }
    for (const uint32_t row : { 64u, 65u, 66u })
    {
        expected.set(row * kEdge, oracleValue(0));
    }
    const std::string difference = differences(oracle.read(target, format), expected);
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("counted draws recorded before the render encoder opens use the pipeline bound before each", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    // The oracle's fragment entry writes the drawId; the solid one a constant color.
    const Pipeline ids = oracle.pipeline(format);
    const Pipeline solid = oracle.pipeline(format, {}, "solidFragmentMain");
    constexpr std::array kSolid{ 0.25f, 0.5f, 0.75f, 1.0f };
    const Texture target = oracle.target(format);
    // drawIds 0 to 3, 4 to 7, 8 alone through the writer kernel, and 9 to 12, with the pipelines alternating from `ids`.
    const std::array<std::vector<DrawIndirectArgs>, 4> records{ drawRecords(4), drawRecords(4, 4), drawRecords(1, 8), drawRecords(4, 9) };
    const std::array<Pipeline, 4> bound{ ids, solid, ids, solid };
    std::array<Buffer, 4> args{};
    for (size_t i = 0; i < records.size(); ++i)
    {
        args[i] = kit.buffer(sizeof(DrawIndirectArgs) * records[i].size(), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records[i])));
    }
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    Oracle::begin(list, target, ids);
    for (size_t i = 0; i < records.size(); ++i)
    {
        list.setPipeline(bound[i]);
        list.drawIndirect(kit.device.address(args[i]), test::withinIndirectLimit(kit.device, static_cast<uint32_t>(records[i].size())));
    }
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    Image expected(format);
    for (size_t i = 0; i < records.size(); ++i)
    {
        const uint32_t drawn = test::withinIndirectLimit(kit.device, static_cast<uint32_t>(records[i].size()));
        for (const DrawIndirectArgs& record : std::span(records[i]).first(drawn))
        {
            expected.set(record.drawId, i % 2 == 0 ? oracleValue(record.drawId) : kSolid);
        }
    }
    const std::string difference = differences(oracle.read(target, format), expected);
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("a record with no vertices, indices or instances draws nothing where the list drew one before", "[conformance]")
{
    test::requireGpu();
    const bool indexed = GENERATE(false, true);
    CAPTURE(indexed);
    // Two frame slots, so the third frame acquires the list of the first, whose indirect command buffers its counted draw
    // already filled with every record.
    constexpr uint32_t kSlots = 2;
    test::GpuKit kit(kSlots);
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    const Pipeline pipeline = oracle.pipeline(format);
    constexpr uint32_t kRecords = 16;
    const uint32_t maxCount = test::withinIndirectLimit(kit.device, kRecords);
    const std::vector<DrawIndirectArgs> drawn = drawRecords(kRecords);
    // In the third frame, records 1 and 5 have no vertices and records 3 and 7 no instances (no indices and no instances
    // when indexed).
    std::vector<DrawIndirectArgs> emptied = drawn;
    for (uint32_t i = 1; i < 8; i += 2)
    {
        (i % 4 == 1 ? emptied[i].vertexCount : emptied[i].instanceCount) = 0;
    }
    const auto indexedOf = [](std::span<const DrawIndirectArgs> records) {
        std::vector<DrawIndexedIndirectArgs> out;
        for (const DrawIndirectArgs& record : records)
        {
            out.push_back(
                DrawIndexedIndirectArgs{
                    .drawId = record.drawId, .indexCount = record.vertexCount, .instanceCount = record.instanceCount, .firstInstance = record.firstInstance }
            );
        }
        return out;
    };
    const auto argsOf = [&](std::span<const DrawIndirectArgs> records) {
        if (!indexed)
        {
            return kit.buffer(records.size() * sizeof(DrawIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(records));
        }
        const std::vector<DrawIndexedIndirectArgs> converted = indexedOf(records);
        return kit.buffer(converted.size() * sizeof(DrawIndexedIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(converted)));
    };
    const std::array<uint32_t, 3> indexValues{ 0, 1, 2 };
    const Buffer indices = kit.buffer(sizeof(indexValues), Memory::Gpu, BufferUsage::Index, std::as_bytes(std::span(indexValues)));
    const auto record = [&](Texture target, Buffer args) {
        CommandList list = kit.list(QueueType::Graphics, "test.indirect");
        Oracle::begin(list, target, pipeline);
        if (indexed)
        {
            list.drawIndexedIndirect(indices, IndexType::UInt32, kit.device.address(args), maxCount);
        }
        else
        {
            list.drawIndirect(kit.device.address(args), maxCount);
        }
        list.endRenderPass();
        test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
        kit.run(std::array{ list });
    };
    const Buffer drawnArgs = argsOf(drawn);
    const Buffer emptiedArgs = argsOf(emptied);
    record(oracle.target(format), drawnArgs);
    for (uint32_t frame = 0; frame < kSlots; ++frame)
    {
        kit.device.endFrame();
        kit.device.beginFrame();
    }
    const Texture target = oracle.target(format);
    record(target, emptiedArgs);
    Image expected(format);
    for (const DrawIndirectArgs& args : std::span(emptied).first(maxCount))
    {
        if (args.vertexCount != 0 && args.instanceCount != 0)
        {
            expected.set(args.drawId, oracleValue(args.drawId));
        }
    }
    const std::string difference = differences(oracle.read(target, format), expected);
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("each counted draw sees the root recorded before it", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const ShaderLibrary oracle = loadLibrary(kit.device, "DrawOracle");
    const ShaderLibrary fragment = loadLibrary(kit.device, "AbiFragment");
    const Format format = Format::RGBA16Float;
    const std::array targets{ ColorTarget{ .format = format } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { oracle, "oracleVertexMain" }, .fragment = { fragment, "fragmentMain" }, .colors = targets, .label = "test.abiFragment" }
        ),
        "pipeline"
    );
    // Two one-texel views of distinct values, one per root.
    const std::array<std::array<float, 4>, 2> values{ std::array{ 0.25f, 0.5f, 0.75f, 1.0f }, std::array{ 0.5f, 0.25f, 0.125f, 1.0f } };
    std::array<ViewIndex, 2> views{};
    for (size_t i = 0; i < 2; ++i)
    {
        const std::array<uint16_t, 4> texel{ halfOf(values[i][0]), halfOf(values[i][1]), halfOf(values[i][2]), halfOf(values[i][3]) };
        const std::array data{ TextureData{ std::as_bytes(std::span(texel)), sizeof(texel), 0 } };
        const Texture sampled = test::requireCreated(
            kit.device.createTexture(TextureDesc{ .format = format, .extent = { 1, 1, 1 }, .usage = TextureUsage::Sampled, .label = "test.texel" }, data),
            "texel texture"
        );
        views[i] = test::requireCreated(kit.device.createView(sampled, {}), "texel view");
    }
    const SamplerIndex sampler = test::requireCreated(
        kit.device.createSampler(SamplerDesc{ .filter = SamplerFilter::Nearest, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge }),
        "sampler"
    );
    const Texture target = test::requireCreated(
        kit.device.createTexture(TextureDesc{ .format = format, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }),
        "target texture"
    );
    // The first and third counted draws read the first root, the second the other; the third is a lone record.
    const std::vector<DrawIndirectArgs> first = drawRecords(4);
    const std::vector<DrawIndirectArgs> second = drawRecords(4, 4);
    const std::vector<DrawIndirectArgs> third = drawRecords(1, 8);
    const Buffer firstArgs = kit.buffer(sizeof(DrawIndirectArgs) * 4, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(first)));
    const Buffer secondArgs = kit.buffer(sizeof(DrawIndirectArgs) * 4, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(second)));
    const Buffer thirdArgs = kit.buffer(sizeof(DrawIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(third)));
    const uint32_t four = test::withinIndirectLimit(kit.device, 4);
    // The root of the AbiFragment entry.
    struct FragmentRoot
    {
        uint32_t view;
        uint32_t sampler;
        uint32_t pad0;
        uint32_t pad1;
    };
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kFullRect, .label = "test.pass" });
    list.setPipeline(pipeline);
    list.setViewport(kFull);
    list.setScissor(kFullRect);
    const Addr firstRoot = list.pushRoot(FragmentRoot{ static_cast<uint32_t>(views[0]), static_cast<uint32_t>(sampler), 0, 0 });
    list.drawIndirect(kit.device.address(firstArgs), four);
    list.pushRoot(FragmentRoot{ static_cast<uint32_t>(views[1]), static_cast<uint32_t>(sampler), 0, 0 });
    list.drawIndirect(kit.device.address(secondArgs), four);
    list.setRoot(firstRoot);
    list.drawIndirect(kit.device.address(thirdArgs), 1);
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    Image expected(format);
    const auto add = [&expected](std::span<const DrawIndirectArgs> records, const std::array<float, 4>& value) {
        for (const DrawIndirectArgs& record : records)
        {
            expected.set(record.drawId, { value[0] + static_cast<float>(record.drawId), value[1], value[2], value[3] });
        }
    };
    add(std::span(first).first(four), values[0]);
    add(std::span(second).first(four), values[1]);
    add(third, values[0]);
    const std::string difference = differences(kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format), expected);
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("a direct draw after a counted draw reads the root recorded before it, not the one the counted draw read", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const ShaderLibrary oracle = loadLibrary(kit.device, "DrawOracle");
    const ShaderLibrary fragment = loadLibrary(kit.device, "AbiFragment");
    const Format format = Format::RGBA16Float;
    const std::array targets{ ColorTarget{ .format = format } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { oracle, "oracleVertexMain" }, .fragment = { fragment, "fragmentMain" }, .colors = targets, .label = "test.abiFragment" }
        ),
        "pipeline"
    );
    // Two one-texel views of distinct values, one per root.
    const std::array<std::array<float, 4>, 2> values{ std::array{ 0.25f, 0.5f, 0.75f, 1.0f }, std::array{ 0.5f, 0.25f, 0.125f, 1.0f } };
    std::array<ViewIndex, 2> views{};
    for (size_t i = 0; i < 2; ++i)
    {
        const std::array<uint16_t, 4> texel{ halfOf(values[i][0]), halfOf(values[i][1]), halfOf(values[i][2]), halfOf(values[i][3]) };
        const std::array data{ TextureData{ std::as_bytes(std::span(texel)), sizeof(texel), 0 } };
        const Texture sampled = test::requireCreated(
            kit.device.createTexture(TextureDesc{ .format = format, .extent = { 1, 1, 1 }, .usage = TextureUsage::Sampled, .label = "test.texel" }, data),
            "texel texture"
        );
        views[i] = test::requireCreated(kit.device.createView(sampled, {}), "texel view");
    }
    const SamplerIndex sampler = test::requireCreated(
        kit.device.createSampler(SamplerDesc{ .filter = SamplerFilter::Nearest, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge }),
        "sampler"
    );
    const Texture target = test::requireCreated(
        kit.device.createTexture(TextureDesc{ .format = format, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }),
        "target texture"
    );
    const std::vector<DrawIndirectArgs> first = drawRecords(4);
    const std::vector<DrawIndirectArgs> second = drawRecords(4, 4);
    const std::vector<DrawIndirectArgs> lone = drawRecords(1, 8);
    const std::vector<DrawIndirectArgs> counted = drawRecords(1, 9);
    const Buffer firstArgs = kit.buffer(sizeof(DrawIndirectArgs) * 4, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(first)));
    const Buffer secondArgs = kit.buffer(sizeof(DrawIndirectArgs) * 4, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(second)));
    const Buffer loneArgs = kit.buffer(sizeof(DrawIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(lone)));
    const Buffer countedArgs = kit.buffer(sizeof(DrawIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(counted)));
    const uint32_t four = test::withinIndirectLimit(kit.device, 4);
    const uint32_t one = 1;
    const Buffer oneCount = kit.buffer(sizeof(one), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&one, 1)));
    struct FragmentRoot
    {
        uint32_t view;
        uint32_t sampler;
        uint32_t pad0;
        uint32_t pad1;
    };
    const auto rootOf = [&](CommandList list, size_t i) {
        return list.pushRoot(FragmentRoot{ static_cast<uint32_t>(views[i]), static_cast<uint32_t>(sampler), 0, 0 });
    };
    // A direct draw moved `row` rows down lands on drawId 0's pixel of that row.
    const auto direct = [](CommandList list, uint32_t row) {
        list.setViewport(Viewport{ .y = static_cast<float>(row), .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
        list.draw(3);
        list.setViewport(kFull);
    };
    CommandList list = kit.list(QueueType::Graphics, "test.indirect");
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kFullRect, .label = "test.pass" });
    list.setPipeline(pipeline);
    list.setViewport(kFull);
    list.setScissor(kFullRect);
    // The first root, an execute whose commands bind it themselves, then the second root and the pass's first direct draw: it
    // must read the second root, though the execute ran before it. The first root again for a direct draw, a lone record read
    // with the second, and, after a split by an execute under the first, a direct draw that must write the first over the
    // lone draw's second.
    const Addr firstRoot = rootOf(list, 0);
    list.drawIndirect(kit.device.address(firstArgs), four);
    const Addr secondRoot = rootOf(list, 1);
    direct(list, 64);
    list.setRoot(firstRoot);
    direct(list, 65);
    list.setRoot(secondRoot);
    list.drawIndirect(kit.device.address(loneArgs), 1);
    list.setRoot(firstRoot);
    list.drawIndirect(kit.device.address(secondArgs), four);
    direct(list, 66);
    // A one-record draw with a count waits for the next encoder under the second root, which the first replaces before the
    // direct draw that opens it: the replay must write the second for the counted draw and the first for the direct one.
    list.setRoot(secondRoot);
    list.drawIndirect(kit.device.address(countedArgs), 1, test::countWhereSupported(kit.device, kit.device.address(oneCount)));
    list.setRoot(firstRoot);
    direct(list, 67);
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    Image expected(format);
    const auto add = [&expected](std::span<const DrawIndirectArgs> records, const std::array<float, 4>& value) {
        for (const DrawIndirectArgs& record : records)
        {
            expected.set(record.drawId, { value[0] + static_cast<float>(record.drawId), value[1], value[2], value[3] });
        }
    };
    add(std::span(first).first(four), values[0]);
    add(std::span(second).first(four), values[0]);
    add(lone, values[1]);
    add(counted, values[1]);
    expected.set(67 * kEdge, values[0]);
    expected.set(64 * kEdge, values[1]);
    expected.set(65 * kEdge, values[0]);
    expected.set(66 * kEdge, values[0]);
    const std::string difference = differences(kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format), expected);
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("counted draws in two passes of one list and in lists recorded on two threads", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    const Pipeline pipeline = oracle.pipeline(format);
    // Each pass draws its own drawIds into its own target, with a counted draw of each path.
    constexpr uint32_t kPasses = 3;
    std::array<Texture, kPasses> targets{};
    std::array<std::vector<DrawIndirectArgs>, kPasses> records;
    std::array<Buffer, kPasses> args{};
    std::array<Buffer, kPasses> lone{};
    std::array<std::vector<DrawIndirectArgs>, kPasses> loneRecords;
    for (uint32_t pass = 0; pass < kPasses; ++pass)
    {
        targets[pass] = oracle.target(format);
        records[pass] = drawRecords(32, 100 * pass);
        loneRecords[pass] = drawRecords(1, 100 * pass + 50);
        args[pass] = kit.buffer(sizeof(DrawIndirectArgs) * 32, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records[pass])));
        lone[pass] = kit.buffer(sizeof(DrawIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(loneRecords[pass])));
    }
    const uint32_t drawnPerPass = test::withinIndirectLimit(kit.device, 32);
    const auto record = [&](CommandList list, uint32_t pass) {
        Oracle::begin(list, targets[pass], pipeline);
        list.drawIndirect(kit.device.address(args[pass]), drawnPerPass);
        list.drawIndirect(kit.device.address(lone[pass]), 1);
        list.endRenderPass();
        test::transition(list, targets[pass], Layout::ColorAttachment, Layout::CopySrc);
    };
    CommandList twoPasses = kit.list(QueueType::Graphics, "test.twoPasses");
    CommandList threaded = kit.list(QueueType::Graphics, "test.threaded");
    std::thread worker([&] { record(threaded, 2); });
    record(twoPasses, 0);
    record(twoPasses, 1);
    worker.join();
    kit.run(std::array{ twoPasses, threaded });
    for (uint32_t pass = 0; pass < kPasses; ++pass)
    {
        CAPTURE(pass);
        Image expected = drawnImage(records[pass], drawnPerPass, Image(format));
        expected = drawnImage(loneRecords[pass], 1, expected);
        const std::string difference = differences(oracle.read(targets[pass], format), expected);
        INFO(difference);
        CHECK(difference.empty());
    }
}
