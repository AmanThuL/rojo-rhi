//----------------------------------------------------------------------------------------------------------------------
/// @file MeshConformanceTests.cpp
/// @brief Observes indirect mesh draws on a GPU through the mesh oracle: lone records, counts, groups, drawIds, barriers, roots and zero records.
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
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kEdge = 256;

    // Group `(x, y, z)` of a draw lands on cell `drawId + kGroupCells * x + kPlaneCells * (y + 2 z)`.
    constexpr uint32_t kGroupCells = 16384;
    constexpr uint32_t kPlaneCells = 4096;

    constexpr uint32_t kGroups = 2;

    // An RGBA16Float target holds every oracle value exactly while each drawId plus one is at most 2048.
    constexpr uint32_t kHalfExact = 2047;

    // The full depth range [0, 1], with no depth target and no depth test: `MeshRootOracle` carries a value in the
    // triangle's depth, which its fragment entry reads back exactly only while clip-space z reaches it unchanged.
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

    // For `maxCount` a power of two above one, a permutation of the records that no record keeps in place.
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

        void draw(uint32_t drawId, uint32_t group, uint32_t y = 0, uint32_t z = 0)
        {
            // The bounds within which `MeshOracle`'s fragment entry decodes the identifier and group from its pixel.
            REQUIRE(drawId < kPlaneCells);
            REQUIRE((format == Format::R32Float || drawId <= kHalfExact));
            REQUIRE(group < kEdge * kEdge / kGroupCells);
            REQUIRE(y < 2);
            REQUIRE(z < 2);
            set(drawId + kGroupCells * group + kPlaneCells * (y + 2 * z), { static_cast<float>(drawId + 1), static_cast<float>(group + 1), 0.0f, 1.0f });
        }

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

    template<class T> std::vector<std::byte> bytesOf(std::span<T> values)
    {
        const std::span<const std::byte> bytes = std::as_bytes(values);
        return { bytes.begin(), bytes.end() };
    }

    // The root of `MeshRootOracle`, which each of its stages reads. `view` is a 16 by 1 `R32Float` view read through the
    // nearest `sampler`; the task entry adds `taskBias` to the sampled value, the mesh entry `meshShift` to the cell and the
    // fragment entry `fragmentBias` to the group.
    struct MeshRoot
    {
        uint32_t view;
        uint32_t sampler;
        uint32_t taskBias;
        uint32_t meshShift;
        uint32_t fragmentBias;
        uint32_t pad[3];
    };

    // The core refuses indirect mesh tasks on a device that draws none, so the case skips there.
    void requireMeshTasksIndirect(Device device)
    {
        if (!device.capabilities().meshTasksIndirect)
        {
            SKIP("the device does not report meshTasksIndirect, so drawMeshTasksIndirect cannot be recorded");
        }
    }

    struct Oracle
    {
        explicit Oracle(test::GpuKit& created) : kit(created)
        {
            const std::vector<std::byte> blob = test::shaderLibraryFile("MeshOracle");
            library = test::requireCreated(kit.device.loadShaderLibrary(blob, "MeshOracle"), "shader library");
        }

        // `taskless` drops the task entry and takes the mesh entry that reads the drawId itself.
        Pipeline pipeline(Format format, bool taskless = false) const
        {
            const std::array targets{ ColorTarget{ .format = format } };
            Result<Pipeline> made = kit.device.createPipeline(
                GraphicsPipelineDesc{ .task = taskless ? ShaderEntry{} : ShaderEntry{ library, "oracleTaskMain" },
                                      .mesh = { library, taskless ? "oracleMeshOnlyMain" : "oracleMeshMain" },
                                      .fragment = { library, "meshFragmentMain" },
                                      .colors = targets,
                                      .label = "test.meshOracle" }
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

        static void begin(CommandList list, Texture texture, Pipeline bound)
        {
            test::transition(list, texture, Layout::Undefined, Layout::ColorAttachment);
            const std::array colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear } };
            list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kFullRect, .label = "test.pass" });
            list.setPipeline(bound);
            list.setViewport(kFull);
            list.setScissor(kFullRect);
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

    // Record i launches `kGroups` task groups with drawId `drawIdOf(i, maxCount)` plus `firstDrawId`; when `varied` is set,
    // it also has 1 + bit 0 of i groups in y and 1 + bit 1 of i in z.
    std::vector<DrawMeshTasksIndirectArgs> meshRecords(uint32_t maxCount, uint32_t firstDrawId = 0, bool varied = false)
    {
        std::vector<DrawMeshTasksIndirectArgs> records;
        records.reserve(maxCount);
        for (uint32_t i = 0; i < maxCount; ++i)
        {
            const uint32_t y = varied ? 1 + (i & 1) : 1;
            const uint32_t z = varied ? 1 + ((i >> 1) & 1) : 1;
            records.push_back(DrawMeshTasksIndirectArgs{ .drawId = firstDrawId + drawIdOf(i, maxCount), .x = kGroups, .y = y, .z = z });
        }
        return records;
    }

    Image drawnImage(std::span<const DrawMeshTasksIndirectArgs> records, uint32_t drawn, Image image)
    {
        for (uint32_t i = 0; i < drawn; ++i)
        {
            const DrawMeshTasksIndirectArgs& record = records[i];
            for (uint32_t z = 0; z < record.z; ++z)
            {
                for (uint32_t y = 0; y < record.y; ++y)
                {
                    for (uint32_t group = 0; group < record.x; ++group)
                    {
                        image.draw(record.drawId, group, y, z);
                    }
                }
            }
        }
        return image;
    }

    // `RGBA16Float` also shows the group while it holds every value exactly; past that, `R32Float` holds the drawId alone,
    // and the cell still names the group.
    Format formatFor(uint32_t maxCount)
    {
        return maxCount <= kHalfExact ? Format::RGBA16Float : Format::R32Float;
    }

    void checkCountedMeshBetweenPlain(std::span<const uint32_t> wantedCounts)
    {
        test::GpuKit kit;
        requireMeshTasksIndirect(kit.device);
        test::requireIndirectDrawCount(kit.device);
        const Oracle oracle(kit);
        // Two extra rows keep the plain draws' pixels outside rows 0 to 255 even when 65,536 records cover all of them.
        constexpr uint32_t kTallHeight = kEdge + 2;
        constexpr Rect2D kTallRect{ 0, 0, kEdge, kTallHeight };
        constexpr std::array<CountKind, 4> kKinds{ CountKind::Zero, CountKind::Quarter, CountKind::Full, CountKind::Above };

        std::array<Pipeline, 2> pipelines{};
        std::array<Texture, 2> targets{};
        std::array<bool, 2> ready{};

        for (const uint32_t wanted : wantedCounts)
        {
            const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
            const Format format = formatFor(maxCount);
            const size_t f = format == Format::RGBA16Float ? 0u : 1u;
            if (!ready[f])
            {
                pipelines[f] = oracle.pipeline(format);
                targets[f] = oracle.target(format, kTallHeight);
            }
            // Use a non-zero drawId for a single-record draw so a dropped identifier cannot match the direct draw's zero.
            const uint32_t firstDrawId = maxCount == 1 ? 5u : 0u;
            // A single task group per record keeps every drawId in [0, 65535] on its own unique pixel.
            std::vector<DrawMeshTasksIndirectArgs> records;
            records.reserve(maxCount);
            for (uint32_t i = 0; i < maxCount; ++i)
            {
                records.push_back(DrawMeshTasksIndirectArgs{ .drawId = firstDrawId + drawIdOf(i, maxCount), .x = 1, .y = 1, .z = 1 });
            }
            const Buffer args =
                kit.buffer(records.size() * sizeof(DrawMeshTasksIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records)));

            for (const CountKind kind : kKinds)
            {
                const uint32_t count = countOf(kind, maxCount);
                const uint32_t drawn = std::min(count, maxCount);
                const Buffer countBuffer = oracle.count(count);
                CAPTURE(maxCount, nameOf(kind), count, drawn);

                CommandList list = kit.list(QueueType::Graphics, "test.meshBetweenPlain");
                test::transition(list, targets[f], ready[f] ? Layout::CopySrc : Layout::Undefined, Layout::ColorAttachment);
                ready[f] = true;
                const std::array colors{ ColorAttachment{ .texture = targets[f], .load = LoadOp::Clear } };
                list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kTallRect, .label = "test.meshBetweenPlain" });
                list.setPipeline(pipelines[f]);
                list.setViewport(Viewport{ .y = static_cast<float>(kEdge), .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
                list.setScissor(Rect2D{ 0, kEdge, kEdge, 1 });
                list.drawMeshTasks(1, 1, 1);
                list.setViewport(kFull);
                list.setScissor(kFullRect);
                list.drawMeshTasksIndirect(kit.device.address(args), maxCount, kit.device.address(countBuffer));
                list.setViewport(Viewport{ .y = static_cast<float>(kEdge + 1), .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
                list.setScissor(Rect2D{ 0, kEdge + 1, kEdge, 1 });
                list.drawMeshTasks(1, 1, 1);
                list.endRenderPass();
                test::transition(list, targets[f], Layout::ColorAttachment, Layout::CopySrc);
                kit.run(std::array{ list });

                // MeshOracle's fragment entry decodes cell = x + 256 * y into (cell % 4096 + 1, cell / 16384 + 1).
                Image expected(format, kTallHeight);
                const auto setCell = [&](uint32_t cell) {
                    expected.set(cell, { static_cast<float>(cell % kPlaneCells + 1), static_cast<float>(cell / kGroupCells + 1), 0.0f, 1.0f });
                };
                setCell(kEdge * kEdge);
                for (uint32_t i = 0; i < drawn; ++i)
                {
                    setCell(records[i].drawId);
                }
                setCell(kEdge * (kEdge + 1));
                const std::string difference = differences(oracle.read(targets[f], format, kTallHeight), expected);
                INFO(difference);
                CHECK(difference.empty());
                kit.nextFrame();
            }
        }
    }
} // namespace

