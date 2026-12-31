//----------------------------------------------------------------------------------------------------------------------
/// @file IndirectConformanceTests.cpp
/// @brief Observes counted draws on a GPU through the draw oracle: records, counts, drawIds, state, roots, passes and threads.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"
#include "Support/ScopeSpan.h"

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
        explicit Image(Format targetFormat, uint32_t targetHeight = kEdge) : format(targetFormat), texels(size_t{ kEdge } * targetHeight)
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
        std::vector<std::array<float, 4>> texels;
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

        Texture target(Format format, uint32_t height = kEdge) const
        {
            return test::requireCreated(
                kit.device.createTexture(
                    TextureDesc{ .type = TextureType::Tex2D,
                                 .format = format,
                                 .extent = { kEdge, height, 1 },
                                 .usage = TextureUsage::RenderTarget,
                                 .label = "test.target" }
                ),
                "texture"
            );
        }

        static void begin(CommandList list, Texture texture, Pipeline bound, const Rect2D& area = kFullRect)
        {
            test::transition(list, texture, Layout::Undefined, Layout::ColorAttachment);
            const std::array colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear } };
            list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = area, .label = "test.pass" });
            list.setPipeline(bound);
            list.setViewport(kFull);
            list.setScissor(area);
        }

        std::vector<std::byte> read(Texture texture, Format format, uint32_t height = kEdge) const
        {
            return kit.readTexture(texture, TextureRegion{ .extent = { kEdge, height, 1 } }, format);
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
    // The direct draw, moved 64 rows down, opens the render encoder; the state set on it stays in force across the
    // counted draws that follow, preserving the attachment contents, pipeline, blend constants, viewport and scissor.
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
    // with the second, and, after an execute under the first, a direct draw that must write the first over the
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

TEST_CASE("a counted draw or indexed draw between plain draws observes count, order and attachment contents", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireIndirectDrawCount(kit.device);
    const Oracle oracle(kit);
    // Two extra rows keep the plain draws' pixels outside rows 0 to 255 even when 65,536 records cover all of them.
    constexpr uint32_t kTallHeight = kEdge + 2;
    constexpr Rect2D kTallRect{ 0, 0, kEdge, kTallHeight };
    constexpr std::array<float, 4> kSolid{ 0.25f, 0.5f, 0.75f, 1.0f };
    constexpr std::array<int32_t, 3> kBaseVertices{ -6, 0, 21 };
    constexpr std::array<uint32_t, 3> kWanted{ 1u, 1024u, 65536u };
    constexpr std::array<CountKind, 4> kKinds{ CountKind::Zero, CountKind::Quarter, CountKind::Full, CountKind::Above };

    const auto makeIndexBuffer = [&](IndexType type) {
        std::vector<std::byte> indexBytes;
        for (uint32_t k = 0; k < 12; ++k)
        {
            const uint32_t value = k + 6;
            if (type == IndexType::UInt16)
            {
                const auto narrow = static_cast<uint16_t>(value);
                const auto* first = reinterpret_cast<const std::byte*>(&narrow);
                indexBytes.insert(indexBytes.end(), first, first + sizeof(narrow));
            }
            else
            {
                const auto* first = reinterpret_cast<const std::byte*>(&value);
                indexBytes.insert(indexBytes.end(), first, first + sizeof(value));
            }
        }
        return kit.buffer(indexBytes.size(), Memory::Gpu, BufferUsage::Index, indexBytes);
    };
    const Buffer indices16 = makeIndexBuffer(IndexType::UInt16);
    const Buffer indices32 = makeIndexBuffer(IndexType::UInt32);

    const std::array<Format, 2> formats{ Format::RGBA16Float, Format::R32Float };
    std::array<Pipeline, 2> oraclePipes{};
    std::array<Pipeline, 2> solidPipes{};
    std::array<Texture, 2> targets{};
    std::array<bool, 2> ready{};
    for (size_t f = 0; f < formats.size(); ++f)
    {
        oraclePipes[f] = oracle.pipeline(formats[f]);
        solidPipes[f] = oracle.pipeline(formats[f], {}, "solidFragmentMain");
        targets[f] = oracle.target(formats[f], kTallHeight);
    }

    for (const bool indexed : { false, true })
    {
        for (const uint32_t wanted : kWanted)
        {
            const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
            const Format format = formatFor(maxCount);
            const size_t f = format == Format::RGBA16Float ? 0u : 1u;
            // Use a non-zero drawId for a single-record draw so a dropped identifier cannot match the direct draw's zero.
            const uint32_t firstDrawId = maxCount == 1 ? 5u : 0u;
            const IndexType indexType = maxCount == 1024 ? IndexType::UInt16 : IndexType::UInt32;
            const Buffer indexBuffer = indexType == IndexType::UInt16 ? indices16 : indices32;
            const uint32_t plainBase = indexed ? 9u : 0u;

            std::vector<DrawIndirectArgs> plainDrawRecords;
            std::vector<DrawIndexedIndirectArgs> indexedRecords;
            Buffer args{};
            if (indexed)
            {
                indexedRecords.reserve(maxCount);
                for (uint32_t i = 0; i < maxCount; ++i)
                {
                    indexedRecords.push_back(
                        DrawIndexedIndirectArgs{ .drawId = firstDrawId + drawIdOf(i, maxCount),
                                                 .indexCount = 3,
                                                 .instanceCount = 1,
                                                 .firstIndex = 3 * (i % 4),
                                                 .baseVertex = kBaseVertices[i % 3],
                                                 .firstInstance = 1000 + i }
                    );
                }
                args = kit.buffer(
                    indexedRecords.size() * sizeof(DrawIndexedIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(indexedRecords))
                );
            }
            else
            {
                plainDrawRecords = drawRecords(maxCount, firstDrawId);
                args = kit.buffer(
                    plainDrawRecords.size() * sizeof(DrawIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(plainDrawRecords))
                );
            }

            const auto recordDrawId = [&](uint32_t i) { return indexed ? indexedRecords[i].drawId : plainDrawRecords[i].drawId; };
            const auto recordBase = [&](uint32_t i) { return indexed ? indexedRecords[i].firstIndex + 6 : 0u; };
            const auto plainDraw = [&](CommandList list) {
                if (indexed)
                {
                    list.drawIndexed(indexBuffer, indexType, 3, 1, 3, -6, 0);
                }
                else
                {
                    list.draw(3);
                }
            };

            for (const CountKind kind : kKinds)
            {
                const uint32_t count = countOf(kind, maxCount);
                const uint32_t drawn = std::min(count, maxCount);
                const Buffer countBuffer = oracle.count(count);
                CAPTURE(indexed, maxCount, nameOf(kind), count, drawn);

                CommandList list = kit.list(QueueType::Graphics, "test.betweenPlain");
                test::transition(list, targets[f], ready[f] ? Layout::CopySrc : Layout::Undefined, Layout::ColorAttachment);
                ready[f] = true;
                const std::array colors{ ColorAttachment{ .texture = targets[f], .load = LoadOp::Clear } };
                list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kTallRect, .label = "test.betweenPlain" });

                // Leading plain draw: one pixel outside rows 0 to 255 and one at pixel (0, 0) that a drawn record 0 overwrites.
                list.setPipeline(oraclePipes[f]);
                list.setViewport(Viewport{ .y = static_cast<float>(kEdge), .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
                list.setScissor(Rect2D{ 0, kEdge, kEdge, 1 });
                plainDraw(list);
                list.setPipeline(solidPipes[f]);
                list.setViewport(kFull);
                list.setScissor(kFullRect);
                plainDraw(list);

                // Counted draw with a non-null count buffer at every maxCount including 1.
                list.setPipeline(oraclePipes[f]);
                if (indexed)
                {
                    list.drawIndexedIndirect(indexBuffer, indexType, kit.device.address(args), maxCount, kit.device.address(countBuffer));
                }
                else
                {
                    list.drawIndirect(kit.device.address(args), maxCount, kit.device.address(countBuffer));
                }

                // Trailing plain draw: one pixel outside rows 0 to 255 with drawId 0, and one overwriting a drawn record.
                list.setViewport(Viewport{ .y = static_cast<float>(kEdge + 1), .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
                list.setScissor(Rect2D{ 0, kEdge + 1, kEdge, 1 });
                plainDraw(list);
                uint32_t overwriteId = 0;
                if (drawn >= 2 && recordDrawId(1) != 0)
                {
                    overwriteId = recordDrawId(1);
                    const uint32_t px = overwriteId % kEdge;
                    const uint32_t py = overwriteId / kEdge;
                    list.setPipeline(solidPipes[f]);
                    list.setViewport(
                        Viewport{
                            .x = static_cast<float>(px), .y = static_cast<float>(py), .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) }
                    );
                    list.setScissor(Rect2D{ px, py, 1, 1 });
                    plainDraw(list);
                }

                list.endRenderPass();
                test::transition(list, targets[f], Layout::ColorAttachment, Layout::CopySrc);
                kit.run(std::array{ list });

                Image expected(format, kTallHeight);
                expected.set(kEdge * kEdge, oracleValue(0, plainBase));
                expected.set(0, kSolid);
                for (uint32_t i = 0; i < drawn; ++i)
                {
                    expected.set(recordDrawId(i), oracleValue(recordDrawId(i), recordBase(i)));
                }
                expected.set(kEdge * (kEdge + 1), oracleValue(0, plainBase));
                if (overwriteId != 0)
                {
                    expected.set(overwriteId, kSolid);
                }
                const std::string difference = differences(oracle.read(targets[f], format, kTallHeight), expected);
                INFO(difference);
                CHECK(difference.empty());
                kit.nextFrame();
            }
        }
    }
}

TEST_CASE("consecutive counted draws after a plain draw observe their roots, scissor and a later plain draw", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const ShaderLibrary drawLibrary = loadLibrary(kit.device, "DrawOracle");
    const ShaderLibrary fragment = loadLibrary(kit.device, "AbiFragment");
    const Format format = Format::RGBA16Float;
    const std::array colorTargets{ ColorTarget{ .format = format } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { drawLibrary, "oracleVertexMain" }, .fragment = { fragment, "fragmentMain" }, .colors = colorTargets, .label = "test.abiFragment" }
        ),
        "pipeline"
    );
    const std::array<std::array<float, 4>, 4> values{
        std::array{ 0.25f, 0.5f, 0.75f, 1.0f },
        std::array{ 0.5f, 0.25f, 0.125f, 1.0f },
        std::array{ 0.75f, 0.125f, 0.5f, 1.0f },
        std::array{ 0.125f, 0.75f, 0.25f, 1.0f },
    };
    std::array<ViewIndex, 4> views{};
    for (size_t i = 0; i < values.size(); ++i)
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
    const uint32_t maxCount = test::withinIndirectLimit(kit.device, 8);
    const std::array<uint32_t, 4> counts{ std::min(6u, maxCount), std::min(6u, maxCount), std::min(5u, maxCount), std::min(3u, maxCount) };
    const std::array<uint32_t, 4> bases{ 0u, 10u, 20u, 30u };
    std::array<std::vector<DrawIndirectArgs>, 4> records{};
    std::array<Buffer, 4> args{};
    std::array<Buffer, 4> countBuffers{};
    for (size_t i = 0; i < 4; ++i)
    {
        records[i] = drawRecords(maxCount, bases[i]);
        args[i] = kit.buffer(sizeof(DrawIndirectArgs) * maxCount, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records[i])));
        countBuffers[i] = kit.buffer(sizeof(uint32_t), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&counts[i], 1)));
    }
    struct FragmentRoot
    {
        uint32_t view;
        uint32_t sampler;
        uint32_t pad0;
        uint32_t pad1;
    };
    const auto push = [&](CommandList list, size_t rootIndex) {
        list.pushRoot(FragmentRoot{ static_cast<uint32_t>(views[rootIndex]), static_cast<uint32_t>(sampler), 0, 0 });
    };
    const auto countAddr = [&](size_t i) { return test::countWhereSupported(kit.device, kit.device.address(countBuffers[i])); };
    const auto drawnOf = [&](size_t i) { return kit.device.capabilities().indirectDrawCount ? counts[i] : maxCount; };
    const Rect2D clipped{ 10, 0, std::max(1u, maxCount / 2), 1 };

    CommandList list = kit.list(QueueType::Graphics, "test.consecutive");
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kFullRect, .label = "test.consecutive" });
    list.setPipeline(pipeline);
    list.setScissor(kFullRect);
    push(list, 0);
    list.setViewport(Viewport{ .y = 64.0f, .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
    list.draw(3);
    list.setViewport(kFull);
    push(list, 1);
    list.drawIndirect(kit.device.address(args[0]), maxCount, countAddr(0));
    push(list, 2);
    list.setScissor(clipped);
    list.drawIndirect(kit.device.address(args[1]), maxCount, countAddr(1));
    list.setScissor(kFullRect);
    push(list, 3);
    list.drawIndirect(kit.device.address(args[2]), maxCount, countAddr(2));
    push(list, 0);
    list.setViewport(Viewport{ .y = 65.0f, .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
    list.draw(3);
    list.setViewport(kFull);
    push(list, 2);
    list.drawIndirect(kit.device.address(args[3]), maxCount, countAddr(3));
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    Image expected(format);
    expected.set(64 * kEdge, values[0]);
    expected.set(65 * kEdge, values[0]);
    const auto apply = [&](size_t i, size_t rootIndex, const Rect2D& scissor) {
        for (const DrawIndirectArgs& record : std::span(records[i]).first(drawnOf(i)))
        {
            const uint32_t x = record.drawId % kEdge;
            const uint32_t y = record.drawId / kEdge;
            if (x >= scissor.x && x < scissor.x + scissor.width && y >= scissor.y && y < scissor.y + scissor.height)
            {
                const std::array<float, 4>& v = values[rootIndex];
                expected.set(record.drawId, { v[0] + static_cast<float>(record.drawId), v[1], v[2], v[3] });
            }
        }
    };
    apply(0, 1, kFullRect);
    apply(1, 2, clipped);
    apply(2, 3, kFullRect);
    apply(3, 2, kFullRect);
    const std::string difference = differences(kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format), expected);
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("a multisampled pass with depth and resolve preserves depth and resolves counted draws after a plain draw", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Format format = Format::RGBA16Float;
    const FormatCapabilities colorCaps = kit.device.formatCapabilities(format);
    const FormatCapabilities depthCaps = kit.device.formatCapabilities(Format::D32Float);
    if ((colorCaps.sampleCounts & 4u) == 0 || !colorCaps.resolve || (depthCaps.sampleCounts & 4u) == 0)
    {
        SKIP("the device does not support 4x multisampling with D32Float depth and RGBA16Float resolve");
    }
    const Oracle oracle(kit);
    const std::array colorTargets{ ColorTarget{ .format = format } };
    constexpr BlendState kConstantBlend{
        .enable = true, .srcColor = BlendFactor::Constant, .dstColor = BlendFactor::Zero, .srcAlpha = BlendFactor::Constant, .dstAlpha = BlendFactor::Zero
    };
    const std::array probeTargets{ ColorTarget{ .format = format, .blend = kConstantBlend } };
    const Pipeline depthWriter = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { oracle.library, "fullscreenVertexMain" },
                                  .fragment = { oracle.library, "solidFragmentMain" },
                                  .depthStencil = { .depthTest = true, .depthWrite = true, .depthCompare = CompareOp::Always },
                                  .colors = colorTargets,
                                  .depthFormat = Format::D32Float,
                                  .samples = 4,
                                  .label = "test.msaaDepthWriter" }
        ),
        "depth writer pipeline"
    );
    const Pipeline oracleDepth = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { oracle.library, "oracleVertexMain" },
                                  .fragment = { oracle.library, "oracleFragmentMain" },
                                  .depthStencil = { .depthTest = true, .depthWrite = true, .depthCompare = CompareOp::Greater },
                                  .colors = colorTargets,
                                  .depthFormat = Format::D32Float,
                                  .samples = 4,
                                  .label = "test.msaaOracleDepth" }
        ),
        "oracle depth pipeline"
    );
    const Pipeline depthProbe = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { oracle.library, "fullscreenVertexMain" },
                                  .fragment = { oracle.library, "solidFragmentMain" },
                                  .depthStencil = { .depthTest = true, .depthWrite = false, .depthCompare = CompareOp::Greater },
                                  .colors = probeTargets,
                                  .depthFormat = Format::D32Float,
                                  .samples = 4,
                                  .label = "test.msaaDepthProbe" }
        ),
        "depth probe pipeline"
    );
    const Texture colorMsaa = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = format, .extent = { kEdge, kEdge, 1 }, .samples = 4, .usage = TextureUsage::RenderTarget, .label = "test.colorMsaa" }
        ),
        "multisample color texture"
    );
    const Texture resolve = oracle.target(format);
    const Texture depthMsaa = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{
                .format = Format::D32Float, .extent = { kEdge, kEdge, 1 }, .samples = 4, .usage = TextureUsage::DepthStencil, .label = "test.depthMsaa" }
        ),
        "multisample depth texture"
    );
    // Scale the oracle by 4x and space drawIds by 2 cells so each triangle covers all 4 samples of (8*p+1, 1), (8*p+2, 1)
    // and (8*p+1, 2) with no overlap between neighbours.
    constexpr uint32_t kCells = 32;
    const uint32_t maxCount = test::withinIndirectLimit(kit.device, kCells);
    const uint32_t count = std::min(20u, maxCount);
    const uint32_t drawn = kit.device.capabilities().indirectDrawCount ? count : maxCount;
    std::vector<DrawIndirectArgs> records;
    records.reserve(maxCount);
    for (uint32_t i = 0; i < maxCount; ++i)
    {
        records.push_back(DrawIndirectArgs{ .drawId = 2u * drawIdOf(i, maxCount), .vertexCount = 3, .instanceCount = 1, .firstInstance = i });
    }
    const Buffer args = kit.buffer(sizeof(DrawIndirectArgs) * maxCount, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records)));
    const Buffer countBuffer = oracle.count(count);

    constexpr std::array<float, 4> kSolid{ 0.25f, 0.5f, 0.75f, 1.0f };
    constexpr std::array<float, 4> kProbe{ 0.5f, 0.5f, 0.75f, 1.0f };
    CommandList list = kit.list(QueueType::Graphics, "test.msaaDepthResolve");
    test::transition(list, colorMsaa, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, resolve, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, depthMsaa, Layout::Undefined, Layout::DepthStencilWrite);
    const std::array colors{ ColorAttachment{ .texture = colorMsaa, .load = LoadOp::Clear, .store = StoreOp::DontCare, .resolve = resolve } };
    const DepthAttachment depth{ .texture = depthMsaa, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clearDepth = 0.0f };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .depth = depth, .area = kFullRect, .label = "test.msaaDepthResolve" });

    // fullscreenVertexMain has clip z 0.5, so minDepth 0.5..1.0 writes depth 0.75 on the left half.
    list.setPipeline(depthWriter);
    list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge), .minDepth = 0.5f, .maxDepth = 1.0f });
    list.setScissor(Rect2D{ 0, 0, kEdge / 2, kEdge });
    list.draw(3);

    // oracleVertexMain has clip z 0.0, so minDepth 0.5..1.0 tests depth 0.5: rejected on the left half, passing on the right.
    list.setPipeline(oracleDepth);
    list.setViewport(Viewport{ .width = 1024.0f, .height = 1024.0f, .minDepth = 0.5f, .maxDepth = 1.0f });
    list.setScissor(kFullRect);
    list.drawIndirect(kit.device.address(args), maxCount, test::countWhereSupported(kit.device, kit.device.address(countBuffer)));

    // Trailing plain draw at (128, 32) with drawId 0 and depth 0.5, then a probe at depth 0.4 to verify both plain and counted depth.
    list.setViewport(Viewport{ .x = 128.0f, .y = 32.0f, .width = 1024.0f, .height = 1024.0f, .minDepth = 0.5f, .maxDepth = 1.0f });
    list.setScissor(Rect2D{ 128, 32, 128, 32 });
    list.draw(3);
    list.setPipeline(depthProbe);
    list.setBlendConstants(2.0f, 1.0f, 1.0f, 1.0f);
    list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge), .minDepth = 0.0f, .maxDepth = 0.8f });
    list.setScissor(kFullRect);
    list.draw(3);
    list.endRenderPass();
    test::transition(list, resolve, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    const std::vector<std::byte> actual = oracle.read(resolve, format);
    REQUIRE(actual.size() == size_t{ kEdge } * kEdge * 8);
    const auto packHalf4 = [](const std::array<float, 4>& v) { return std::array<uint16_t, 4>{ halfOf(v[0]), halfOf(v[1]), halfOf(v[2]), halfOf(v[3]) }; };
    std::array<bool, kCells> cellDrawn{};
    for (uint32_t i = 0; i < drawn; ++i)
    {
        cellDrawn[records[i].drawId / 2u] = true;
    }
    const auto checkPixel = [&](uint32_t x, uint32_t y, const std::array<float, 4>& expected, std::string& diff, uint32_t& found) {
        const std::array<uint16_t, 4> want = packHalf4(expected);
        std::array<uint16_t, 4> got{};
        std::memcpy(got.data(), actual.data() + (size_t{ y } * kEdge + x) * sizeof(got), sizeof(got));
        if (got != want && ++found <= 8)
        {
            diff += std::format(
                "({}, {}): {:04x} {:04x} {:04x} {:04x}, expected {:04x} {:04x} {:04x} {:04x}\n",
                x,
                y,
                got[0],
                got[1],
                got[2],
                got[3],
                want[0],
                want[1],
                want[2],
                want[3]
            );
        }
    };
    const auto isFullyCovered = [](uint32_t lx, uint32_t ly) { return (lx == 1 && ly == 1) || (lx == 2 && ly == 1) || (lx == 1 && ly == 2); };

    std::string diff;
    uint32_t found = 0;
    for (uint32_t y = 0; y < kEdge; ++y)
    {
        for (uint32_t x = 0; x < kEdge; ++x)
        {
            if (x < kEdge / 2)
            {
                checkPixel(x, y, kSolid, diff, found);
                continue;
            }
            if (y < 6)
            {
                const uint32_t p = x / 8;
                const uint32_t lx = x % 8;
                if (lx >= 6)
                {
                    checkPixel(x, y, kProbe, diff, found);
                }
                else if (isFullyCovered(lx, y))
                {
                    checkPixel(x, y, cellDrawn[p] ? oracleValue(2u * p) : kProbe, diff, found);
                }
                continue;
            }
            if (x >= 128 && x < 134 && y >= 32 && y < 38)
            {
                if (isFullyCovered(x - 128, y - 32))
                {
                    checkPixel(x, y, oracleValue(0), diff, found);
                }
                continue;
            }
            checkPixel(x, y, kProbe, diff, found);
        }
    }
    if (found > 0)
    {
        diff += std::format("{} texels differ", found);
    }
    INFO(diff);
    CHECK(diff.empty());
}

