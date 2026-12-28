//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4PipelineTests.cpp
/// @brief Tests Metal 4 render, mesh and compute pipelines: their payloads, shared depth-stencil states, counts and lifetimes.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Metal4Device.h"
#include "Metal4Pipelines.h"
#include "ShaderList.h"
#include "Support/Backend.h"
#include "Support/Metal4/Metal4Readback.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <Metal/Metal.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr std::array<ColorTarget, 1> kColor = { ColorTarget{ .format = Format::RGBA8Unorm } };

    // Guards `gWarnings`; the message callback may run on any thread.
    std::mutex gMessageMutex;
    std::vector<std::string> gWarnings;

    void collectWarning(MessageSeverity severity, std::string_view message, void*)
    {
        if (severity == MessageSeverity::Warning)
        {
            const std::lock_guard lock(gMessageMutex);
            gWarnings.emplace_back(message);
        }
    }

    // Routes messages to `collectWarning` for its scope and clears the callback on every exit, so a failed creation under it cannot
    // leave the callback set for the next case.
    class WarningScope
    {
      public:
        WarningScope()
        {
            setMessageCallback(collectWarning, nullptr);
        }

        WarningScope(const WarningScope&) = delete;

        WarningScope& operator=(const WarningScope&) = delete;

        ~WarningScope()
        {
            setMessageCallback(nullptr, nullptr);
        }
    };

    // Destroys its device on every exit, so a failed assertion does not leak its counter heaps or native state.
    class DeviceGuard
    {
      public:
        explicit DeviceGuard(Device device) : m_device(device)
        {
        }

        DeviceGuard(const DeviceGuard&) = delete;

        DeviceGuard& operator=(const DeviceGuard&) = delete;

        ~DeviceGuard()
        {
            destroyDevice(m_device);
        }

      private:
        Device m_device;
    };

    ShaderLibrary load(Device& device, std::string_view name)
    {
        return test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile(name), std::string("test.") + std::string(name)), "shader library");
    }

    const metal4::PipelineState& stateOf(Device& device, Pipeline pipeline)
    {
        const auto* state = static_cast<const metal4::PipelineState*>(DeviceImpl::of(device).core.pool<Pipeline>().native(pipeline));
        REQUIRE(state != nullptr);
        return *state;
    }

    Pipeline create(Device& device, const GraphicsPipelineDesc& desc)
    {
        return test::requireCreated(device.createPipeline(desc), "graphics pipeline");
    }

    Pipeline createCompute(Device& device, ShaderLibrary library, std::string_view entry)
    {
        INFO(entry);
        return test::requireCreated(device.createPipeline(ComputePipelineDesc{ .compute = { library, entry }, .label = "test.compute" }), "compute pipeline");
    }

    GraphicsPipelineDesc standardDesc(ShaderLibrary library, const RasterState& raster = {}, const DepthStencilState& depthStencil = {})
    {
        return GraphicsPipelineDesc{
            .vertex = { library, "vsMain" },
            .fragment = { library, "fsMain" },
            .raster = raster,
            .depthStencil = depthStencil,
            .colors = kColor,
            .depthFormat = depthStencil.depthTest || depthStencil.stencilTest ? Format::D32FloatS8 : Format::Undefined,
            .label = "test.standard",
        };
    }

    NS::UInteger retainsOf(const NS::Object* object)
    {
        return object->retainCount();
    }
} // namespace

