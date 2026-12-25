//----------------------------------------------------------------------------------------------------------------------
/// @file PipelineDeathTests.cpp
/// @brief Death tests for the valid-usage rules of shader libraries and pipelines, and for the pipeline sites of the format rules.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Support/Backend.h"
#include "Support/Death.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    // Creates a pipeline of `gridMain`, which declares a threadgroup of 8 by 4 by 2, on a device whose group limits are
    // lowered to `total` threads and `axes`: a shader above a device's own limits does not compile.
    void createGridUnder(uint32_t total, std::array<uint32_t, 3> axes)
    {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::shaderLibraryFile("DispatchOracle");
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        // Lowered after the load, so only createPipeline sees them.
        Limits& limits = core::coreOf(device).capabilities().limits;
        limits.maxThreadsPerGroup = total;
        for (size_t axis = 0; axis < 3; ++axis)
        {
            limits.maxGroupSize[axis] = axes[axis];
        }
        (void)device.createPipeline(ComputePipelineDesc{ .compute = { library, "gridMain" } });
    }
} // namespace

TEST_CASE("VU-rojo-pipeline-0001 a stage names an empty entry point", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0001", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        (void)device.createPipeline(ComputePipelineDesc{ .compute = { library, "" } });
    });
}

TEST_CASE("VU-rojo-pipeline-0002 a stage names an entry point of another stage", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0002", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        (void)device.createPipeline(ComputePipelineDesc{ .compute = { library, "vsMain" } });
    });
}

TEST_CASE("VU-rojo-pipeline-0003 loadShaderLibrary is given an empty blob", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        (void)device.loadShaderLibrary({}, "death.library");
    });
}

TEST_CASE("VU-rojo-format-0003 a color target format cannot be an attachment", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        FormatCapabilities capabilities = device.formatCapabilities(Format::RGBA8Unorm);
        capabilities.colorAttachment = false;
        core::coreOf(device).setFormatCapabilities(Format::RGBA8Unorm, capabilities);
        const std::array<ColorTarget, 1> colors{ ColorTarget{ .format = Format::RGBA8Unorm } };
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .colors = colors });
    });
}

TEST_CASE("VU-rojo-format-0003 blending is enabled for a format that cannot blend", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        FormatCapabilities capabilities = device.formatCapabilities(Format::RGBA8Unorm);
        capabilities.blend = false;
        core::coreOf(device).setFormatCapabilities(Format::RGBA8Unorm, capabilities);
        const std::array<ColorTarget, 1> colors{ ColorTarget{ .format = Format::RGBA8Unorm, .blend = { .enable = true } } };
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .colors = colors });
    });
}

TEST_CASE("VU-rojo-format-0003 blending is enabled for an unsigned-integer color target", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        // Chapter 15 never blends an unsigned-integer format, so no capability is withdrawn here.
        const std::array<ColorTarget, 1> colors{ ColorTarget{ .format = Format::RGBA8Uint, .blend = { .enable = true } } };
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .colors = colors });
    });
}

TEST_CASE("VU-rojo-pipeline-0006 conservative rasterization is requested without the capability", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0006", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        core::coreOf(device).capabilities().conservativeRaster = false;
        GraphicsPipelineDesc desc{ .vertex = { library, "vsMain" } };
        desc.raster.conservative = true;
        (void)device.createPipeline(desc);
    });
}

TEST_CASE("VU-rojo-pipeline-0026 conservative rasterization is requested for lines", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0026", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        // The capability is forced on, so the primitive class alone is wrong, on a backend that reports none too.
        core::coreOf(device).capabilities().conservativeRaster = true;
        GraphicsPipelineDesc desc{ .vertex = { library, "vsMain" }, .primitive = PrimitiveClass::Line };
        desc.raster.conservative = true;
        (void)device.createPipeline(desc);
    });
}

TEST_CASE("VU-rojo-pipeline-0027 a mesh pipeline is created without meshTasks", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0027", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        core::coreOf(device).capabilities().meshTasks = false;
        (void)device.createPipeline(GraphicsPipelineDesc{ .mesh = { library, "msMain" } });
    });
}

TEST_CASE("VU-rojo-pipeline-0028 wireframe fill is requested without the capability", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0028", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        core::coreOf(device).capabilities().wireframe = false;
        GraphicsPipelineDesc desc{ .vertex = { library, "vsMain" } };
        desc.raster.fill = FillMode::Wireframe;
        (void)device.createPipeline(desc);
    });
}

TEST_CASE("VU-rojo-pipeline-0007 depthWrite is set without depthTest", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0007", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        GraphicsPipelineDesc desc{ .vertex = { library, "vsMain" }, .depthFormat = Format::D32Float };
        desc.depthStencil.depthWrite = true;
        (void)device.createPipeline(desc);
    });
}

TEST_CASE("VU-rojo-pipeline-0008 a graphics pipeline has neither vertex nor mesh", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0008", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        (void)device.createPipeline(GraphicsPipelineDesc{ .fragment = { library, "fsMain" } });
    });
}