TEST_CASE("two counted draws after a plain draw with a scope opened between them draw their records", "[conformance]")
{
    test::requireGpu();
    const bool timed = GENERATE(false, true);
    CAPTURE(timed);
    if (timed)
    {
        test::requireScopeTimings();
    }
    test::GpuKit kit(2, timed, false, true);
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    const Pipeline pipeline = oracle.pipeline(format);
    const Texture target = oracle.target(format);
    const uint32_t maxCount = test::withinIndirectLimit(kit.device, 16);
    const uint32_t firstCount = std::min(10u, maxCount);
    const uint32_t secondCount = std::min(9u, maxCount);
    const std::vector<DrawIndirectArgs> first = drawRecords(maxCount, 0);
    const std::vector<DrawIndirectArgs> second = drawRecords(maxCount, 32);
    const Buffer firstArgs = kit.buffer(sizeof(DrawIndirectArgs) * maxCount, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(first)));
    const Buffer secondArgs = kit.buffer(sizeof(DrawIndirectArgs) * maxCount, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(second)));
    const Buffer firstCountBuf = oracle.count(firstCount);
    const Buffer secondCountBuf = oracle.count(secondCount);

    CommandList list = kit.list(QueueType::Graphics, "test.scopedCounted");
    Oracle::begin(list, target, pipeline);
    list.setViewport(Viewport{ .y = 64.0f, .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
    list.draw(3);
    list.setViewport(kFull);
    list.drawIndirect(kit.device.address(firstArgs), maxCount, test::countWhereSupported(kit.device, kit.device.address(firstCountBuf)));
    list.beginScope("test.betweenCounted");
    list.drawIndirect(kit.device.address(secondArgs), maxCount, test::countWhereSupported(kit.device, kit.device.address(secondCountBuf)));
    list.endScope();
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    const uint32_t drawnFirst = kit.device.capabilities().indirectDrawCount ? firstCount : maxCount;
    const uint32_t drawnSecond = kit.device.capabilities().indirectDrawCount ? secondCount : maxCount;
    Image expected(format);
    expected.set(64 * kEdge, oracleValue(0));
    expected = drawnImage(first, drawnFirst, expected);
    expected = drawnImage(second, drawnSecond, expected);
    const std::string difference = differences(oracle.read(target, format), expected);
    INFO(difference);
    CHECK(difference.empty());

    if (timed)
    {
        kit.nextFrame();
        kit.nextFrame();
        const std::span<const ScopeTiming> timings = kit.device.scopeTimings();
        const auto found = std::ranges::find_if(timings, [](const ScopeTiming& timing) { return timing.label == "test.betweenCounted"; });
        const auto pass = std::ranges::find_if(timings, [](const ScopeTiming& timing) { return timing.label == "test.pass"; });
        REQUIRE(found != timings.end());
        REQUIRE(pass != timings.end());
        // The pass reports a time; the scope inside it reports one within the pass's or, left untimed, zero in both fields.
        test::checkPassTimed(*pass);
        test::checkScopeInPass(*found, *pass);
    }
}

TEST_CASE("consecutive mixed counted draws after a plain draw observe state changes between them", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireIndirectDrawCount(kit.device);
    const bool hasMesh = kit.device.capabilities().meshTasksIndirect;
    const ShaderLibrary drawLibrary = loadLibrary(kit.device, "DrawOracle");
    const ShaderLibrary fragment = loadLibrary(kit.device, "AbiFragment");
    const Format format = Format::RGBA16Float;
    const std::array colorTargets{ ColorTarget{ .format = format } };
    constexpr StencilFaceState kReplace{ .pass = StencilOp::Replace, .compare = CompareOp::Always };
    constexpr StencilFaceState kEqual{ .pass = StencilOp::Keep, .compare = CompareOp::Equal };
    constexpr BlendState kConstantBlend{
        .enable = true, .srcColor = BlendFactor::Constant, .dstColor = BlendFactor::Zero, .srcAlpha = BlendFactor::Constant, .dstAlpha = BlendFactor::Zero
    };
    const std::array blendTargets{ ColorTarget{ .format = format, .blend = kConstantBlend } };
    const Pipeline stencilWrite = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { drawLibrary, "oracleVertexMain" },
                                  .fragment = { fragment, "fragmentMain" },
                                  .depthStencil = { .stencilTest = true, .front = kReplace, .back = kReplace },
                                  .colors = colorTargets,
                                  .depthFormat = Format::D32FloatS8,
                                  .label = "test.mixedStencilWrite" }
        ),
        "stencil write pipeline"
    );
    const Pipeline stencilEqual = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { drawLibrary, "oracleVertexMain" },
                                  .fragment = { fragment, "fragmentMain" },
                                  .depthStencil = { .stencilTest = true, .front = kEqual, .back = kEqual },
                                  .colors = colorTargets,
                                  .depthFormat = Format::D32FloatS8,
                                  .label = "test.mixedStencilEqual" }
        ),
        "stencil equal pipeline"
    );
    const Pipeline solidStencil = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { drawLibrary, "fullscreenVertexMain" },
                                  .fragment = { drawLibrary, "solidFragmentMain" },
                                  .depthStencil = { .stencilTest = true, .front = kReplace, .back = kReplace },
                                  .colors = colorTargets,
                                  .depthFormat = Format::D32FloatS8,
                                  .label = "test.mixedSolidStencil" }
        ),
        "solid stencil pipeline"
    );
    const Pipeline blendConst = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { drawLibrary, "fullscreenVertexMain" },
                                  .fragment = { drawLibrary, "solidFragmentMain" },
                                  .colors = blendTargets,
                                  .depthFormat = Format::D32FloatS8,
                                  .label = "test.mixedBlendConst" }
        ),
        "blend constant pipeline"
    );
    Pipeline meshPipe;
    if (hasMesh)
    {
        const ShaderLibrary meshLibrary = loadLibrary(kit.device, "MeshOracle");
        meshPipe = test::requireCreated(
            kit.device.createPipeline(
                GraphicsPipelineDesc{ .task = { meshLibrary, "oracleTaskMain" },
                                      .mesh = { meshLibrary, "oracleMeshMain" },
                                      .fragment = { meshLibrary, "meshFragmentMain" },
                                      .colors = colorTargets,
                                      .depthFormat = Format::D32FloatS8,
                                      .label = "test.mixedMesh" }
            ),
            "mesh pipeline"
        );
    }

    const std::array<std::array<float, 4>, 3> values{
        std::array{ 0.25f, 0.5f, 0.75f, 1.0f },
        std::array{ 0.5f, 0.25f, 0.125f, 1.0f },
        std::array{ 0.75f, 0.125f, 0.5f, 1.0f },
    };
    std::array<ViewIndex, 3> views{};
    for (size_t i = 0; i < values.size(); ++i)
    {
        const std::array<uint16_t, 4> texel{ halfOf(values[i][0]), halfOf(values[i][1]), halfOf(values[i][2]), halfOf(values[i][3]) };
        const std::array data{ TextureData{ std::as_bytes(std::span(texel)), sizeof(texel), 0 } };
        const Texture sampled = test::requireCreated(
            kit.device.createTexture(TextureDesc{ .format = format, .extent = { 1, 1, 1 }, .usage = TextureUsage::Sampled, .label = "test.mixedTexel" }, data),
            "texel texture"
        );
        views[i] = test::requireCreated(kit.device.createView(sampled, {}), "texel view");
    }
    const SamplerIndex sampler = test::requireCreated(
        kit.device.createSampler(SamplerDesc{ .filter = SamplerFilter::Nearest, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge }),
        "sampler"
    );
    const Texture target = test::requireCreated(
        kit.device.createTexture(TextureDesc{ .format = format, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.mixed" }),
        "target texture"
    );
    const Texture depthStencil = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::D32FloatS8, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::DepthStencil, .label = "test.mixedDepth" }
        ),
        "depth-stencil texture"
    );

    const std::array<uint16_t, 3> idx16{ 0, 1, 2 };
    const std::array<uint32_t, 3> idx32{ 0, 1, 2 };
    const Buffer indices16 = kit.buffer(sizeof(idx16), Memory::Gpu, BufferUsage::Index, std::as_bytes(std::span(idx16)));
    const Buffer indices32 = kit.buffer(sizeof(idx32), Memory::Gpu, BufferUsage::Index, std::as_bytes(std::span(idx32)));

    const auto makeDrawRecords = [](uint32_t firstId, uint32_t n) { return drawRecords(n, firstId); };
    const auto makeIndexedRecords = [](uint32_t firstId, uint32_t n) {
        std::vector<DrawIndexedIndirectArgs> recs;
        for (uint32_t i = 0; i < n; ++i)
        {
            recs.push_back(DrawIndexedIndirectArgs{ .drawId = firstId + i, .indexCount = 3, .instanceCount = 1 });
        }
        return recs;
    };
    const auto makeMeshRecords = [](uint32_t firstId, uint32_t n) {
        std::vector<DrawMeshTasksIndirectArgs> recs;
        for (uint32_t i = 0; i < n; ++i)
        {
            recs.push_back(DrawMeshTasksIndirectArgs{ .drawId = firstId + i, .x = 1, .y = 1, .z = 1 });
        }
        return recs;
    };
    const auto makeCountBuf = [&](uint32_t value) {
        return kit.buffer(sizeof(value), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&value, 1)));
    };

    const uint32_t maxIdx = test::withinIndirectLimit(kit.device, 16);
    const uint32_t maxClip = test::withinIndirectLimit(kit.device, 8);
    const uint32_t maxTail = test::withinIndirectLimit(kit.device, 4);
    const uint32_t maxMesh = test::withinIndirectLimit(kit.device, 8);
    const uint32_t idxCount = std::min(10u, maxIdx);
    const uint32_t clipCount = std::min(6u, maxClip);
    const uint32_t tailCount = std::min(3u, maxTail);
    const uint32_t meshCount = std::min(5u, maxMesh);
    CAPTURE(maxIdx, maxClip, maxTail, maxMesh);

    const std::vector<DrawIndirectArgs> drawOneRecs = makeDrawRecords(1, 1);
    const std::vector<DrawIndexedIndirectArgs> idxManyRecs = makeIndexedRecords(20, maxIdx);
    const std::vector<DrawIndirectArgs> drawClipRecs = makeDrawRecords(40, maxClip);
    const std::vector<DrawIndexedIndirectArgs> idxBlendRecs = makeIndexedRecords(0, 1);
    const std::vector<DrawIndirectArgs> drawTailRecs = makeDrawRecords(140, maxTail);
    const Buffer drawOne = kit.buffer(drawOneRecs.size() * sizeof(DrawIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(drawOneRecs)));
    const Buffer idxMany =
        kit.buffer(idxManyRecs.size() * sizeof(DrawIndexedIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(idxManyRecs)));
    const Buffer drawClip =
        kit.buffer(drawClipRecs.size() * sizeof(DrawIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(drawClipRecs)));
    const Buffer idxBlend =
        kit.buffer(idxBlendRecs.size() * sizeof(DrawIndexedIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(idxBlendRecs)));
    const Buffer drawTail =
        kit.buffer(drawTailRecs.size() * sizeof(DrawIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(drawTailRecs)));
    const Buffer count1 = makeCountBuf(1);
    const Buffer countTail = makeCountBuf(tailCount);
    const Buffer countClip = makeCountBuf(clipCount);
    const Buffer countIdx = makeCountBuf(idxCount);
    std::vector<DrawMeshTasksIndirectArgs> meshOneRecs;
    std::vector<DrawMeshTasksIndirectArgs> meshManyRecs;
    Buffer meshOne{};
    Buffer meshMany{};
    const Buffer countMesh = makeCountBuf(meshCount);
    if (hasMesh)
    {
        meshOneRecs = makeMeshRecords(100, 1);
        meshManyRecs = makeMeshRecords(110, maxMesh);
        meshOne = kit.buffer(meshOneRecs.size() * sizeof(DrawMeshTasksIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(meshOneRecs)));
        meshMany =
            kit.buffer(meshManyRecs.size() * sizeof(DrawMeshTasksIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(meshManyRecs)));
    }

    struct FragmentRoot
    {
        uint32_t view;
        uint32_t sampler;
        uint32_t pad0;
        uint32_t pad1;
    };
    const auto push = [&](CommandList list, size_t rootIndex) {
        list.pushRoot(FragmentRoot{ static_cast<uint32_t>(views[rootIndex]), static_cast<uint32_t>(sampler), 0, 0 });
    };

    CommandList list = kit.list(QueueType::Graphics, "test.mixedCounted");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, depthStencil, Layout::Undefined, Layout::DepthStencilWrite);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    const DepthAttachment depth{
        .texture = depthStencil, .load = LoadOp::Clear, .store = StoreOp::DontCare, .stencilLoad = LoadOp::Clear, .stencilStore = StoreOp::DontCare
    };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .depth = depth, .area = kFullRect, .label = "test.mixedCounted" });

    // Opening plain draws: cell (0, 128) with root 0 and stencil reference 7 over [20..25, 0].
    list.setPipeline(stencilWrite);
    list.setStencilReference(5);
    push(list, 0);
    list.setViewport(Viewport{ .y = 128.0f, .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
    list.setScissor(Rect2D{ 0, 128, kEdge, 1 });
    list.draw(3);
    list.setPipeline(solidStencil);
    list.setStencilReference(7);
    list.setViewport(kFull);
    list.setScissor(Rect2D{ 20, 0, 6, 1 });
    list.draw(3);

    // Consecutive counted draws of mixed kinds with viewport, scissor, root, pipeline, stencil reference and blend changes.
    list.setPipeline(stencilWrite);
    list.setStencilReference(5);
    push(list, 1);
    list.setViewport(Viewport{ .y = 10.0f, .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
    list.setScissor(kFullRect);
    list.drawIndirect(kit.device.address(drawOne), 1, kit.device.address(count1));

    list.setPipeline(stencilEqual);
    list.setStencilReference(7);
    push(list, 2);
    list.setViewport(kFull);
    list.drawIndexedIndirect(indices16, IndexType::UInt16, kit.device.address(idxMany), maxIdx, kit.device.address(countIdx));

    list.setPipeline(stencilWrite);
    list.setStencilReference(5);
    push(list, 0);
    list.setScissor(Rect2D{ 40, 0, 3, 1 });
    list.drawIndirect(kit.device.address(drawClip), maxClip, kit.device.address(countClip));

    list.setPipeline(blendConst);
    list.setBlendConstants(2.0f, 1.0f, 1.0f, 1.0f);
    list.setScissor(Rect2D{ 50, 200, 4, 2 });
    list.drawIndexedIndirect(indices32, IndexType::UInt32, kit.device.address(idxBlend), 1, kit.device.address(count1));

    if (hasMesh)
    {
        list.setPipeline(meshPipe);
        list.setScissor(kFullRect);
        list.drawMeshTasksIndirect(kit.device.address(meshOne), 1, kit.device.address(count1));
        list.drawMeshTasksIndirect(kit.device.address(meshMany), maxMesh, kit.device.address(countMesh));
    }

    list.setPipeline(stencilWrite);
    list.setStencilReference(3);
    push(list, 1);
    list.setScissor(kFullRect);
    list.drawIndirect(kit.device.address(drawTail), maxTail, kit.device.address(countTail));
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    const auto rootColor = [&](size_t rootIndex, uint32_t drawId) {
        const std::array<float, 4>& v = values[rootIndex];
        return std::array<float, 4>{ v[0] + static_cast<float>(drawId), v[1], v[2], v[3] };
    };
    Image expected(format);
    expected.set(128 * kEdge, rootColor(0, 0));
    expected.set(10 * kEdge + drawOneRecs[0].drawId, rootColor(1, drawOneRecs[0].drawId));
    for (uint32_t i = 0; i < idxCount; ++i)
    {
        const uint32_t id = idxManyRecs[i].drawId;
        if (id >= 20 && id < 26)
        {
            expected.set(id, rootColor(2, id));
        }
    }
    for (uint32_t i = 0; i < clipCount; ++i)
    {
        const uint32_t id = drawClipRecs[i].drawId;
        if (id >= 40 && id < 43)
        {
            expected.set(id, rootColor(0, id));
        }
    }
    for (uint32_t y = 200; y < 202; ++y)
    {
        for (uint32_t x = 50; x < 54; ++x)
        {
            expected.set(y * kEdge + x, { 0.5f, 0.5f, 0.75f, 1.0f });
        }
    }
    if (hasMesh)
    {
        expected.set(meshOneRecs[0].drawId, { static_cast<float>(meshOneRecs[0].drawId + 1), 1.0f, 0.0f, 1.0f });
        for (uint32_t i = 0; i < meshCount; ++i)
        {
            const uint32_t id = meshManyRecs[i].drawId;
            expected.set(id, { static_cast<float>(id + 1), 1.0f, 0.0f, 1.0f });
        }
    }
    for (uint32_t i = 0; i < tailCount; ++i)
    {
        const uint32_t id = drawTailRecs[i].drawId;
        expected.set(id, rootColor(1, id));
    }
    const std::string difference = differences(kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format), expected);
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("alternating plain and counted draws preserve order at maxCount 1 and 64", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireIndirectDrawCount(kit.device);
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    const Pipeline oraclePipe = oracle.pipeline(format);
    const Pipeline solidPipe = oracle.pipeline(format, {}, "solidFragmentMain");
    const Texture target = oracle.target(format);
    constexpr std::array<float, 4> kSolid{ 0.25f, 0.5f, 0.75f, 1.0f };
    bool ready = false;

    for (const uint32_t wanted : { 1u, 64u })
    {
        const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
        const uint32_t firstCount = maxCount == 1 ? 1u : std::min(20u, maxCount);
        const uint32_t secondCount = maxCount == 1 ? 1u : std::min(35u, maxCount);
        const std::vector<DrawIndirectArgs> firstRecs = drawRecords(maxCount, 10);
        const std::vector<DrawIndirectArgs> secondRecs = drawRecords(maxCount, 100);
        const uint32_t firstId = firstRecs[0].drawId;
        const uint32_t secondId = secondRecs[0].drawId;
        const Buffer firstArgs = kit.buffer(sizeof(DrawIndirectArgs) * maxCount, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(firstRecs)));
        const Buffer secondArgs = kit.buffer(sizeof(DrawIndirectArgs) * maxCount, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(secondRecs)));
        const Buffer firstCountBuf = oracle.count(firstCount);
        const Buffer secondCountBuf = oracle.count(secondCount);
        CAPTURE(maxCount, firstId, secondId);

        CommandList list = kit.list(QueueType::Graphics, "test.alternating");
        test::transition(list, target, ready ? Layout::CopySrc : Layout::Undefined, Layout::ColorAttachment);
        ready = true;
        const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kFullRect, .label = "test.alternating" });

        // oracleVertexMain covers pixel (0, 0) of the viewport for a direct draw, so move the viewport to the target cell.
        const auto drawSolidAt = [&](uint32_t cell) {
            const uint32_t px = cell % kEdge;
            const uint32_t py = cell / kEdge;
            list.setPipeline(solidPipe);
            list.setViewport(
                Viewport{ .x = static_cast<float>(px), .y = static_cast<float>(py), .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) }
            );
            list.setScissor(Rect2D{ px, py, 1, 1 });
            list.draw(3);
        };

        // Plain 1 covers firstId, which counted 1 overwrites.
        drawSolidAt(firstId);

        // Counted 1.
        list.setPipeline(oraclePipe);
        list.setViewport(kFull);
        list.setScissor(kFullRect);
        list.drawIndirect(kit.device.address(firstArgs), maxCount, kit.device.address(firstCountBuf));

        // Plain 2 overwrites firstId back to solid (plain after counted wins) and writes solid at secondId.
        drawSolidAt(firstId);
        drawSolidAt(secondId);

        // Counted 2 overwrites secondId (counted after plain wins) and writes its records.
        list.setPipeline(oraclePipe);
        list.setViewport(kFull);
        list.setScissor(kFullRect);
        list.drawIndirect(kit.device.address(secondArgs), maxCount, kit.device.address(secondCountBuf));

        // Plain 3 writes drawId 0 at (0, 200) and, when drawn, overwrites secondRecs[1].drawId without touching secondId.
        list.setViewport(Viewport{ .y = 200.0f, .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
        list.setScissor(Rect2D{ 0, 200, 1, 1 });
        list.draw(3);
        if (secondCount >= 2)
        {
            drawSolidAt(secondRecs[1].drawId);
        }

        list.endRenderPass();
        test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
        kit.run(std::array{ list });

        Image expected(format);
        for (uint32_t i = 0; i < firstCount; ++i)
        {
            expected.set(firstRecs[i].drawId, oracleValue(firstRecs[i].drawId));
        }
        expected.set(firstId, kSolid);
        expected.set(secondId, kSolid);
        for (uint32_t i = 0; i < secondCount; ++i)
        {
            expected.set(secondRecs[i].drawId, oracleValue(secondRecs[i].drawId));
        }
        expected.set(200 * kEdge, oracleValue(0));
        if (secondCount >= 2)
        {
            expected.set(secondRecs[1].drawId, kSolid);
        }
        const std::string difference = differences(oracle.read(target, format), expected);
        INFO(difference);
        CHECK(difference.empty());
        kit.nextFrame();
    }
}

