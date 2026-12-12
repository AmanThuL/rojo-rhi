//----------------------------------------------------------------------------------------------------------------------
/// @file LiveKitDeviceTests.cpp
/// @brief Tests that the live-kit registry tracks PassKit devices through finish() and destroyDevice().
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/PassKit.h"

#include <catch2/catch_test_macros.hpp>

#include <array>

using namespace rojoRHI;

TEST_CASE("a finished kit and a kit whose device is destroyed leave no live device", "[contract]")
{
    test::PassKit first;
    CHECK(test::liveKitDevices() == 1);
    first.finish();
    CHECK(test::liveKitDevices() == 0);

    test::PassKit second;
    CHECK(test::liveKitDevices() == 1);
    second.list.end();
    const std::array<CommandList, 1> lists{ second.list };
    second.device.queue(second.type).submit(lists);
    second.device.endFrame();
    second.destroyDevice();
    CHECK(test::liveKitDevices() == 0);
}