TEST_CASE("VU-rojo-pipeline-0008 a graphics pipeline has both vertex and mesh", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0008", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .mesh = { library, "msMain" } });
    });
}

TEST_CASE("VU-rojo-pipeline-0009 a task entry is present without a mesh entry", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0009", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .task = { library, "tsMain" } });
    });
}

TEST_CASE("VU-rojo-pipeline-0010 a pipeline has more color targets than the limit", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0010", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        const std::vector<ColorTarget> colors(device.capabilities().limits.maxColorAttachments + 1, ColorTarget{ .format = Format::RGBA8Unorm });
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .colors = colors });
    });
}

TEST_CASE("VU-rojo-pipeline-0011 the depth format is a color format", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0011", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .depthFormat = Format::RGBA8Unorm });
    });
}

TEST_CASE("VU-rojo-pipeline-0011 depthTest is set without a depth format", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0011", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        GraphicsPipelineDesc desc{ .vertex = { library, "vsMain" } };
        desc.depthStencil.depthTest = true;
        (void)device.createPipeline(desc);
    });
}

TEST_CASE("VU-rojo-pipeline-0011 stencilTest is set for a depth format without stencil", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0011", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        GraphicsPipelineDesc desc{ .vertex = { library, "vsMain" }, .depthFormat = Format::D32Float };
        desc.depthStencil.stencilTest = true;
        (void)device.createPipeline(desc);
    });
}

TEST_CASE("VU-rojo-format-0003 a color format does not support the pipeline's sample count", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        FormatCapabilities capabilities = device.formatCapabilities(Format::RGBA8Unorm);
        capabilities.sampleCounts = 1;
        core::coreOf(device).setFormatCapabilities(Format::RGBA8Unorm, capabilities);
        const std::array<ColorTarget, 1> colors{ ColorTarget{ .format = Format::RGBA8Unorm } };
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .colors = colors, .samples = 4 });
    });
}

TEST_CASE("VU-rojo-format-0003 the depth format does not support the pipeline's sample count", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        FormatCapabilities capabilities = device.formatCapabilities(Format::D32Float);
        capabilities.sampleCounts = 1;
        core::coreOf(device).setFormatCapabilities(Format::D32Float, capabilities);
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .depthFormat = Format::D32Float, .samples = 4 });
    });
}

TEST_CASE("VU-rojo-pipeline-0013 a compute pipeline has no compute entry", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0013", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        (void)device.createPipeline(ComputePipelineDesc{});
    });
}

TEST_CASE("VU-rojo-pipeline-0030 a compute threadgroup holds more threads than the limit", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0030", [] { createGridUnder(63, { 8, 4, 2 }); });
}

TEST_CASE("VU-rojo-pipeline-0030 a compute threadgroup is wider than the x limit", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0030", [] { createGridUnder(64, { 7, 4, 2 }); });
}

TEST_CASE("VU-rojo-pipeline-0030 a compute threadgroup is taller than the y limit", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0030", [] { createGridUnder(64, { 8, 3, 2 }); });
}

TEST_CASE("VU-rojo-pipeline-0030 a compute threadgroup is deeper than the z limit", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0030", [] { createGridUnder(64, { 8, 4, 1 }); });
}

TEST_CASE("VU-rojo-format-0002 a color target has Format::Undefined", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0002", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        const std::array<ColorTarget, 1> colors{ ColorTarget{} };
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .colors = colors });
    });
}

TEST_CASE("VU-rojo-format-0003 a pipeline uses a depth format the device cannot attach", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        FormatCapabilities capabilities = device.formatCapabilities(Format::D32Float);
        capabilities.depthAttachment = false;
        core::coreOf(device).setFormatCapabilities(Format::D32Float, capabilities);
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .depthFormat = Format::D32Float });
    });
}

namespace {
    void createRgb9e5Pipeline(ColorWriteMask mask)
    {
        if (const std::string_view pending = test::formatPending(Format::RGB9E5Float); !pending.empty())
        {
            SKIP(pending);
        }
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        if (!device.formatCapabilities(Format::RGB9E5Float).colorAttachment)
        {
            destroyDevice(device);
            SKIP("the device does not report colorAttachment for RGB9E5Float");
        }
        const std::vector<std::byte> blob = test::standardLibrary();
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        const std::array<ColorTarget, 1> colors{ ColorTarget{ .format = Format::RGB9E5Float, .writeMask = mask } };
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .colors = colors });
    }
} // namespace

TEST_CASE("VU-rojo-format-0006 an RGB9E5Float write mask lacks some of R, G and B (R only)", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0006", [] { createRgb9e5Pipeline(ColorWriteMask::R); });
}

TEST_CASE("VU-rojo-format-0006 an RGB9E5Float write mask lacks some of R, G and B (None)", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0006", [] { createRgb9e5Pipeline(ColorWriteMask::None); });
}