TEST_CASE("two consecutive queued counted draws preserve replay order at a shared pixel", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireIndirectDrawCount(kit.device);
    const ShaderLibrary drawLibrary = loadLibrary(kit.device, "DrawOracle");
    const ShaderLibrary fragment = loadLibrary(kit.device, "AbiFragment");
    const Format format = Format::RGBA16Float;
    const std::array colorTargets{ ColorTarget{ .format = format } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { drawLibrary, "oracleVertexMain" }, .fragment = { fragment, "fragmentMain" }, .colors = colorTargets, .label = "test.order" }
        ),
        "pipeline"
    );
    const std::array<std::array<float, 4>, 3> values{
        std::array{ 0.25f, 0.5f, 0.75f, 1.0f },
        std::array{ 0.5f, 0.25f, 0.125f, 1.0f },
        std::array{ 0.75f, 0.125f, 0.5f, 1.0f },
    };
    std::array<ViewIndex, 3> views{};
    for (size_t i = 0; i < values.size(); ++i)
    {
        const std::array<uint16_t, 4> texel{ halfOf(values[i][0]), halfOf(values[i][1]), halfOf(values[i][2]), halfOf(values[i][3]) };
        const std::array data{ TextureData{ std::as_bytes(std::span(texel)), sizeof(texel), 0 } };
        const Texture sampled = test::requireCreated(
            kit.device.createTexture(TextureDesc{ .format = format, .extent = { 1, 1, 1 }, .usage = TextureUsage::Sampled, .label = "test.orderTexel" }, data),
            "texel texture"
        );
        views[i] = test::requireCreated(kit.device.createView(sampled, {}), "texel view");
    }
    const SamplerIndex sampler = test::requireCreated(
        kit.device.createSampler(SamplerDesc{ .filter = SamplerFilter::Nearest, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge }),
        "sampler"
    );
    const Texture target = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = format, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.orderTarget" }
        ),
        "target texture"
    );
    struct FragmentRoot
    {
        uint32_t view;
        uint32_t sampler;
        uint32_t pad0;
        uint32_t pad1;
    };
    const auto push = [&](CommandList list, size_t rootIndex) {
        list.pushRoot(FragmentRoot{ static_cast<uint32_t>(views[rootIndex]), static_cast<uint32_t>(sampler), 0, 0 });
    };
    const auto rootColor = [&](size_t rootIndex, uint32_t drawId) {
        const std::array<float, 4>& v = values[rootIndex];
        return std::array<float, 4>{ v[0] + static_cast<float>(drawId), v[1], v[2], v[3] };
    };
    bool ready = false;
    for (const uint32_t wanted : { 1u, 8u })
    {
        const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
        const uint32_t firstCount = maxCount == 1 ? 1u : std::min(6u, maxCount);
        const uint32_t secondCount = maxCount == 1 ? 1u : std::min(4u, maxCount);
        const std::vector<DrawIndirectArgs> recs = drawRecords(maxCount, 10);
        const Buffer args = kit.buffer(sizeof(DrawIndirectArgs) * maxCount, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(recs)));
        const Buffer firstCountBuf = kit.buffer(sizeof(uint32_t), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&firstCount, 1)));
        const Buffer secondCountBuf = kit.buffer(sizeof(uint32_t), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&secondCount, 1)));
        CAPTURE(maxCount, firstCount, secondCount);

        CommandList list = kit.list(QueueType::Graphics, "test.consecutiveOrder");
        test::transition(list, target, ready ? Layout::CopySrc : Layout::Undefined, Layout::ColorAttachment);
        ready = true;
        const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kFullRect, .label = "test.consecutiveOrder" });
        list.setPipeline(pipeline);
        list.setScissor(kFullRect);
        push(list, 0);
        list.setViewport(Viewport{ .y = 64.0f, .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
        list.draw(3);
        list.setViewport(kFull);
        // Two consecutive queued counted draws hit the same drawIds with different roots; the second must win.
        push(list, 1);
        list.drawIndirect(kit.device.address(args), maxCount, kit.device.address(firstCountBuf));
        push(list, 2);
        list.drawIndirect(kit.device.address(args), maxCount, kit.device.address(secondCountBuf));
        list.endRenderPass();
        test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
        kit.run(std::array{ list });

        Image expected(format);
        expected.set(64 * kEdge, rootColor(0, 0));
        for (uint32_t i = 0; i < firstCount; ++i)
        {
            expected.set(recs[i].drawId, rootColor(1, recs[i].drawId));
        }
        for (uint32_t i = 0; i < secondCount; ++i)
        {
            expected.set(recs[i].drawId, rootColor(2, recs[i].drawId));
        }
        const std::string difference = differences(kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format), expected);
        INFO(difference);
        CHECK(difference.empty());
        kit.nextFrame();
    }
}

