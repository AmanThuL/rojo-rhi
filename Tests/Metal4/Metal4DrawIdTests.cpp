//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4DrawIdTests.cpp
/// @brief Tests Metal 4's drawId use from library reflection and the record writes a non-reading pipeline leaves out.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "Metal4Device.h"
#include "Metal4Pipelines.h"
#include "Metal4Recording.h"
#include "Support/Backend.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kEdge = 256; // The draw oracle's target edge.
    constexpr Format kFormat = Format::RGBA16Float;
    constexpr uint32_t kFirst = 5;  // Record X's drawId.
    constexpr uint32_t kSecond = 9; // Record Y's drawId.
#ifdef NDEBUG
    constexpr bool kTracked = false;
#else
    constexpr bool kTracked = true; // The GPU cases run under the tracker, which only Debug builds have.
#endif

    // Packaged entries whose MSL and SPIR-V differ in reading drawId, which chapter 05 part 4 allows: a module may take
    // another path on one target. Each names its library and entry and holds the Metal answer. None differ today.
    struct TargetDiffers
    {
        std::string_view library;
        std::string_view entry;
        bool reads;
    };
    constexpr std::array<TargetDiffers, 0> kTargetDiffers{};

    bool expectedReads(std::string_view library, const core::ShaderEntryRecord& entry, const std::set<std::string>& named)
    {
        for (const TargetDiffers& differs : kTargetDiffers)
        {
            if (differs.library == library && differs.entry == entry.name)
            {
                return differs.reads;
            }
        }
        return named.contains(entry.name);
    }

    // The names a `.nulllib`'s `drawid` line holds: SPIR-V static use, which the packaged test libraries' MSL matches.
    std::set<std::string> lineNames(const std::filesystem::path& nulllib)
    {
        std::ifstream file(nulllib);
        std::string line;
        std::set<std::string> names;
        while (std::getline(file, line))
        {
            if (line == "drawid" || line.starts_with("drawid "))
            {
                std::istringstream words(line.substr(6));
                std::string name;
                while (words >> name)
                {
                    names.insert(name);
                }
            }
        }
        return names;
    }

    bool drawStage(core::ShaderStage stage)
    {
        return stage == core::ShaderStage::Vertex || stage == core::ShaderStage::Task || stage == core::ShaderStage::Mesh;
    }

    bool pipelineReads(Device device, Pipeline pipeline)
    {
        return core::coreOf(device).pool<Pipeline>().lookup(pipeline).record->readsDrawId;
    }

    const metal4::PipelineState& stateOf(Device device, Pipeline pipeline)
    {
        return *static_cast<const metal4::PipelineState*>(core::coreOf(device).pool<Pipeline>().native(pipeline));
    }

    const metal4::DrawState& drawOf(CommandList list)
    {
        return CommandListImpl::of(list).draw;
    }

    uint64_t callsOf(CommandList list)
    {
        return core::coreOf(list).counts.nativeRecordCalls;
    }

    uint64_t gpuAddressOf(Addr address)
    {
        return uint64_t{ address.lo } | uint64_t{ address.hi } << 32;
    }

    // `value` is zero or a normal half-precision value held exactly.
    uint16_t halfOf(float value)
    {
        if (value == 0.0f)
        {
            return 0;
        }
        const auto bits = std::bit_cast<uint32_t>(value);
        const auto exponent = static_cast<uint32_t>(static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15);
        return static_cast<uint16_t>((exponent << 10) | ((bits >> 13) & 0x3FFu));
    }

    using Texel = std::array<uint16_t, 4>;

    // The solid fullscreen triangle's color, and the oracle's value for a triangle of `drawId` from vertex 0.
    Texel solidTexel()
    {
        return { halfOf(0.25f), halfOf(0.5f), halfOf(0.75f), halfOf(1.0f) };
    }

    Texel oracleTexel(uint32_t drawId)
    {
        return { halfOf(static_cast<float>(drawId + 1)), halfOf(1.0f), halfOf(1.0f), halfOf(1.0f) };
    }

    // Every texel that differs from the solid color with the oracle's triangles of `drawIds`, the first eight named.
    std::string differences(const std::vector<std::byte>& actual, std::span<const uint32_t> drawIds)
    {
        std::vector<Texel> expected(size_t{ kEdge } * kEdge, solidTexel());
        for (const uint32_t drawId : drawIds)
        {
            expected[drawId] = oracleTexel(drawId);
        }
        if (actual.size() != expected.size() * sizeof(Texel))
        {
            return std::format("{} bytes read back, expected {}", actual.size(), expected.size() * sizeof(Texel));
        }
        std::string text;
        uint32_t found = 0;
        for (size_t texel = 0; texel < expected.size(); ++texel)
        {
            if (std::memcmp(&actual[texel * sizeof(Texel)], expected[texel].data(), sizeof(Texel)) != 0 && ++found <= 8)
            {
                uint64_t got = 0;
                uint64_t wanted = 0;
                std::memcpy(&got, &actual[texel * sizeof(Texel)], sizeof(got));
                std::memcpy(&wanted, expected[texel].data(), sizeof(wanted));
                text += std::format("({}, {}): {:016x}, expected {:016x}\n", texel % kEdge, texel / kEdge, got, wanted);
            }
        }
        return found == 0 ? std::string() : std::format("{} texels differ:\n{}", found, text);
    }

    // The draw oracle's reading pipeline and its fullscreen one, whose vertex entry declares `buffer(3)` and uses it not.
    struct Oracle
    {
        explicit Oracle(Device created) : device(created)
        {
            library = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "test.drawOracle"), "shader library");
            const std::array colors{ ColorTarget{ .format = kFormat } };
            reading = test::requireCreated(
                device.createPipeline(
                    GraphicsPipelineDesc{
                        .vertex = { library, "oracleVertexMain" }, .fragment = { library, "oracleFragmentMain" }, .colors = colors, .label = "test.reading" }
                ),
                "pipeline"
            );
            quiet = test::requireCreated(
                device.createPipeline(
                    GraphicsPipelineDesc{
                        .vertex = { library, "fullscreenVertexMain" }, .fragment = { library, "solidFragmentMain" }, .colors = colors, .label = "test.quiet" }
                ),
                "pipeline"
            );
        }

        Texture target(std::string_view label)
        {
            return test::requireCreated(
                device.createTexture(TextureDesc{ .format = kFormat, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = label }),
                "texture"
            );
        }

        // The target is new, so it leaves Undefined for the pass.
        static void begin(CommandList list, Texture target)
        {
            test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
            const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
            list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
            list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
            list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
        }

        Device device;
        ShaderLibrary library;
        Pipeline reading;
        Pipeline quiet;
    };
} // namespace

