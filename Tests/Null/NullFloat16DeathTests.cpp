//----------------------------------------------------------------------------------------------------------------------
/// @file NullFloat16DeathTests.cpp
/// @brief Death tests for the rules of an entry that needs float16, on a Null library built by hand to name one.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Support/Death.h"
#include "Support/Null/NullLibrary.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    // A library of one entry of each of three stages, whose `float16` line is `line`, on a device without the bit.
    struct Halves
    {
        Device device;
        ShaderLibrary library;
    };

    Halves halvesWithoutTheBit(std::string_view line)
    {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        std::vector<std::byte> blob = test::nullLibrary({ { "vsMain", "vertex" }, { "fsMain", "fragment" }, { "csMain", "compute" } }, core::kShaderAbiVersion);
        const auto* bytes = reinterpret_cast<const std::byte*>(line.data());
        blob.insert(blob.end(), bytes, bytes + line.size());
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        core::coreOf(device).capabilities().float16 = false;
        return { device, library };
    }
} // namespace

TEST_CASE("VU-rojo-pipeline-0032 a vertex entry that needs float16 is used without it", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0032", [] {
        Halves halves = halvesWithoutTheBit("drawid\nfloat16 vsMain\n");
        (void)halves.device.createPipeline(GraphicsPipelineDesc{ .vertex = { halves.library, "vsMain" } });
    });
}

TEST_CASE("VU-rojo-pipeline-0032 a fragment entry that needs float16 is used without it", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0032", [] {
        Halves halves = halvesWithoutTheBit("drawid\nfloat16 fsMain\n");
        const std::array colors{ ColorTarget{ .format = Format::RGBA8Unorm } };
        (void)halves.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { halves.library, "vsMain" }, .fragment = { halves.library, "fsMain" }, .colors = colors }
        );
    });
}

TEST_CASE("VU-rojo-pipeline-0033 a compute entry that needs float16 is used without it", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0033", [] {
        Halves halves = halvesWithoutTheBit("drawid\nfloat16 csMain\n");
        (void)halves.device.createPipeline(ComputePipelineDesc{ .compute = { halves.library, "csMain" } });
    });
}
