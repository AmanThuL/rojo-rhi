//----------------------------------------------------------------------------------------------------------------------
/// @file NullVertexWritesDeathTests.cpp
/// @brief Death test for the rule of a vertex entry that writes, on a Null library built by hand to name one.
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

TEST_CASE("VU-rojo-pipeline-0029 a vertex entry that writes is used without vertexStageWrites", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0029", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        std::vector<std::byte> blob = test::nullLibrary({ { "vsMain", "vertex" } }, core::kShaderAbiVersion);
        constexpr std::string_view kTail = "drawid\nvertexwrites vsMain\n";
        const auto* bytes = reinterpret_cast<const std::byte*>(kTail.data());
        blob.insert(blob.end(), bytes, bytes + kTail.size());
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "death.library"), "shader library");
        core::coreOf(device).capabilities().vertexStageWrites = false;
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" } });
    });
}