TEST_CASE("each vertex, task and mesh entry reads drawId as its library's reflection says, as the SPIR-V line names it", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const std::filesystem::path dir = std::filesystem::current_path() / "Shaders";
    uint32_t libraries = 0;
    uint32_t judged = 0;
    for (const auto& item : std::filesystem::directory_iterator(dir))
    {
        const std::filesystem::path nulllib = dir / (item.path().stem().string() + ".nulllib");
        if (item.path().extension() != ".metal4lib" || !std::filesystem::exists(nulllib))
        {
            continue;
        }
        const std::string name = item.path().stem().string();
        CAPTURE(name);
        const std::set<std::string> named = lineNames(nulllib);
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile(name), "test.library"), "shader library");
        ++libraries;
        for (const core::ShaderEntryRecord& entry : core::coreOf(device).pool<ShaderLibrary>().lookup(library).record->entries)
        {
            CAPTURE(entry.name);
            // The packaged test libraries carry reflection, so every draw entry is judged by its binding; a fragment or compute
            // entry never reads the identifier. The SPIR-V line is the expectation unless the entry is listed as differing.
            CHECK(entry.readsDrawId == (drawStage(entry.stage) && expectedReads(name, entry, named)));
            judged += drawStage(entry.stage) ? 1 : 0;
        }
        device.destroy(library);
    }
    // The draw oracle's and the mesh libraries among them.
    CHECK(libraries >= 8);
    CHECK(judged >= 18);
    destroyDevice(device);
}

TEST_CASE("an entry whose library carries no reflection is taken to use every reserved buffer", "[metal4]")
{
    CHECK(metal4::reservedBuffers(nullptr) == 0x0F);
}