TEST_CASE("a vertex pipeline's payload holds its raster state, list topology and depth-stencil state", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");

    const Pipeline plain = create(device, standardDesc(library));
    const metal4::PipelineState& base = stateOf(device, plain);
    CHECK(base.kind == core::PipelineKind::Graphics);
    CHECK_FALSE(base.mesh);
    CHECK(base.render != nullptr);
    CHECK(base.compute == nullptr);
    CHECK(base.depthStencil == nullptr);
    CHECK(base.cull == MTL::CullModeNone);
    CHECK(base.winding == MTL::WindingCounterClockwise);
    CHECK(base.fill == MTL::TriangleFillModeFill);
    CHECK(base.depthClip == MTL::DepthClipModeClip);
    CHECK_FALSE(base.depthBias);
    CHECK(base.listType == MTL::PrimitiveTypeTriangle);

    for (const auto& [cull, native] : { std::pair{ CullMode::Front, MTL::CullModeFront }, std::pair{ CullMode::Back, MTL::CullModeBack } })
    {
        const Pipeline culled = create(device, standardDesc(library, { .cull = cull }));
        const metal4::PipelineState& culledState = stateOf(device, culled);
        CHECK(culledState.cull == native);
    }
    const Pipeline clockwise = create(device, standardDesc(library, { .frontFace = FrontFace::Clockwise }));
    const metal4::PipelineState& clockwiseState = stateOf(device, clockwise);
    CHECK(clockwiseState.winding == MTL::WindingClockwise);
    const Pipeline wireframe = create(device, standardDesc(library, { .fill = FillMode::Wireframe }));
    const metal4::PipelineState& wireframeState = stateOf(device, wireframe);
    CHECK(wireframeState.fill == MTL::TriangleFillModeLines);
    const Pipeline clamped = create(device, standardDesc(library, { .depthClip = false }));
    const metal4::PipelineState& clampedState = stateOf(device, clamped);
    CHECK(clampedState.depthClip == MTL::DepthClipModeClamp);
    const Pipeline biased = create(device, standardDesc(library, { .depthBias = true }));
    const metal4::PipelineState& biasedState = stateOf(device, biased);
    CHECK(biasedState.depthBias);
    for (const auto& [primitive, native] : { std::pair{ PrimitiveClass::Point, MTL::PrimitiveTypePoint },
                                             std::pair{ PrimitiveClass::Line, MTL::PrimitiveTypeLine },
                                             std::pair{ PrimitiveClass::Triangle, MTL::PrimitiveTypeTriangle } })
    {
        GraphicsPipelineDesc desc = standardDesc(library);
        desc.primitive = primitive;
        desc.vertex = { library, primitive == PrimitiveClass::Point ? "vsPointsMain" : "vsMain" };
        const metal4::PipelineState& state = stateOf(device, create(device, desc));
        CHECK(state.listType == native);
        // Each has a fragment entry, which may read the front face; a point has one vertex, so no order of its vertices
        // decides its face, and a point pipeline sends no winding.
        CHECK(state.setsWinding == (primitive != PrimitiveClass::Point));
    }
    // Not even when it culls and tests stencil.
    const StencilFaceState replace{ .pass = StencilOp::Replace };
    GraphicsPipelineDesc points = standardDesc(library, { .cull = CullMode::Back }, { .stencilTest = true, .front = replace, .back = replace });
    points.primitive = PrimitiveClass::Point;
    points.vertex = { library, "vsPointsMain" };
    const Pipeline pointed = create(device, points);
    const metal4::PipelineState& pointedState = stateOf(device, pointed);
    CHECK_FALSE(pointedState.setsWinding);
    const DepthStencilState tested{ .depthTest = true, .depthWrite = true };
    const metal4::PipelineState& depth = stateOf(device, create(device, standardDesc(library, {}, tested)));
    CHECK(depth.depthStencil != nullptr);
    CHECK(depth.depthStencil == DeviceImpl::of(device).depthStencils.get(DeviceImpl::of(device).device, tested, DeviceImpl::of(device).core.counts()));
    destroyDevice(device);
}

TEST_CASE("pipelines with equal depth-stencil states share one native state, and one testing neither has none", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    const DepthStencilState depth{ .depthTest = true, .depthWrite = true };
    const DepthStencilState less{ .depthTest = true, .depthWrite = true, .depthCompare = CompareOp::Less };
    const DepthStencilState stencil{
        .stencilTest = true,
        .stencilReadMask = 0x0F,
        .stencilWriteMask = 0xF0,
        .front = { .pass = StencilOp::Replace, .compare = CompareOp::Equal },
        .back = { .fail = StencilOp::Invert, .compare = CompareOp::NotEqual },
    };

    const uint64_t createsBefore = device.counters().nativeCreateCalls;
    MTL::DepthStencilState* first = stateOf(device, create(device, standardDesc(library, {}, depth))).depthStencil;
    MTL::DepthStencilState* second = stateOf(device, create(device, standardDesc(library, { .cull = CullMode::Back }, depth))).depthStencil;
    MTL::DepthStencilState* other = stateOf(device, create(device, standardDesc(library, {}, less))).depthStencil;
    MTL::DepthStencilState* stenciled = stateOf(device, create(device, standardDesc(library, {}, stencil))).depthStencil;
    CHECK(first != nullptr);
    CHECK(first == second);
    CHECK(other != nullptr);
    CHECK(other != first);
    CHECK(stenciled != nullptr);
    CHECK(stenciled != first);
    CHECK(stenciled != other);
    const Pipeline plainAgain = create(device, standardDesc(library));
    const metal4::PipelineState& plainAgainState = stateOf(device, plainAgain);
    CHECK(plainAgainState.depthStencil == nullptr);
    // A depth format alone tests nothing.
    GraphicsPipelineDesc untested = standardDesc(library);
    untested.depthFormat = Format::D32Float;
    const Pipeline untestedFirst = create(device, untested);
    const metal4::PipelineState& untestedFirstState = stateOf(device, untestedFirst);
    CHECK(untestedFirstState.depthStencil == nullptr);
    // A bind of a pipeline that tests nothing sends the device's untested state, Metal's default as an object; one that tests
    // something sends its own.
    REQUIRE(impl.depthStencils.untested() != nullptr);
    const Pipeline untestedAgain = create(device, untested);
    const metal4::PipelineState& untestedAgainState = stateOf(device, untestedAgain);
    CHECK(untestedAgainState.boundDepthStencil == impl.depthStencils.untested());
    const Pipeline testedAgain = create(device, standardDesc(library, {}, depth));
    const metal4::PipelineState& testedAgainState = stateOf(device, testedAgain);
    CHECK(testedAgainState.boundDepthStencil == first);
    CHECK(impl.depthStencils.size() == 3);
    // Eight pipelines, and one native creation for each of the three distinct states the cache missed; the untested state was
    // made with the device.
    CHECK(device.counters().nativeCreateCalls == createsBefore + 8 + 3);
    destroyDevice(device);
}

