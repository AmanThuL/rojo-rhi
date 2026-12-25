//----------------------------------------------------------------------------------------------------------------------
/// @file NullPointSizeDeathTests.cpp
/// @brief Death test for the rule of a Point pipeline's point size, on a Null device told that the rule applies.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Support/Death.h"
#include "Support/Null/NullLibrary.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string_view>
#include <vector>

using namespace rojoRHI;

TEST_CASE("VU-rojo-pipeline-0031 a Point pipeline's vertex entry writes no point size where the floor requires one", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0031", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        // The pointsize line names the other entry, so the rule reads the fact of the entry the pipeline uses.
        std::vector<std::byte> blob = test::nullLibrary({ { "vsMain", "vertex" }, { "vsPointsMain", "vertex" } }, core::kShaderAbiVersion);
        constexpr std::string_view kTail = "drawid\npointsize vsPointsMain\n";
        const auto* bytes = reinterpret_cast<const std::byte*>(kTail.data());
        blob.insert(blob.end(), bytes, bytes + kTail.size());
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        core::coreOf(device).requirePointSizeWrite();
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .primitive = PrimitiveClass::Point });
    });
}
