//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4PlatformTests.cpp
/// @brief Tests Metal 4 device creation refusal in the iOS simulator without opening a device.
//----------------------------------------------------------------------------------------------------------------------
#include <TargetConditionals.h>

#if TARGET_OS_SIMULATOR
#include <rojoRHI/RHI.h>

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace rojoRHI;

TEST_CASE("Metal 4 device creation in the iOS simulator refuses with GPUFamilyMetal4", "[metal4]")
{
    // The public interface exposes no adapter list or pre-device capability query; createDevice is the only entry.
    const Result<Device> created = createDevice();
    REQUIRE_FALSE(created.has_value());
    CHECK(created.error().category == ErrorCategory::Unsupported);
    INFO(created.error().message);
    CHECK(created.error().message.find("GPUFamilyMetal4") != std::string::npos);
}
#endif