TEST_CASE("the depth-stencil cache counts each native creation and release", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    core::DeviceCounts counts;
    metal4::DepthStencilCache cache;
    {
        const metal4::AutoreleasePool pool;
        const DepthStencilState depth{ .depthTest = true };
        CHECK(cache.get(DeviceImpl::of(device).device, depth, counts) == cache.get(DeviceImpl::of(device).device, depth, counts));
        CHECK(cache.get(DeviceImpl::of(device).device, { .depthTest = true, .depthCompare = CompareOp::Less }, counts) != nullptr);
        CHECK(cache.get(DeviceImpl::of(device).device, {}, counts) == nullptr);
        CHECK(cache.untested() == nullptr);
        CHECK(cache.create(DeviceImpl::of(device).device, counts).has_value());
        CHECK(cache.untested() != nullptr);
    }
    CHECK(core::DeviceCounts::read(counts.nativeCreateCalls) == 3);
    {
        const metal4::AutoreleasePool pool;
        cache.release(counts);
    }
    CHECK(core::DeviceCounts::read(counts.nativeCreateCalls) == 6);
    CHECK(cache.size() == 0);
    CHECK(cache.untested() == nullptr);
    destroyDevice(device);
}

TEST_CASE("a compute pipeline's payload holds the library's threadgroup size", "[metal4]")
{
    REQUIRE(kMetalLibrariesBuilt);
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary library = load(device, "AbiCompute");
    const metal4::PipelineState& state = stateOf(device, createCompute(device, library, "computeMain"));
    CHECK(state.kind == core::PipelineKind::Compute);
    CHECK(state.compute != nullptr);
    CHECK(state.render == nullptr);
    CHECK(state.depthStencil == nullptr);
    CHECK(state.computeThreads.width == 1);
    CHECK(state.computeThreads.height == 1);
    CHECK(state.computeThreads.depth == 1);
    destroyDevice(device);
}

TEST_CASE("a mesh pipeline holds the object and mesh sizes of its library", "[metal4]")
{
    REQUIRE(kMetalLibrariesBuilt);
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary library = load(device, "AbiMesh");
    const metal4::PipelineState& state =
        stateOf(device, create(device, GraphicsPipelineDesc{ .task = { library, "taskMain" }, .mesh = { library, "meshMain" }, .label = "test.mesh" }));
    CHECK(state.kind == core::PipelineKind::Graphics);
    CHECK(state.mesh);
    CHECK(state.render != nullptr);
    CHECK(state.objectThreads.width == 1);
    CHECK(state.objectThreads.height == 1);
    CHECK(state.objectThreads.depth == 1);
    CHECK(state.meshThreads.width == 3);
    CHECK(state.meshThreads.height == 1);
    CHECK(state.meshThreads.depth == 1);
    destroyDevice(device);
}

