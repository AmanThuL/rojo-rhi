//----------------------------------------------------------------------------------------------------------------------
/// @file TrackerAdviceDeathTests.cpp
/// @brief Death test that the validation tracker's advice leaves a violation's report as it was.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Death.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>

using namespace rojoRHI;
using test::PassKit;

TEST_CASE("an over-synchronized list that is also invalid dies with the hazard's report unchanged", "[core][death]")
{
    // Every barrier record after the write orders it and the second adds nothing, which is advice; the two writes of the
    // second buffer with no barrier between them are a violation, whose report advice must not change or precede.
    ROJORHI_EXPECT_ABORT_WITHOUT(
        "VU-rojo-sync-0021: the list \"kit.list\" uses bytes 0 to 256 of the buffer \"advice.second\" at stage 0x40 access 0x8 on the Compute queue after "
        "a use at stage 0x40 access 0x8, with no barrier between them",
        "tracker advice:",
        [] {
            PassKit kit(QueueType::Compute, true);
            const Buffer first = test::requireCreated(
                kit.device.createBuffer(BufferDesc{ .size = 256, .usage = BufferUsage::ShaderWrite, .label = "advice.first" }), "first buffer"
            );
            const Buffer second = test::requireCreated(
                kit.device.createBuffer(BufferDesc{ .size = 256, .usage = BufferUsage::ShaderWrite, .label = "advice.second" }), "second buffer"
            );
            const std::array<ResourceAccess, 1> writeFirst{ ResourceAccess{ .buffer = first, .stage = Stage::ComputeShader, .access = Access::ShaderWrite } };
            const std::array<ResourceAccess, 1> writeSecond{ ResourceAccess{ .buffer = second, .stage = Stage::ComputeShader, .access = Access::ShaderWrite } };
            const std::array<BufferBarrier, 1> barriers{ BufferBarrier{ .buffer = first,
                                                                        .srcStage = Stage::ComputeShader,
                                                                        .srcAccess = Access::ShaderWrite,
                                                                        .dstStage = Stage::ComputeShader,
                                                                        .dstAccess = Access::ShaderRead } };
            kit.list.setPipeline(kit.compute());
            kit.list.declareAccess(writeFirst);
            kit.list.dispatch(1, 1, 1);
            kit.list.barrier({}, barriers);
            kit.list.barrier({}, barriers);
            kit.list.declareAccess(writeSecond);
            kit.list.dispatch(1, 1, 1);
            kit.list.declareAccess(writeSecond);
            kit.list.dispatch(1, 1, 1);
            kit.finish();
        }
    );
}