TEST_CASE("a pass with a plain draw first executes later counted draws written by an earlier dispatch", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireIndirectDrawCount(kit.device);
    const Oracle oracle(kit);
    const ShaderLibrary rawLibrary = loadLibrary(kit.device, "AbiRawAccess");
    const Pipeline writer =
        test::requireCreated(kit.device.createPipeline(ComputePipelineDesc{ .compute = { rawLibrary, "rawAccessMain" }, .label = "test.rawWrite" }), "writer");
    const Format format = Format::RGBA16Float;
    const Pipeline oraclePipe = oracle.pipeline(format);
    const Texture target = oracle.target(format);
    const std::array<uint16_t, 3> idxValues{ 0, 1, 2 };
    const Buffer indices = kit.buffer(sizeof(idxValues), Memory::Gpu, BufferUsage::Index, std::as_bytes(std::span(idxValues)));
    struct RawRoot
    {
        Addr input;
        Addr output;
        Addr unused0;
        Addr unused1;
        std::array<uint32_t, 4> unusedTail{};
    };
    constexpr size_t kRawBytes = 64 * 16; // One threadgroup of rawAccessMain.
    bool ready = false;

    for (const bool indexed : { false, true })
    {
        for (const uint32_t wanted : { 1u, 16u })
        {
            const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
            const uint32_t drawn = maxCount == 1 ? 1u : 11u;
            const uint32_t firstId = maxCount == 1 ? 7u : 16u;
            std::vector<std::byte> srcWords(kRawBytes, std::byte{ 0 });
            std::vector<uint32_t> drawIds;
            drawIds.reserve(maxCount);
            if (indexed)
            {
                std::vector<DrawIndexedIndirectArgs> recs;
                for (uint32_t i = 0; i < maxCount; ++i)
                {
                    recs.push_back(DrawIndexedIndirectArgs{ .drawId = firstId + i, .indexCount = 3, .instanceCount = 1 });
                    drawIds.push_back(recs.back().drawId);
                }
                std::memcpy(srcWords.data(), recs.data(), recs.size() * sizeof(DrawIndexedIndirectArgs));
            }
            else
            {
                const std::vector<DrawIndirectArgs> recs = drawRecords(maxCount, firstId);
                for (const DrawIndirectArgs& rec : recs)
                {
                    drawIds.push_back(rec.drawId);
                }
                std::memcpy(srcWords.data(), recs.data(), recs.size() * sizeof(DrawIndirectArgs));
            }
            // rawAccessMain adds 1 to each 32-bit word, so subtract 1 beforehand to produce exact records and count.
            const auto subtractOne = [](std::span<std::byte> bytes) {
                for (size_t offset = 0; offset < bytes.size(); offset += sizeof(uint32_t))
                {
                    uint32_t word = 0;
                    std::memcpy(&word, bytes.data() + offset, sizeof(word));
                    word -= 1u;
                    std::memcpy(bytes.data() + offset, &word, sizeof(word));
                }
            };
            subtractOne(srcWords);
            std::vector<std::byte> srcCount(kRawBytes, std::byte{ 0 });
            std::memcpy(srcCount.data(), &drawn, sizeof(drawn));
            subtractOne(srcCount);

            const Buffer inRecords = kit.buffer(kRawBytes, Memory::Gpu, BufferUsage::None, srcWords);
            const Buffer outRecords = kit.buffer(kRawBytes, Memory::Gpu, BufferUsage::IndirectArgs | BufferUsage::ShaderWrite);
            const Buffer inCount = kit.buffer(kRawBytes, Memory::Gpu, BufferUsage::None, srcCount);
            const Buffer outCount = kit.buffer(kRawBytes, Memory::Gpu, BufferUsage::IndirectArgs | BufferUsage::ShaderWrite);
            CAPTURE(indexed, maxCount, drawn);

            CommandList list = kit.list(QueueType::Graphics, "test.dispatchToInPass");
            list.setPipeline(writer);
            list.pushRoot(RawRoot{ .input = kit.device.address(inRecords), .output = kit.device.address(outRecords) });
            list.dispatch(1, 1, 1);
            list.pushRoot(RawRoot{ .input = kit.device.address(inCount), .output = kit.device.address(outCount) });
            list.dispatch(1, 1, 1);
            const std::array barriers{
                BufferBarrier{ .buffer = outRecords,
                               .srcStage = Stage::ComputeShader,
                               .srcAccess = Access::ShaderWrite,
                               .dstStage = Stage::IndirectArgs,
                               .dstAccess = Access::IndirectArgs },
                BufferBarrier{ .buffer = outCount,
                               .srcStage = Stage::ComputeShader,
                               .srcAccess = Access::ShaderWrite,
                               .dstStage = Stage::IndirectArgs,
                               .dstAccess = Access::IndirectArgs },
            };
            list.barrier({}, barriers);
            test::transition(list, target, ready ? Layout::CopySrc : Layout::Undefined, Layout::ColorAttachment);
            ready = true;
            const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
            list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kFullRect, .label = "test.dispatchToInPass" });
            list.setPipeline(oraclePipe);
            list.setViewport(Viewport{ .y = 64.0f, .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
            list.setScissor(Rect2D{ 0, 64, 1, 1 });
            list.draw(3);
            list.setViewport(kFull);
            list.setScissor(kFullRect);
            if (indexed)
            {
                list.drawIndexedIndirect(indices, IndexType::UInt16, kit.device.address(outRecords), maxCount, kit.device.address(outCount));
            }
            else
            {
                list.drawIndirect(kit.device.address(outRecords), maxCount, kit.device.address(outCount));
            }
            list.endRenderPass();
            test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
            kit.run(std::array{ list });

            Image expected(format);
            expected.set(64 * kEdge, oracleValue(0));
            for (uint32_t i = 0; i < drawn; ++i)
            {
                expected.set(drawIds[i], oracleValue(drawIds[i]));
            }
            const std::string difference = differences(oracle.read(target, format), expected);
            INFO(difference);
            CHECK(difference.empty());
            kit.nextFrame();
        }
    }
}