TEST_CASE("an entry's reserved buffers are each binding its reflection uses, the view and sampler tables included", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    // The ABI fragment entry reads its root, samples a view with a sampler and takes drawId from a varying: `buffer(0)` to
    // `buffer(2)`, and not `buffer(3)`.
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("AbiFragment"), "test.abiFragment"), "shader library");
    core::DeviceCore& core = core::coreOf(device);
    const auto* payload = static_cast<const metal4::LibraryPayload*>(core.pool<ShaderLibrary>().native(library));
    const std::vector<core::ShaderEntryRecord>& entries = core.pool<ShaderLibrary>().lookup(library).record->entries;
    bool found = false;
    for (size_t i = 0; i < entries.size(); ++i)
    {
        if (entries[i].name == "fragmentMain")
        {
            CHECK(payload->reserved[i] == 0x07);
            found = true;
        }
    }
    CHECK(found);
    device.destroy(library);
    destroyDevice(device);
}

TEST_CASE("a pipeline reads drawId when its vertex entry uses buffer(3), and not when the entry only declares it", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    {
        Oracle oracle(device);
        CHECK(pipelineReads(device, oracle.reading));
        CHECK_FALSE(pipelineReads(device, oracle.quiet));
        const ShaderLibrary standard = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
        const std::array colors{ ColorTarget{ .format = Format::RGBA8Unorm } };
        // The standard library's vertex entry declares no `buffer(3)` at all.
        const Pipeline plain = test::requireCreated(
            device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { standard, "vsMain" }, .fragment = { standard, "fsMain" }, .colors = colors, .label = "test.plain" }
            ),
            "pipeline"
        );
        CHECK_FALSE(pipelineReads(device, plain));
    }
    destroyDevice(device);
}

TEST_CASE("a pipeline that reads no drawId writes no record, so a reading draw after it binds its own, direct and lone", "[metal4]")
{
    test::GpuKit kit(2, true, kTracked);
    Oracle oracle(kit.device);
    const std::array<DrawIndirectArgs, 2> args{ DrawIndirectArgs{ .drawId = kFirst, .vertexCount = 3, .instanceCount = 1 },
                                                DrawIndirectArgs{ .drawId = kSecond, .vertexCount = 3, .instanceCount = 1 } };
    const Buffer records = kit.buffer(sizeof(args), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(args)));
    const Addr x = kit.device.address(records);
    const Addr y = x + sizeof(DrawIndirectArgs);
    const Texture target = oracle.target("test.drawIdTarget");
    CommandList list = kit.list(QueueType::Graphics, "test.drawId");
    Oracle::begin(list, target);
    // The reading pipeline drawn from X binds X.
    list.setPipeline(oracle.reading);
    list.drawIndirect(x, 1);
    CHECK(drawOf(list).tableDrawRecord == gpuAddressOf(x));
    // The quiet pipeline drawn from Y, then directly: neither writes, so the table keeps X. The pipeline is set at the draw.
    list.setPipeline(oracle.quiet);
    uint64_t before = callsOf(list);
    list.drawIndirect(y, 1);
    const uint64_t quietCalls = callsOf(list) - before;
    CHECK(drawOf(list).tableDrawRecord == gpuAddressOf(x));
    list.draw(3);
    CHECK(drawOf(list).tableDrawRecord == gpuAddressOf(x));
    // The reading pipeline drawn from Y must write Y, though a draw from Y came before it; then directly, the zero record.
    list.setPipeline(oracle.reading);
    before = callsOf(list);
    list.drawIndirect(y, 1);
    const uint64_t readingCalls = callsOf(list) - before;
    CHECK(drawOf(list).tableDrawRecord == gpuAddressOf(y));
    list.draw(3);
    CHECK(drawOf(list).tableDrawRecord == drawOf(list).zeroRecord);
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    // The quiet draws cover the target, so of the reading draws only the two after them are left: Y's cell and 0's.
    const std::array<uint32_t, 2> left{ kSecond, 0 };
    const std::string differ = differences(kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, kFormat), left);
    INFO(differ);
    CHECK(differ.empty());
    // The pipeline the draw sets and the draw are two calls in both; the reading draw adds the record's setAddress.
    CHECK(quietCalls + 1 == readingCalls);
}