TEST_CASE("every conformance entry makes a pipeline", "[metal4]")
{
    REQUIRE(kMetalLibrariesBuilt);
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary textures = load(device, "AbiTextures");
    for (const std::string_view entry : { "texture1DMain",
                                          "texture1DArrayMain",
                                          "texture2DMain",
                                          "texture2DArrayMain",
                                          "texture3DMain",
                                          "textureCubeMain",
                                          "textureCubeArrayMain",
                                          "compareMain",
                                          "texture2DMSMain",
                                          "texture2DMSArrayMain",
                                          "texture2DMSSizeMain",
                                          "texture2DMSArraySizeMain",
                                          "rwTexture1DMain",
                                          "rwTexture1DArrayMain",
                                          "rwTexture2DMain",
                                          "rwTexture2DArrayMain",
                                          "rwTexture3DMain" })
    {
        createCompute(device, textures, entry);
    }
    createCompute(device, load(device, "AbiCompute"), "computeMain");
    // Every overload of readSample and multisampleSize at every element width.
    const ShaderLibrary multisample = load(device, "AbiMultisample");
    for (const std::string_view shape : { "ms2D", "ms2DArray" })
    {
        for (const std::string_view element : { "Float", "Float2", "Float3", "Float4", "Uint", "Uint2", "Uint4" })
        {
            createCompute(device, multisample, std::format("{}{}Main", shape, element));
        }
    }

    // A void vertex entry with a color target and no depth, and with a depth format: `noposition` keeps rasterization off.
    const ShaderLibrary vertex = load(device, "AbiVertex");
    create(device, GraphicsPipelineDesc{ .vertex = { vertex, "vertexMain" }, .colors = kColor, .label = "test.abiVertex" });
    create(device, GraphicsPipelineDesc{ .vertex = { vertex, "vertexMain" }, .depthFormat = Format::D32Float, .label = "test.abiVertexDepth" });
    const ShaderLibrary mesh = load(device, "AbiMesh");
    create(device, GraphicsPipelineDesc{ .task = { mesh, "taskMain" }, .mesh = { mesh, "meshMain" }, .colors = kColor, .label = "test.abiMesh" });

    const ShaderLibrary standard = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    // A vertex entry with a position output rasterizes even without a fragment entry or depth format.
    create(device, GraphicsPipelineDesc{ .vertex = { standard, "vsMain" }, .colors = kColor, .label = "test.vsOnly" });
    create(device, GraphicsPipelineDesc{ .vertex = { standard, "vsMain" }, .depthFormat = Format::D32Float, .label = "test.depthOnly" });
    create(device, GraphicsPipelineDesc{ .mesh = { standard, "msMain" }, .colors = kColor, .label = "test.msOnly" });
    createCompute(device, standard, "csMain");
    create(device, standardDesc(standard));
    const metal4::PipelineState& full = stateOf(
        device,
        create(
            device,
            GraphicsPipelineDesc{
                .task = { standard, "tsMain" }, .mesh = { standard, "msMain" }, .fragment = { standard, "fsMain" }, .colors = kColor, .label = "test.meshFull" }
        )
    );
    CHECK(full.mesh);
    CHECK(full.objectThreads.width == 1);
    CHECK(full.meshThreads.width == 1);

    // Four samples on a resolvable color format, and a depth-stencil format with both tests.
    GraphicsPipelineDesc multisampled = standardDesc(standard);
    multisampled.samples = 4;
    create(device, multisampled);
    create(device, standardDesc(standard, {}, { .depthTest = true, .stencilTest = true, .front = { .pass = StencilOp::IncrementWrap } }));
    destroyDevice(device);
}

TEST_CASE("createPipeline counts the pipeline and its compile time", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    const Counters before = device.counters();
    create(device, standardDesc(library));
    const Counters graphics = device.counters();
    CHECK(graphics.pipelinesCreated == before.pipelinesCreated + 1);
    CHECK(graphics.pipelineCompileNanoseconds > before.pipelineCompileNanoseconds);
    createCompute(device, library, "csMain");
    const Counters compute = device.counters();
    CHECK(compute.pipelinesCreated == graphics.pipelinesCreated + 1);
    CHECK(compute.pipelineCompileNanoseconds > graphics.pipelineCompileNanoseconds);
    destroyDevice(device);
}

TEST_CASE("four threads create pipelines at once and share depth-stencil states", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    const DepthStencilState depth{ .depthTest = true, .depthWrite = true };
    std::array<std::vector<Pipeline>, 4> created;
    std::vector<std::thread> threads;
    for (size_t t = 0; t < created.size(); ++t)
    {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 4; ++i)
            {
                const Result<Pipeline> pipeline = device.createPipeline(standardDesc(library, {}, depth));
                if (pipeline)
                {
                    created[t].push_back(*pipeline);
                }
                const Result<Pipeline> compute = device.createPipeline(ComputePipelineDesc{ .compute = { library, "csMain" } });
                if (compute)
                {
                    created[t].push_back(*compute);
                }
            }
        });
    }
    for (std::thread& thread : threads)
    {
        thread.join();
    }
    MTL::DepthStencilState* shared = nullptr;
    for (const std::vector<Pipeline>& pipelines : created)
    {
        CHECK(pipelines.size() == 8);
        for (const Pipeline pipeline : pipelines)
        {
            const metal4::PipelineState& state = stateOf(device, pipeline);
            if (state.kind == core::PipelineKind::Graphics)
            {
                shared = shared == nullptr ? state.depthStencil : shared;
                CHECK(state.depthStencil == shared);
            }
            device.destroy(pipeline);
        }
    }
    CHECK(shared != nullptr);
    CHECK(DeviceImpl::of(device).depthStencils.size() == 1);
    destroyDevice(device);
}