TEST_CASE("a pass ending right after a counted draw and a following pass beginning with one draw their records", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireIndirectDrawCount(kit.device);
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    const Pipeline oraclePipe = oracle.pipeline(format);
    const Texture firstTarget = oracle.target(format);
    const Texture secondTarget = oracle.target(format);
    bool ready = false;

    for (const uint32_t wanted : { 1u, 16u })
    {
        const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
        const uint32_t firstDrawn = maxCount == 1 ? 1u : 10u;
        const uint32_t secondDrawn = maxCount == 1 ? 1u : 7u;
        const std::vector<DrawIndirectArgs> firstRecs = drawRecords(maxCount, 12);
        const std::vector<DrawIndirectArgs> secondRecs = drawRecords(maxCount, 60);
        const Buffer firstArgs = kit.buffer(sizeof(DrawIndirectArgs) * maxCount, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(firstRecs)));
        const Buffer secondArgs = kit.buffer(sizeof(DrawIndirectArgs) * maxCount, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(secondRecs)));
        const Buffer firstCountBuf = oracle.count(firstDrawn);
        const Buffer secondCountBuf = oracle.count(secondDrawn);
        CAPTURE(maxCount);

        CommandList list = kit.list(QueueType::Graphics, "test.endThenLeading");
        test::transition(list, firstTarget, ready ? Layout::CopySrc : Layout::Undefined, Layout::ColorAttachment);
        test::transition(list, secondTarget, ready ? Layout::CopySrc : Layout::Undefined, Layout::ColorAttachment);
        ready = true;
        // Pass 1 opens with a plain draw, queues a counted draw, and ends immediately.
        const std::array firstColors{ ColorAttachment{ .texture = firstTarget, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = firstColors, .area = kFullRect, .label = "test.firstPass" });
        list.setPipeline(oraclePipe);
        list.setViewport(Viewport{ .y = 32.0f, .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
        list.setScissor(Rect2D{ 0, 32, 1, 1 });
        list.draw(3);
        list.setViewport(kFull);
        list.setScissor(kFullRect);
        list.drawIndirect(kit.device.address(firstArgs), maxCount, kit.device.address(firstCountBuf));
        list.endRenderPass();

        // Pass 2 begins straight with a leading counted draw.
        const std::array secondColors{ ColorAttachment{ .texture = secondTarget, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = secondColors, .area = kFullRect, .label = "test.secondPass" });
        list.setPipeline(oraclePipe);
        list.setViewport(kFull);
        list.setScissor(kFullRect);
        list.drawIndirect(kit.device.address(secondArgs), maxCount, kit.device.address(secondCountBuf));
        list.endRenderPass();
        test::transition(list, firstTarget, Layout::ColorAttachment, Layout::CopySrc);
        test::transition(list, secondTarget, Layout::ColorAttachment, Layout::CopySrc);
        kit.run(std::array{ list });

        Image expectedFirst(format);
        expectedFirst.set(32 * kEdge, oracleValue(0));
        for (uint32_t i = 0; i < firstDrawn; ++i)
        {
            expectedFirst.set(firstRecs[i].drawId, oracleValue(firstRecs[i].drawId));
        }
        Image expectedSecond(format);
        for (uint32_t i = 0; i < secondDrawn; ++i)
        {
            expectedSecond.set(secondRecs[i].drawId, oracleValue(secondRecs[i].drawId));
        }
        const std::string diffFirst = differences(oracle.read(firstTarget, format), expectedFirst);
        const std::string diffSecond = differences(oracle.read(secondTarget, format), expectedSecond);
        INFO(diffFirst);
        INFO(diffSecond);
        CHECK(diffFirst.empty());
        CHECK(diffSecond.empty());
        kit.nextFrame();
    }
}