TEST_CASE("a lone mesh record draws with its drawId", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireMeshTasksIndirect(kit.device);
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    const Pipeline pipeline = oracle.pipeline(format);
    const Texture target = oracle.target(format);
    const std::vector<DrawMeshTasksIndirectArgs> records = meshRecords(1, 77);
    const Buffer args = kit.buffer(sizeof(DrawMeshTasksIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records)));
    CommandList list = kit.list(QueueType::Graphics, "test.mesh");
    Oracle::begin(list, target, pipeline);
    list.drawMeshTasksIndirect(kit.device.address(args), 1);
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::string difference = differences(oracle.read(target, format), drawnImage(records, 1, Image(format)));
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("drawMeshTasksIndirect draws min(count, maxCount) records of groups varying in x, y and z", "[conformance]")
{
    test::requireGpu();
    const uint32_t maxCount = GENERATE(1u, 16u, 256u, 4096u);
    const auto kind = GENERATE(CountKind::Null, CountKind::Full, CountKind::Quarter, CountKind::Zero, CountKind::Above);
    CAPTURE(maxCount, nameOf(kind));
    test::GpuKit kit;
    requireMeshTasksIndirect(kit.device);
    const Oracle oracle(kit);
    const Format format = formatFor(maxCount);
    const Pipeline pipeline = oracle.pipeline(format);
    const Texture target = oracle.target(format);
    const std::vector<DrawMeshTasksIndirectArgs> records = meshRecords(maxCount, 0, true);
    const Buffer args = kit.buffer(records.size() * sizeof(DrawMeshTasksIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records)));
    const uint32_t count = countOf(kind, maxCount);
    const Buffer counted = kind == CountKind::Null ? Buffer{} : oracle.count(count);
    CommandList list = kit.list(QueueType::Graphics, "test.mesh");
    Oracle::begin(list, target, pipeline);
    list.drawMeshTasksIndirect(kit.device.address(args), maxCount, kind == CountKind::Null ? Addr{} : kit.device.address(counted));
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::string difference = differences(oracle.read(target, format), drawnImage(records, std::min(count, maxCount), Image(format)));
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("mesh records written by the GPU earlier in the list are read after the barrier", "[conformance]")
{
    test::requireGpu();
    // A lone record, the writer kernel and an indirect command buffer with and without a count.
    const uint32_t maxCount = GENERATE(1u, 64u);
    const bool withCount = GENERATE(false, true);
    CAPTURE(maxCount, withCount);
    test::GpuKit kit;
    requireMeshTasksIndirect(kit.device);
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    const Pipeline pipeline = oracle.pipeline(format);
    const Texture target = oracle.target(format);
    const std::vector<DrawMeshTasksIndirectArgs> records = meshRecords(maxCount);
    const uint64_t bytes = records.size() * sizeof(DrawMeshTasksIndirectArgs);
    const Buffer staged = kit.buffer(bytes, Memory::Upload, BufferUsage::None, bytesOf(std::span(records)));
    // The records and the count start as zeroes, which draw nothing: only the GPU's writes make them draw.
    const std::vector<std::byte> zeroes(bytes, std::byte{ 0 });
    const Buffer args = kit.buffer(bytes, Memory::Gpu, BufferUsage::IndirectArgs, zeroes);
    // The fill kernel writes the count, so its buffer takes shader writes.
    const uint32_t zero = 0;
    const Buffer counted = kit.buffer(sizeof(zero), Memory::Gpu, BufferUsage::IndirectArgs | BufferUsage::ShaderWrite, std::as_bytes(std::span(&zero, 1)));
    const uint32_t count = maxCount == 1 ? 1 : 37;
    CommandList list = kit.list(QueueType::Graphics, "test.mesh");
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
    list.drawMeshTasksIndirect(kit.device.address(args), maxCount, withCount ? kit.device.address(counted) : Addr{});
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const uint32_t drawn = withCount ? std::min(count, maxCount) : maxCount;
    const std::string difference = differences(oracle.read(target, format), drawnImage(records, drawn, Image(format)));
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("a direct mesh draw after a counted one in the same pass keeps drawId 0", "[conformance]")
{
    test::requireGpu();
    // A lone record, the writer kernel and an indirect command buffer, each before and after a direct draw.
    const uint32_t variant = GENERATE(0u, 1u, 2u);
    const uint32_t maxCount = variant == 2 ? 4 : 1;
    const bool withCount = variant != 0;
    CAPTURE(maxCount, withCount);
    test::GpuKit kit;
    requireMeshTasksIndirect(kit.device);
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    const Pipeline pipeline = oracle.pipeline(format);
    const Texture target = oracle.target(format);
    const std::vector<DrawMeshTasksIndirectArgs> before = meshRecords(maxCount, 8);
    const std::vector<DrawMeshTasksIndirectArgs> after = meshRecords(maxCount, 40);
    const uint64_t bytes = maxCount * sizeof(DrawMeshTasksIndirectArgs);
    const Buffer beforeArgs = kit.buffer(bytes, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(before)));
    const Buffer afterArgs = kit.buffer(bytes, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(after)));
    const Buffer counted = oracle.count(maxCount);
    const Addr count = withCount ? kit.device.address(counted) : Addr{};
    CommandList list = kit.list(QueueType::Graphics, "test.mesh");
    Oracle::begin(list, target, pipeline);
    list.drawMeshTasksIndirect(kit.device.address(beforeArgs), maxCount, count);
    // The direct draws read the zero record, not the record bound for the draw before them.
    list.drawMeshTasks(1, 1, 1);
    list.drawMeshTasksIndirect(kit.device.address(afterArgs), maxCount, count);
    list.drawMeshTasks(1, 2, 1);
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    Image expected = drawnImage(before, maxCount, Image(format));
    expected = drawnImage(after, maxCount, expected);
    // The direct draws' task groups have group.x 0, so both land on cell 0; the second's group with y 1 lands a plane below.
    expected.draw(0, 0);
    expected.draw(0, 0, 1);
    const std::string difference = differences(oracle.read(target, format), expected);
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("each stage of an indirect mesh draw reads the root recorded before it and the view and sampler it names", "[conformance]")
{
    test::requireGpu();
    // A lone record, the writer kernel, and indirect command buffers with and without a count, whose commands bind the four
    // reserved buffers themselves.
    const uint32_t variant = GENERATE(0u, 1u, 2u, 3u);
    const uint32_t maxCount = variant >= 2 ? 16 : 1;
    const bool withCount = variant == 1 || variant == 2;
    CAPTURE(maxCount, withCount);
    constexpr uint32_t kTexels = 16;
    constexpr uint32_t kTexelBase = 100;
    constexpr MeshRoot kRoot{ .taskBias = 500, .meshShift = 1000, .fragmentBias = 40, .pad = {} };
    test::GpuKit kit;
    requireMeshTasksIndirect(kit.device);
    const std::vector<std::byte> blob = test::shaderLibraryFile("MeshRootOracle");
    const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(blob, "MeshRootOracle"), "shader library");
    const Format format = Format::RGBA16Float;
    const std::array targets{ ColorTarget{ .format = format } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .task = { library, "rootTaskMain" },
                                  .mesh = { library, "rootMeshMain" },
                                  .fragment = { library, "rootFragmentMain" },
                                  .colors = targets,
                                  .label = "test.meshRootOracle" }
        ),
        "pipeline"
    );
    std::array<float, kTexels> row{};
    for (uint32_t i = 0; i < kTexels; ++i)
    {
        row[i] = static_cast<float>(kTexelBase + i);
    }
    const std::array data{ TextureData{ std::as_bytes(std::span(row)), sizeof(row), 0 } };
    const Texture sampled = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::R32Float, .extent = { kTexels, 1, 1 }, .usage = TextureUsage::Sampled, .label = "test.row" }, data
        ),
        "sampled texture"
    );
    const ViewIndex view = test::requireCreated(kit.device.createView(sampled, {}), "view");
    const SamplerIndex sampler = test::requireCreated(
        kit.device.createSampler(SamplerDesc{ .filter = SamplerFilter::Nearest, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge }),
        "sampler"
    );
    MeshRoot root = kRoot;
    root.view = static_cast<uint32_t>(view);
    root.sampler = static_cast<uint32_t>(sampler);
    // A second root for a second draw, whose values and cells all differ from the first's.
    MeshRoot other = root;
    other.taskBias = 600;
    other.meshShift = 3000;
    other.fragmentBias = 50;
    const Texture target = test::requireCreated(
        kit.device.createTexture(TextureDesc{ .format = format, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }),
        "target texture"
    );
    // drawIds 5 to 20 for the first draw and 25 to 40 for the second, so the texel each draw samples differs from its drawId
    // and a draw that took the other's root shows it.
    std::array<std::vector<DrawMeshTasksIndirectArgs>, 2> records{ meshRecords(maxCount, 5), meshRecords(maxCount, 25) };
    // One record launches a single group. The fragment decodes its group from the pixel it lands on, so only a group
    // that is alone shows where the mesh stage placed it: a mesh stage that swapped groups 0 and 1 leaves this
    // record's pixel empty and fills its neighbour's.
    records[0][0].x = 1;
    const uint64_t bytes = maxCount * sizeof(DrawMeshTasksIndirectArgs);
    const std::array args{ kit.buffer(bytes, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records[0]))),
                           kit.buffer(bytes, Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records[1]))) };
    const std::array<MeshRoot, 2> roots{ root, other };
    const uint32_t value = maxCount;
    const Buffer counted = kit.buffer(sizeof(value), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&value, 1)));
    CommandList list = kit.list(QueueType::Graphics, "test.mesh");
    // A root bound before the pass, which the draw must not see: the one recorded inside the pass replaces it.
    list.pushRoot(MeshRoot{ .view = root.view, .sampler = root.sampler, .taskBias = 7, .meshShift = 3, .fragmentBias = 9, .pad = {} });
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kFullRect, .label = "test.pass" });
    list.setPipeline(pipeline);
    list.setViewport(kFull);
    list.setScissor(kFullRect);
    for (size_t i = 0; i < roots.size(); ++i)
    {
        list.pushRoot(roots[i]);
        list.drawMeshTasksIndirect(kit.device.address(args[i]), maxCount, withCount ? kit.device.address(counted) : Addr{});
    }
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    Image expected(format);
    for (size_t i = 0; i < roots.size(); ++i)
    {
        const MeshRoot& bound = roots[i];
        for (const DrawMeshTasksIndirectArgs& record : records[i])
        {
            for (uint32_t group = 0; group < record.x; ++group)
            {
                // The bounds within which the fragment entry decodes its values: the identifier from below
                // `kGroupCells`, the cell within the target, and the task's value below the depth's scale of 1024.
                const uint32_t taskValue = bound.taskBias + kTexelBase + record.drawId % kTexels;
                REQUIRE(record.drawId < kGroupCells);
                REQUIRE(record.drawId + bound.meshShift + kGroupCells * group < kEdge * kEdge);
                REQUIRE(taskValue < 1024);
                // And every channel a whole number the RGBA16Float target holds exactly.
                REQUIRE(record.drawId <= kHalfExact);
                REQUIRE(group + 1 + bound.fragmentBias <= kHalfExact + 1);
                expected.set(
                    record.drawId + bound.meshShift + kGroupCells * group,
                    { static_cast<float>(record.drawId + 1), static_cast<float>(taskValue), static_cast<float>(group + 1 + bound.fragmentBias), 1.0f }
                );
            }
        }
    }
    const std::string difference = differences(kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format), expected);
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("a mesh pipeline without a task entry draws its counted records", "[conformance]")
{
    test::requireGpu();
    // The writer kernel, and indirect command buffers with and without a count.
    const uint32_t variant = GENERATE(0u, 1u, 2u);
    const uint32_t maxCount = variant == 0 ? 1 : 16;
    const bool withCount = variant == 2;
    CAPTURE(maxCount, withCount);
    test::GpuKit kit;
    requireMeshTasksIndirect(kit.device);
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    const Pipeline pipeline = oracle.pipeline(format, true);
    const Texture target = oracle.target(format);
    const std::vector<DrawMeshTasksIndirectArgs> records = meshRecords(maxCount, 30, true);
    const Buffer args = kit.buffer(records.size() * sizeof(DrawMeshTasksIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records)));
    const uint32_t count = maxCount / 2 + 1;
    const Buffer counted = oracle.count(count);
    CommandList list = kit.list(QueueType::Graphics, "test.mesh");
    Oracle::begin(list, target, pipeline);
    list.drawMeshTasksIndirect(kit.device.address(args), maxCount, withCount ? kit.device.address(counted) : Addr{});
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::string difference = differences(oracle.read(target, format), drawnImage(records, withCount ? count : maxCount, Image(format)));
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("a mesh record with no groups in x, y or z draws nothing where the list drew one before", "[conformance]")
{
    test::requireGpu();
    // Two frame slots, so the third frame acquires the list of the first, whose indirect command buffer its counted draw
    // already filled with every record.
    constexpr uint32_t kSlots = 2;
    test::GpuKit kit(kSlots);
    requireMeshTasksIndirect(kit.device);
    const Oracle oracle(kit);
    const Format format = Format::RGBA16Float;
    const Pipeline pipeline = oracle.pipeline(format);
    constexpr uint32_t kRecords = 16;
    const std::vector<DrawMeshTasksIndirectArgs> drawn = meshRecords(kRecords);
    // In the third frame, records 1 and 7 have no groups in x, record 3 none in y and record 5 none in z.
    std::vector<DrawMeshTasksIndirectArgs> emptied = drawn;
    for (uint32_t i = 1; i < 8; i += 2)
    {
        (i % 6 == 1 ? emptied[i].x : i % 6 == 3 ? emptied[i].y : emptied[i].z) = 0;
    }
    const auto record = [&](Texture target, std::span<const DrawMeshTasksIndirectArgs> records) {
        const Buffer args = kit.buffer(records.size() * sizeof(DrawMeshTasksIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(records));
        CommandList list = kit.list(QueueType::Graphics, "test.mesh");
        Oracle::begin(list, target, pipeline);
        list.drawMeshTasksIndirect(kit.device.address(args), kRecords);
        list.endRenderPass();
        test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
        kit.run(std::array{ list });
    };
    record(oracle.target(format), drawn);
    for (uint32_t frame = 0; frame < kSlots; ++frame)
    {
        kit.device.endFrame();
        kit.device.beginFrame();
    }
    const Texture target = oracle.target(format);
    record(target, emptied);
    const std::string difference = differences(oracle.read(target, format), drawnImage(emptied, kRecords, Image(format)));
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("a counted mesh draw between plain mesh draws observes count and attachment contents", "[conformance]")
{
    test::requireGpu();
    constexpr std::array<uint32_t, 2> kWanted{ 1u, 1024u };
    checkCountedMeshBetweenPlain(kWanted);
}

// The largest step is a case of its own so that a machine can leave it out by name.
TEST_CASE("a counted mesh draw of 65536 records between plain mesh draws observes count and attachment contents", "[conformance]")
{
    test::requireGpu();
    test::requireNotExcludedCountedMeshModel();
    constexpr std::array<uint32_t, 1> kWanted{ 65536u };
    checkCountedMeshBetweenPlain(kWanted);
}

TEST_CASE("a mesh-only pass with a plain mesh draw first executes later counted mesh draws written by an earlier dispatch", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireMeshTasksIndirect(kit.device);
    test::requireIndirectDrawCount(kit.device);
    const Oracle oracle(kit);
    const ShaderLibrary rawLibrary =
        test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("AbiRawAccess"), "AbiRawAccess"), "raw access library");
    const Pipeline writer =
        test::requireCreated(kit.device.createPipeline(ComputePipelineDesc{ .compute = { rawLibrary, "rawAccessMain" }, .label = "test.rawMesh" }), "writer");
    const Format format = Format::RGBA16Float;
    const Pipeline meshPipe = oracle.pipeline(format);
    const Texture target = oracle.target(format);
    struct RawRoot
    {
        Addr input;
        Addr output;
        Addr unused0;
        Addr unused1;
        std::array<uint32_t, 4> unusedTail{};
    };
    constexpr size_t kRawBytes = 64 * 16; // One threadgroup of rawAccessMain.
    const auto subtractOne = [](std::span<std::byte> bytes) {
        for (size_t offset = 0; offset < bytes.size(); offset += sizeof(uint32_t))
        {
            uint32_t word = 0;
            std::memcpy(&word, bytes.data() + offset, sizeof(word));
            word -= 1u;
            std::memcpy(bytes.data() + offset, &word, sizeof(word));
        }
    };
    bool ready = false;

    for (const uint32_t wanted : { 1u, 16u })
    {
        const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
        const uint32_t drawn = maxCount == 1 ? 1u : 11u;
        const uint32_t firstId = maxCount == 1 ? 9u : 32u;
        std::vector<DrawMeshTasksIndirectArgs> recs;
        for (uint32_t i = 0; i < maxCount; ++i)
        {
            recs.push_back(DrawMeshTasksIndirectArgs{ .drawId = firstId + i, .x = 1, .y = 1, .z = 1 });
        }
        std::vector<std::byte> srcWords(kRawBytes, std::byte{ 0 });
        std::memcpy(srcWords.data(), recs.data(), recs.size() * sizeof(DrawMeshTasksIndirectArgs));
        subtractOne(srcWords);
        std::vector<std::byte> srcCount(kRawBytes, std::byte{ 0 });
        std::memcpy(srcCount.data(), &drawn, sizeof(drawn));
        subtractOne(srcCount);

        const Buffer inRecords = kit.buffer(kRawBytes, Memory::Gpu, BufferUsage::None, srcWords);
        const Buffer outRecords = kit.buffer(kRawBytes, Memory::Gpu, BufferUsage::IndirectArgs | BufferUsage::ShaderWrite);
        const Buffer inCount = kit.buffer(kRawBytes, Memory::Gpu, BufferUsage::None, srcCount);
        const Buffer outCount = kit.buffer(kRawBytes, Memory::Gpu, BufferUsage::IndirectArgs | BufferUsage::ShaderWrite);
        CAPTURE(maxCount, drawn);

        CommandList list = kit.list(QueueType::Graphics, "test.dispatchToMeshInPass");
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
        // Only mesh pipelines are bound in this pass.
        const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kFullRect, .label = "test.dispatchToMeshInPass" });
        list.setPipeline(meshPipe);
        list.setViewport(Viewport{ .y = 64.0f, .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
        list.setScissor(Rect2D{ 0, 64, 1, 1 });
        list.drawMeshTasks(1, 1, 1);
        list.setViewport(kFull);
        list.setScissor(kFullRect);
        list.drawMeshTasksIndirect(kit.device.address(outRecords), maxCount, kit.device.address(outCount));
        list.endRenderPass();
        test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
        kit.run(std::array{ list });

        Image expected(format);
        const auto setCell = [&](uint32_t cell) {
            expected.set(cell, { static_cast<float>(cell % kPlaneCells + 1), static_cast<float>(cell / kGroupCells + 1), 0.0f, 1.0f });
        };
        setCell(64 * kEdge);
        for (uint32_t i = 0; i < drawn; ++i)
        {
            setCell(firstId + i);
        }
        const std::string difference = differences(oracle.read(target, format), expected);
        INFO(difference);
        CHECK(difference.empty());
        kit.nextFrame();
    }
    kit.device.destroy(rawLibrary);
}