TEST_CASE("a destroyed pipeline is released when its frame retires; device teardown releases the depth-stencil states", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    core::DeviceCore& core = DeviceImpl::of(device).core;
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    const size_t before = core.pool<Pipeline>().liveCount();
    const Pipeline pipeline = create(device, standardDesc(library, {}, { .depthTest = true }));
    const metal4::PipelineState& state = stateOf(device, pipeline);
    MTL::RenderPipelineState* render = state.render->retain();
    MTL::DepthStencilState* depthStencil = state.depthStencil->retain();
    const NS::UInteger renderHeld = retainsOf(render);
    const NS::UInteger depthStencilHeld = retainsOf(depthStencil);
    CHECK(core.pool<Pipeline>().liveCount() == before + 1);

    device.destroy(pipeline);
    for (int frame = 0; frame < 3; ++frame)
    {
        device.beginFrame();
        device.endFrame();
    }
    CHECK(core.pool<Pipeline>().liveCount() == before);
    CHECK(retainsOf(render) == renderHeld - 1);
    // The cache keeps the depth-stencil state after its pipeline retires, for the next pipeline that tests the same.
    CHECK(retainsOf(depthStencil) == depthStencilHeld);

    destroyDevice(device);
    CHECK(retainsOf(depthStencil) == depthStencilHeld - 1);
    render->release();
    depthStencil->release();
}

TEST_CASE("a pipeline whose fragment reads a varying its vertex does not write is DriverFailure", "[metal4]")
{
    REQUIRE(kMetalLibrariesBuilt);
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary standard = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    const ShaderLibrary fragment = load(device, "AbiFragment");
    const size_t before = DeviceImpl::of(device).core.pool<Pipeline>().liveCount();
    const Result<Pipeline> pipeline = device.createPipeline(
        GraphicsPipelineDesc{ .vertex = { standard, "vsMain" }, .fragment = { fragment, "fragmentMain" }, .colors = kColor, .label = "test.mismatch" }
    );
    REQUIRE_FALSE(pipeline.has_value());
    CHECK(pipeline.error().category == ErrorCategory::DriverFailure);
    CHECK_THAT(pipeline.error().message, Catch::Matchers::ContainsSubstring("the pipeline \"test.mismatch\" was not created"));
    CHECK(DeviceImpl::of(device).core.pool<Pipeline>().liveCount() == before);
    destroyDevice(device);
}

TEST_CASE("a mesh pipeline with color targets, a depth format and no fragment entry is DriverFailure", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary standard = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    const Result<Pipeline> refused = device.createPipeline(
        GraphicsPipelineDesc{ .mesh = { standard, "msMain" }, .colors = kColor, .depthFormat = Format::D32Float, .label = "test.meshColorsDepth" }
    );
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().category == ErrorCategory::DriverFailure);
    CHECK_THAT(refused.error().message, Catch::Matchers::ContainsSubstring("needs a fragment entry"));
    // Without colors, or without depth, the same entry makes a pipeline.
    create(device, GraphicsPipelineDesc{ .mesh = { standard, "msMain" }, .depthFormat = Format::D32Float, .label = "test.meshDepth" });
    create(device, GraphicsPipelineDesc{ .mesh = { standard, "msMain" }, .colors = kColor, .label = "test.meshColors" });
    destroyDevice(device);
}

TEST_CASE("color targets reach the descriptor with their write masks, blend factors and operations", "[metal4]")
{
    const std::array<ColorTarget, 3> targets = {
        ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::R },
        ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::A },
        ColorTarget{ .format = Format::RGBA16Float,
                     .blend = { .enable = true,
                                .srcColor = BlendFactor::SrcAlpha,
                                .dstColor = BlendFactor::OneMinusSrcAlpha,
                                .colorOp = BlendOp::ReverseSubtract,
                                .srcAlpha = BlendFactor::Constant,
                                .dstAlpha = BlendFactor::OneMinusConstant,
                                .alphaOp = BlendOp::Max },
                     .writeMask = ColorWriteMask::R | ColorWriteMask::A },
    };
    {
        const metal4::AutoreleasePool pool;
        MTL4::RenderPipelineDescriptor* descriptor = MTL4::RenderPipelineDescriptor::alloc()->init();
        metal4::describeColors(descriptor->colorAttachments(), targets);
        MTL4::RenderPipelineColorAttachmentDescriptor* red = descriptor->colorAttachments()->object(0);
        CHECK(red->pixelFormat() == MTL::PixelFormatRGBA8Unorm);
        CHECK(red->writeMask() == MTL::ColorWriteMaskRed);
        CHECK(red->blendingState() == MTL4::BlendStateDisabled);
        MTL4::RenderPipelineColorAttachmentDescriptor* alpha = descriptor->colorAttachments()->object(1);
        CHECK(alpha->writeMask() == MTL::ColorWriteMaskAlpha);
        MTL4::RenderPipelineColorAttachmentDescriptor* blended = descriptor->colorAttachments()->object(2);
        CHECK(blended->pixelFormat() == MTL::PixelFormatRGBA16Float);
        CHECK(blended->writeMask() == (MTL::ColorWriteMaskRed | MTL::ColorWriteMaskAlpha));
        CHECK(blended->blendingState() == MTL4::BlendStateEnabled);
        CHECK(blended->sourceRGBBlendFactor() == MTL::BlendFactorSourceAlpha);
        CHECK(blended->destinationRGBBlendFactor() == MTL::BlendFactorOneMinusSourceAlpha);
        CHECK(blended->rgbBlendOperation() == MTL::BlendOperationReverseSubtract);
        CHECK(blended->sourceAlphaBlendFactor() == MTL::BlendFactorBlendColor);
        CHECK(blended->destinationAlphaBlendFactor() == MTL::BlendFactorOneMinusBlendColor);
        CHECK(blended->alphaBlendOperation() == MTL::BlendOperationMax);
        descriptor->release();
    }
    // Metal accepts the same targets in a pipeline.
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    GraphicsPipelineDesc desc = standardDesc(library);
    desc.colors = targets;
    create(device, desc);
    destroyDevice(device);
}