TEST_CASE("reusing a list across frames with changing counts draws only each frame's count", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit(2);
    test::requireIndirectDrawCount(kit.device);
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    const Pipeline oraclePipe = oracle.pipeline(format);
    const Texture target = oracle.target(format);
    const uint32_t maxCount = test::withinIndirectLimit(kit.device, 24);
    const std::vector<DrawIndirectArgs> recs = drawRecords(maxCount, 8);
    const Buffer args = kit.buffer(sizeof(DrawIndirectArgs) * maxCount, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(recs)));
    const std::array<uint32_t, 8> counts{ 0u, 12u, 3u, 24u, 1u, 16u, 0u, 20u };
    bool ready = false;

    for (size_t frame = 0; frame < counts.size(); ++frame)
    {
        const uint32_t drawn = std::min(counts[frame], maxCount);
        const Buffer countBuf = oracle.count(counts[frame]);
        CAPTURE(frame, drawn);

        CommandList list = kit.list(QueueType::Graphics, "test.reuseIcb");
        test::transition(list, target, ready ? Layout::CopySrc : Layout::Undefined, Layout::ColorAttachment);
        ready = true;
        const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kFullRect, .label = "test.reuseIcb" });
        list.setPipeline(oraclePipe);
        list.setViewport(Viewport{ .y = 96.0f, .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
        list.setScissor(Rect2D{ 0, 96, 1, 1 });
        list.draw(3);
        list.setViewport(kFull);
        list.setScissor(kFullRect);
        list.drawIndirect(kit.device.address(args), maxCount, kit.device.address(countBuf));
        list.endRenderPass();
        test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
        kit.run(std::array{ list });

        Image expected(format);
        expected.set(96 * kEdge, oracleValue(0));
        for (uint32_t i = 0; i < drawn; ++i)
        {
            expected.set(recs[i].drawId, oracleValue(recs[i].drawId));
        }
        const std::string difference = differences(oracle.read(target, format), expected);
        INFO(difference);
        CHECK(difference.empty());
        kit.nextFrame();
    }
}
