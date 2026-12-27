//----------------------------------------------------------------------------------------------------------------------
/// @file NullWaveDeathTests.cpp
/// @brief Death tests for the rule of a compute entry that needs a class of wave operation, on a Null library built by hand.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Pipelines.h"
#include "Core/Records.h"
#include "Support/Death.h"
#include "Support/Null/NullLibrary.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    // A library of one compute entry, whose `waves` line is `line`, on a device lacking `lacked`.
    struct Waves
    {
        Device device;
        ShaderLibrary library;
    };

    Waves wavesWithout(std::string_view line, uint32_t lacked)
    {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        std::vector<std::byte> blob = test::nullLibrary({ { "csMain", "compute" } }, core::kShaderAbiVersion);
        const auto* bytes = reinterpret_cast<const std::byte*>(line.data());
        blob.insert(blob.end(), bytes, bytes + line.size());
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        core::coreOf(device).waveClasses() &= ~lacked;
        return { device, library };
    }
} // namespace

TEST_CASE("VU-rojo-pipeline-0034 a compute entry that needs ballot wave operations is used without them", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0034", [] {
        Waves waves = wavesWithout("drawid\nwaves csMain:ballot\n", core::kWaveBallot);
        (void)waves.device.createPipeline(ComputePipelineDesc{ .compute = { waves.library, "csMain" } });
    });
}

TEST_CASE("VU-rojo-pipeline-0034 a compute entry that needs arithmetic wave operations is used without them", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0034", [] {
        Waves waves = wavesWithout("drawid\nwaves csMain:arithmetic\n", core::kWaveArithmetic);
        (void)waves.device.createPipeline(ComputePipelineDesc{ .compute = { waves.library, "csMain" } });
    });
}