TEST_CASE("a compute pipeline wave size inside the reported limits yields no warning, and one outside names the label, width and limits", "[metal4]")
{
    CHECK(metal4::waveSizeWarning(4, 4, 64, "test.compute").empty());
    CHECK(metal4::waveSizeWarning(32, 4, 64, "test.compute").empty());
    CHECK(metal4::waveSizeWarning(64, 4, 64, "test.compute").empty());

    const std::string below = metal4::waveSizeWarning(2, 4, 64, "test.narrow");
    CHECK(below == "the compute pipeline \"test.narrow\" has threadExecutionWidth 2, outside the reported wave size range 4 to 64");

    const std::string above = metal4::waveSizeWarning(128, 4, 64, "test.wide");
    CHECK(above == "the compute pipeline \"test.wide\" has threadExecutionWidth 128, outside the reported wave size range 4 to 64");
}

TEST_CASE("a Metal 4 device reports waveOps with wave sizes 4 to 64 and creates a compute pipeline with no warning", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const DeviceGuard guard(device);
    const Capabilities& caps = device.capabilities();
    CHECK(caps.waveOps);
    CHECK(caps.limits.minWaveSize == 4);
    CHECK(caps.limits.maxWaveSize == 64);

    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    {
        const std::lock_guard lock(gMessageMutex);
        gWarnings.clear();
    }
    Pipeline pipeline{};
    {
        const WarningScope scope;
        pipeline = createCompute(device, library, "csMain");
    }
    {
        const std::lock_guard lock(gMessageMutex);
        CHECK(gWarnings.empty());
    }
    device.destroy(pipeline);
    device.destroy(library);
}

