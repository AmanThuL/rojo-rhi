//----------------------------------------------------------------------------------------------------------------------
/// @file LiveKitDeviceDeathTests.cpp
/// @brief Death test for the live-kit registry aborting when a case ends with a PassKit device alive.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Death.h"
#include "Support/PassKit.h"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <source_location>
#include <string>

using namespace rojoRHI;

namespace {
    // Evaluates PassKit's default source_location and the returned location on one line so the parent can match the
    // full diagnostic including <file>:<line>.
    std::source_location kitAt(bool make)
    {
        return make ? ((void)test::PassKit(), std::source_location::current()) : std::source_location::current();
    }
} // namespace

TEST_CASE("a case that ends with its kit's device alive fails and names the kit", "[contract][death]")
{
    const std::source_location made = kitAt(false);
    const std::string expected = std::format(
        "rojorhi.test.live-kit-device: a case that ends with its kit's device alive fails and names the kit "
        "ended with the device of the kit made at {}:{} alive; finish the kit, or end its frame and call its destroyDevice()",
        made.file_name(),
        made.line()
    );
    rojoRHI::test::expectAbort(expected, [] {
        (void)kitAt(true);
        test::abortOnLiveKitDevices();
    });
}