TEST_CASE("two consecutive queued counted mesh draws preserve replay order at a shared pixel", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireMeshTasksIndirect(kit.device);
    test::requireIndirectDrawCount(kit.device);
    constexpr uint32_t kTexels = 16;
    constexpr uint32_t kTexelBase = 100;
    const ShaderLibrary library =
        test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("MeshRootOracle"), "MeshRootOracle"), "shader library");
    const Format format = Format::RGBA16Float;
    const std::array targets{ ColorTarget{ .format = format } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .task = { library, "rootTaskMain" },
                                  .mesh = { library, "rootMeshMain" },
                                  .fragment = { library, "rootFragmentMain" },
                                  .colors = targets,
                                  .label = "test.meshOrder" }
        ),
        "pipeline"
    );
    std::array<float, kTexels> row{};
    for (uint32_t i = 0; i < kTexels; ++i)
    {
        row[i] = static_cast<float>(kTexelBase + i);
    }
    const std::array data{ TextureData{ std::as_bytes(std::span(row)), sizeof(row), 0 } };
    const Texture sampled = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = Format::R32Float, .extent = { kTexels, 1, 1 }, .usage = TextureUsage::Sampled, .label = "test.meshOrderRow" }, data
        ),
        "sampled texture"
    );
    const ViewIndex view = test::requireCreated(kit.device.createView(sampled, {}), "view");
    const SamplerIndex sampler = test::requireCreated(
        kit.device.createSampler(SamplerDesc{ .filter = SamplerFilter::Nearest, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge }),
        "sampler"
    );
    const Texture target = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = format, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.meshOrderTarget" }
        ),
        "target texture"
    );
    const std::array<MeshRoot, 3> roots{
        MeshRoot{ .view = static_cast<uint32_t>(view),
                  .sampler = static_cast<uint32_t>(sampler),
                  .taskBias = 100,
                  .meshShift = 64 * kEdge,
                  .fragmentBias = 10,
                  .pad = {} },
        MeshRoot{
            .view = static_cast<uint32_t>(view), .sampler = static_cast<uint32_t>(sampler), .taskBias = 200, .meshShift = 0, .fragmentBias = 20, .pad = {} },
        MeshRoot{
            .view = static_cast<uint32_t>(view), .sampler = static_cast<uint32_t>(sampler), .taskBias = 300, .meshShift = 0, .fragmentBias = 30, .pad = {} },
    };
    const auto rootColor = [&](const MeshRoot& root, uint32_t drawId) {
        return std::array<float, 4>{
            static_cast<float>(drawId + 1), static_cast<float>(root.taskBias + kTexelBase + drawId % kTexels), static_cast<float>(1 + root.fragmentBias), 1.0f
        };
    };
    bool ready = false;
    for (const uint32_t wanted : { 1u, 8u })
    {
        const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
        const uint32_t firstCount = maxCount == 1 ? 1u : std::min(6u, maxCount);
        const uint32_t secondCount = maxCount == 1 ? 1u : std::min(4u, maxCount);
        std::vector<DrawMeshTasksIndirectArgs> recs = meshRecords(maxCount, 10, true);
        // Each task group in x draws its own pixel at drawId + kGroupCells * group.x; keep one group in x for the shared pixels.
        for (DrawMeshTasksIndirectArgs& rec : recs)
        {
            rec.x = 1;
        }
        const Buffer args = kit.buffer(recs.size() * sizeof(DrawMeshTasksIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(recs)));
        const Buffer firstCountBuf = kit.buffer(sizeof(uint32_t), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&firstCount, 1)));
        const Buffer secondCountBuf = kit.buffer(sizeof(uint32_t), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&secondCount, 1)));
        CAPTURE(maxCount, firstCount, secondCount);

        CommandList list = kit.list(QueueType::Graphics, "test.meshConsecutiveOrder");
        test::transition(list, target, ready ? Layout::CopySrc : Layout::Undefined, Layout::ColorAttachment);
        ready = true;
        const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kFullRect, .label = "test.meshConsecutiveOrder" });
        list.setPipeline(pipeline);
        list.setViewport(kFull);
        list.setScissor(kFullRect);
        list.pushRoot(roots[0]);
        list.drawMeshTasks(1, 1, 1);
        // Two consecutive queued counted mesh draws hit the same drawIds with different roots; the second must win.
        list.pushRoot(roots[1]);
        list.drawMeshTasksIndirect(kit.device.address(args), maxCount, kit.device.address(firstCountBuf));
        list.pushRoot(roots[2]);
        list.drawMeshTasksIndirect(kit.device.address(args), maxCount, kit.device.address(secondCountBuf));
        list.endRenderPass();
        test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
        kit.run(std::array{ list });

        Image expected(format);
        expected.set(roots[0].meshShift, rootColor(roots[0], 0));
        for (uint32_t i = 0; i < firstCount; ++i)
        {
            expected.set(recs[i].drawId, rootColor(roots[1], recs[i].drawId));
        }
        for (uint32_t i = 0; i < secondCount; ++i)
        {
            expected.set(recs[i].drawId, rootColor(roots[2], recs[i].drawId));
        }
        const std::string difference = differences(kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format), expected);
        INFO(difference);
        CHECK(difference.empty());
        kit.nextFrame();
    }
    kit.device.destroy(library);
}