TEST_CASE("a compute pipeline whose wave size lies outside the reported limits succeeds with one warning, fresh or from a saved cache", "[metal4]")
{
    constexpr std::string_view kLabel = "test.waveWarning";

    for (const bool cached : { false, true })
    {
        INFO((cached ? "served from a saved pipeline cache" : "compiled without a pipeline cache"));
        std::vector<std::byte> blob;
        if (cached)
        {
            Device recorder = test::requireCreated(createDevice({ .pipelineCacheData = true }), "device");
            const DeviceGuard recorderGuard(recorder);
            const ShaderLibrary recordedLibrary = test::requireCreated(recorder.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
            const ComputePipelineDesc desc{ .compute = { recordedLibrary, "csMain" }, .label = kLabel };
            const Pipeline recorded = test::requireCreated(recorder.createPipeline(desc), "compute pipeline");
            blob = test::requireCreated(recorder.pipelineCacheData(), "pipeline cache data");
            recorder.destroy(recorded);
            recorder.destroy(recordedLibrary);
        }

        Device device = test::requireCreated(createDevice({ .pipelineCache = blob, .pipelineCacheData = false }), "device");
        const DeviceGuard guard(device);
        Limits& limits = DeviceImpl::of(device).core.capabilities().limits;
        limits.minWaveSize = 1;
        limits.maxWaveSize = 1;

        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
        {
            const std::lock_guard lock(gMessageMutex);
            gWarnings.clear();
        }
        Pipeline pipeline{};
        {
            const WarningScope scope;
            const ComputePipelineDesc desc{ .compute = { library, "csMain" }, .label = kLabel };
            pipeline = test::requireCreated(device.createPipeline(desc), "compute pipeline");
        }

        std::vector<std::string> warnings;
        {
            const std::lock_guard lock(gMessageMutex);
            warnings = gWarnings;
        }
        if (cached)
        {
            CHECK(device.counters().pipelineCacheHits == 1);
        }
        const metal4::PipelineState& state = stateOf(device, pipeline);
        REQUIRE(state.compute != nullptr);
        const uint64_t width = state.compute->threadExecutionWidth();
        REQUIRE(warnings.size() == 1);
        CHECK_THAT(warnings[0], Catch::Matchers::ContainsSubstring(std::string(kLabel)));
        CHECK_THAT(warnings[0], Catch::Matchers::ContainsSubstring(std::format("threadExecutionWidth {}, ", width)));
        CHECK_THAT(warnings[0], Catch::Matchers::ContainsSubstring("range 1 to 1"));

        device.destroy(pipeline);
        device.destroy(library);
    }
}

TEST_CASE("vertex pipelines without a fragment entry compile once for every combination of position and depth format", "[metal4]")
{
    REQUIRE(kMetalLibrariesBuilt);
    constexpr uint32_t kEdge = 16;
    constexpr uint32_t kVertices = 3;
    constexpr float kCleared = 0.25f;
    constexpr float kDrawn = 0.0f; // `Standard::vsMain` emits clip-space z = 0.

    struct VertexRoot
    {
        Addr output;
        uint32_t lowestVertex;
        uint32_t verticesPerInstance;
        uint32_t lowestDraw;
        uint32_t verticesPerDraw;
        uint32_t drawCount;
        uint32_t pad;
    };

    const auto createOnce = [](Device& device, bool record, const GraphicsPipelineDesc& desc) {
        const uint64_t unrecordedBefore = DeviceImpl::of(device).unrecordedPipelineCreations.load();
        const uint64_t compilerBefore = DeviceImpl::of(device).compilerPipelineCreations.load();
        const Pipeline pipeline = create(device, desc);
        CHECK(DeviceImpl::of(device).unrecordedPipelineCreations.load() == unrecordedBefore + (record ? 1u : 0u));
        CHECK(DeviceImpl::of(device).compilerPipelineCreations.load() == compilerBefore + 1u);
        return pipeline;
    };

    for (const bool record : { false, true })
    {
        INFO((record ? "recording" : "not recording"));
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = record }), "device");
        const DeviceGuard guard(device);
        const ShaderLibrary standard = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "standard library");
        const ShaderLibrary abiVertex = load(device, "AbiVertex");
        const DepthStencilState writeDepth{ .depthTest = true, .depthWrite = true, .depthCompare = CompareOp::Always };

        // All four combinations of (position or not) and (depth format or not), with no fragment entry.
        const Pipeline posNoDepth =
            createOnce(device, record, GraphicsPipelineDesc{ .vertex = { standard, "vsMain" }, .colors = kColor, .label = "test.posNoDepth" });
        const Pipeline posDepth = createOnce(
            device,
            record,
            GraphicsPipelineDesc{ .vertex = { standard, "vsMain" }, .depthStencil = writeDepth, .depthFormat = Format::D32Float, .label = "test.posDepth" }
        );
        const Pipeline voidNoDepth =
            createOnce(device, record, GraphicsPipelineDesc{ .vertex = { abiVertex, "vertexMain" }, .colors = kColor, .label = "test.voidNoDepth" });
        const Pipeline voidDepth = createOnce(
            device,
            record,
            GraphicsPipelineDesc{
                .vertex = { abiVertex, "vertexMain" }, .depthStencil = writeDepth, .depthFormat = Format::D32Float, .label = "test.voidDepth" }
        );

        constexpr std::array<uint32_t, 4> kUntouched{ 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu };
        const std::vector<std::array<uint32_t, 4>> untouched(kVertices, kUntouched);
        const Buffer voidNoDepthOut = test::requireCreated(
            device.createBuffer(
                BufferDesc{
                    .size = untouched.size() * sizeof(untouched[0]), .memory = Memory::Gpu, .usage = BufferUsage::ShaderWrite, .label = "test.voidNoDepthOut" },
                std::as_bytes(std::span(untouched))
            ),
            "void no-depth output buffer"
        );
        const Buffer voidDepthOut = test::requireCreated(
            device.createBuffer(
                BufferDesc{
                    .size = untouched.size() * sizeof(untouched[0]), .memory = Memory::Gpu, .usage = BufferUsage::ShaderWrite, .label = "test.voidDepthOut" },
                std::as_bytes(std::span(untouched))
            ),
            "void depth output buffer"
        );
        const Texture color = test::requireCreated(
            device.createTexture(
                TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.color" }
            ),
            "color texture"
        );
        std::array<Texture, 2> depths{};
        for (Texture& depth : depths)
        {
            depth = test::requireCreated(
                device.createTexture(
                    TextureDesc{ .format = Format::D32Float, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::DepthStencil, .label = "test.depth" }
                ),
                "depth texture"
            );
        }
        const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");

        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.vertexOnlyDraws");
        test::transition(list, color, Layout::Undefined, Layout::ColorAttachment);
        const std::array<ColorAttachment, 1> colorAttachments{ ColorAttachment{ .texture = color, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = colorAttachments, .area = { 0, 0, kEdge, kEdge }, .label = "test.colorPass" });
        list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
        list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
        list.setPipeline(posNoDepth);
        list.draw(kVertices);
        list.setPipeline(voidNoDepth);
        list.pushRoot(VertexRoot{ .output = device.address(voidNoDepthOut), .verticesPerInstance = kVertices });
        list.draw(kVertices);
        list.endRenderPass();

        const std::array<Pipeline, 2> depthPipelines{ posDepth, voidDepth };
        for (size_t i = 0; i < depths.size(); ++i)
        {
            test::transition(list, depths[i], Layout::Undefined, Layout::DepthStencilWrite);
            list.beginRenderPass(
                RenderPassDesc{
                    .depth = { .texture = depths[i], .load = LoadOp::Clear, .clearDepth = kCleared },
                    .area = { 0, 0, kEdge, kEdge },
                    .label = "test.depthPass",
                }
            );
            list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
            list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
            list.setPipeline(depthPipelines[i]);
            if (i == 1)
            {
                list.pushRoot(VertexRoot{ .output = device.address(voidDepthOut), .verticesPerInstance = kVertices });
            }
            list.draw(kVertices);
            list.endRenderPass();
            test::transition(list, depths[i], Layout::DepthStencilWrite, Layout::CopySrc);
        }
        list.end();
        const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
        device.queue(QueueType::Graphics).submit(std::array{ list }, {}, signal);
        const bool waited = device.wait(signal[0], UINT64_MAX);
        device.endFrame();
        REQUIRE(waited);

        std::vector<std::array<uint32_t, 4>> expected(kVertices);
        for (uint32_t vertex = 0; vertex < kVertices; ++vertex)
        {
            expected[vertex] = { vertex, 0, 0, 0 };
        }
        CHECK(std::ranges::equal(test::readBuffer(device, voidNoDepthOut), std::as_bytes(std::span(expected))));
        CHECK(std::ranges::equal(test::readBuffer(device, voidDepthOut), std::as_bytes(std::span(expected))));

        const std::array<float, 2> expectedDepth{ kDrawn, kCleared };
        for (size_t i = 0; i < depths.size(); ++i)
        {
            const std::vector<std::byte> bytes = test::readTexture(device, depths[i], 0, 0);
            std::vector<float> values(size_t{ kEdge } * kEdge);
            REQUIRE(bytes.size() == values.size() * sizeof(float));
            std::memcpy(values.data(), bytes.data(), bytes.size());
            INFO(i);
            CHECK(std::ranges::count_if(values, [want = expectedDepth[i]](float value) { return value != want; }) == 0);
        }
    }
}