TEST_CASE("a counted draw under a pipeline that reads no drawId replays without writing its record", "[metal4]")
{
    test::GpuKit kit(2, true, kTracked);
    Oracle oracle(kit.device);
    const std::array<DrawIndirectArgs, 2> args{ DrawIndirectArgs{ .drawId = kFirst, .vertexCount = 3, .instanceCount = 1 },
                                                DrawIndirectArgs{ .drawId = kSecond, .vertexCount = 3, .instanceCount = 1 } };
    const Buffer records = kit.buffer(sizeof(args), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(args)));
    const std::array<uint32_t, 1> one{ 1 };
    const Buffer count = kit.buffer(sizeof(one), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(one)));
    const Addr x = kit.device.address(records);
    const Addr y = x + sizeof(DrawIndirectArgs);
    const Texture target = oracle.target("test.drawIdCounted");
    CommandList list = kit.list(QueueType::Graphics, "test.drawIdCounted");
    // Each pass's counted draw replays when the pass ends, so the table is read after each.
    Oracle::begin(list, target);
    list.setPipeline(oracle.reading);
    list.drawIndirect(x, 1, kit.device.address(count));
    list.endRenderPass();
    CHECK(drawOf(list).tableDrawRecord == gpuAddressOf(x));
    const TextureBarrier between{ .texture = target,
                                  .srcStage = Stage::ColorAttachment,
                                  .srcAccess = Access::ColorAttachmentWrite,
                                  .dstStage = Stage::ColorAttachment,
                                  .dstAccess = Access::ColorAttachmentRead | Access::ColorAttachmentWrite,
                                  .oldLayout = Layout::ColorAttachment,
                                  .newLayout = Layout::ColorAttachment };
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Load } };
    const auto again = [&] {
        list.barrier({}, {}, std::array{ between });
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kEdge, kEdge }, .label = "test.pass" });
        list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
        list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
    };
    again();
    list.setPipeline(oracle.quiet);
    list.drawIndirect(y, 1, kit.device.address(count));
    list.endRenderPass();
    CHECK(drawOf(list).tableDrawRecord == gpuAddressOf(x));
    again();
    list.setPipeline(oracle.reading);
    list.drawIndirect(y, 1, kit.device.address(count));
    list.endRenderPass();
    CHECK(drawOf(list).tableDrawRecord == gpuAddressOf(y));
    // Replay takes the pipeline bound at the draw, not the one bound when the pass ends: the reading draw from X, then the
    // quiet pipeline set in the same pass, still writes X.
    again();
    list.setPipeline(oracle.reading);
    list.drawIndirect(x, 1, kit.device.address(count));
    list.setPipeline(oracle.quiet);
    list.endRenderPass();
    CHECK(drawOf(list).tableDrawRecord == gpuAddressOf(x));
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    // The quiet draw covered X's first cell; the reading draws after it landed in Y's and then X's.
    const std::array<uint32_t, 2> left{ kSecond, kFirst };
    const std::string differ = differences(kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, kFormat), left);
    INFO(differ);
    CHECK(differ.empty());
}

TEST_CASE("a pipeline that uses no reserved buffer binds no table, and a reading pipeline after it in the encoder binds it", "[metal4]")
{
    test::GpuKit kit(2, true, kTracked);
    Oracle oracle(kit.device);
    // The quiet pipeline's vertex and fragment entries both declare `buffer(3)` and use it not.
    CHECK_FALSE(stateOf(kit.device, oracle.quiet).usesTable);
    CHECK(stateOf(kit.device, oracle.reading).usesTable);
    const std::array<DrawIndirectArgs, 1> args{ DrawIndirectArgs{ .drawId = kSecond, .vertexCount = 3, .instanceCount = 1 } };
    const Buffer records = kit.buffer(sizeof(args), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(args)));
    const Texture target = oracle.target("test.tableTarget");
    CommandList list = kit.list(QueueType::Graphics, "test.table");
    const metal4::Encoders& encoders = CommandListImpl::of(list).encoders;
    Oracle::begin(list, target);
    list.setPipeline(oracle.quiet);
    list.draw(3);
    CHECK_FALSE(encoders.tableBound());
    // The bind is the encoder's: one call more for the first reading draw than for a second one, which finds it bound.
    list.setPipeline(oracle.reading);
    uint64_t before = callsOf(list);
    list.draw(3);
    const uint64_t first = callsOf(list) - before;
    CHECK(encoders.tableBound());
    list.setPipeline(oracle.quiet);
    list.draw(3);
    list.setPipeline(oracle.reading);
    before = callsOf(list);
    list.draw(3);
    CHECK(callsOf(list) - before + 1 == first);
    list.drawIndirect(kit.device.address(records), 1);
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    // The last quiet draw covered the target, then the reading draws landed in 0's cell and the record's.
    const std::array<uint32_t, 2> left{ 0, kSecond };
    const std::string differ = differences(kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, kFormat), left);
    INFO(differ);
    CHECK(differ.empty());
}
