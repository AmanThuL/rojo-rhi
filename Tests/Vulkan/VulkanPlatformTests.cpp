//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanPlatformTests.cpp
/// @brief Tests that Vulkan device creation on Linux reports the floor's platform requirement.
//----------------------------------------------------------------------------------------------------------------------

#if defined(__linux__)
#include <rojoRHI/RHI.h>

#include <catch2/catch_test_macros.hpp>

using namespace rojoRHI;

TEST_CASE("Vulkan device creation on Linux reports the floor's Windows 11 x64 platform", "[vulkan]")
{
    const Result<Device> created = createDevice();
    REQUIRE_FALSE(created.has_value());
    CHECK(created.error().category == ErrorCategory::Unsupported);
    CHECK(created.error().message == "the Vulkan floor's platform is Windows 11 x64, and this is Linux");
}
#endif
