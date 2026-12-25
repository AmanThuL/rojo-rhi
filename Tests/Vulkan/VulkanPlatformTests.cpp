//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanPlatformTests.cpp
/// @brief Tests the Vulkan floor's platform on Linux and Android: the refusal, and on Android a sets build's loader. No case opens a device.
//----------------------------------------------------------------------------------------------------------------------

#if defined(__linux__)
#include <rojoRHI/RHI.h>

#if defined(__ANDROID__) && defined(ROJORHI_VULKAN_SETS)
#include "VulkanCommon.h"
#endif

#include <catch2/catch_test_macros.hpp>

using namespace rojoRHI;

#if defined(__ANDROID__) && defined(ROJORHI_VULKAN_SETS)
TEST_CASE("a sets build on Android opens the Vulkan loader", "[vulkan]")
{
    const Result<vulkan::Loader> loader = vulkan::Loader::open();
    INFO((loader.has_value() ? std::string() : loader.error().message));
    REQUIRE(loader.has_value());
    CHECK(loader->vkCreateInstance != nullptr);
}
#elif defined(__ANDROID__)
TEST_CASE("Vulkan device creation on Android with a heap build names the sets binding", "[vulkan]")
{
    const Result<Device> created = createDevice();
    REQUIRE_FALSE(created.has_value());
    CHECK(created.error().category == ErrorCategory::Unsupported);
    CHECK(
        created.error().message == "the Vulkan floor's platform on Android takes the sets binding (xmake --rojorhi_vulkan_binding=sets, CMake "
                                   "-DROJORHI_VULKAN_BINDING=sets), and this is a heap build"
    );
}
#else
TEST_CASE("Vulkan device creation on Linux reports the floor's Windows 11 x64 platform", "[vulkan]")
{
    const Result<Device> created = createDevice();
    REQUIRE_FALSE(created.has_value());
    CHECK(created.error().category == ErrorCategory::Unsupported);
    CHECK(created.error().message == "the Vulkan floor's platform is Windows 11 x64, and this is Linux");
}
#endif
#endif