TEST_CASE("a void vertex entry whose library omits its noposition line fails with DriverFailure after one refused creation", "[metal4]")
{
    REQUIRE(kMetalLibrariesBuilt);
    std::vector<std::byte> blob = test::shaderLibraryFile("AbiVertex");
    constexpr std::string_view kLine = "noposition vertexMain\n";
    const std::string_view text(reinterpret_cast<const char*>(blob.data()), blob.size());
    const size_t at = text.find(kLine);
    REQUIRE(at != std::string_view::npos);
    blob.erase(blob.begin() + static_cast<std::ptrdiff_t>(at), blob.begin() + static_cast<std::ptrdiff_t>(at + kLine.size()));

    for (const bool record : { false, true })
    {
        INFO((record ? "recording" : "not recording"));
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = record }), "device");
        const DeviceGuard guard(device);
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "test.missingNoPositionLib"), "shader library");
        const uint64_t unrecordedBefore = DeviceImpl::of(device).unrecordedPipelineCreations.load();
        const uint64_t compilerBefore = DeviceImpl::of(device).compilerPipelineCreations.load();
        const Result<Pipeline> refused =
            device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vertexMain" }, .colors = kColor, .label = "test.missingNoPosition" });
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().category == ErrorCategory::DriverFailure);
        CHECK_THAT(refused.error().message, Catch::Matchers::StartsWith("the pipeline \"test.missingNoPosition\" was not created: "));
        CHECK_THAT(refused.error().message, !Catch::Matchers::ContainsSubstring("with rasterization "));
        CHECK(DeviceImpl::of(device).unrecordedPipelineCreations.load() == unrecordedBefore + (record ? 1u : 0u));
        CHECK(DeviceImpl::of(device).compilerPipelineCreations.load() == compilerBefore + (record ? 0u : 1u));
        const Counters counters = device.counters();
        CHECK(counters.pipelinesCreated == 0);
        CHECK(counters.pipelineCacheHits == 0);
        CHECK(counters.pipelineCacheMisses == 0);
        device.destroy(library);
    }
}
