//----------------------------------------------------------------------------------------------------------------------
/// @file NullPipelineDeathTests.cpp
/// @brief Death test for a compute threadgroup whose thread count does not fit 32 bits.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Support/Death.h"
#include "Support/Null/NullLibrary.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <vector>

using namespace rojoRHI;

// Null alone: no shader compiles with such a threadgroup, and only a Null library states a size with no code behind it.
TEST_CASE("VU-rojo-pipeline-0030 a compute threadgroup's thread count does not fit 32 bits", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0030", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        // The product is 2^32, which wraps to 0 in 32 bits.
        const std::vector<std::byte> blob = test::nullLibrary({ { "csMain", "compute", { 65'536, 65'536, 1 } } });
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        Limits& limits = core::coreOf(device).capabilities().limits;
        limits.maxGroupSize[0] = 65'536;
        limits.maxGroupSize[1] = 65'536;
        (void)device.createPipeline(ComputePipelineDesc{ .compute = { library, "csMain" } });
    });
}
