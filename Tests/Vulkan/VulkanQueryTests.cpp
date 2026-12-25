//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanQueryTests.cpp
/// @brief Tests the Vulkan function tables and the physical-device report over a faked loader, with no device.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "VulkanCommon.h"
#include "VulkanDevice.h"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;
using namespace rojoRHI::vulkan;

namespace {
    struct Probe
    {
        static inline int s_formats = 0;
    };

    // The entry the faked loader lacks; every other name resolves to `placeholder`, which no case calls.
    std::string_view g_dropped;

    VKAPI_ATTR void VKAPI_CALL placeholder()
    {
    }

    PFN_vkVoidFunction resolve(const char* name)
    {
        return std::string_view(name) == g_dropped ? nullptr : &placeholder;
    }

    VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL fakeInstanceProcAddr(VkInstance, const char* name)
    {
        return resolve(name);
    }

    VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL fakeDeviceProcAddr(VkDevice, const char* name)
    {
        return resolve(name);
    }
} // namespace

template<> struct std::formatter<Probe> : std::formatter<int>
{
    auto format(Probe, std::format_context& context) const
    {
        ++Probe::s_formats;
        return std::formatter<int>::format(0, context);
    }
};

TEST_CASE("a successful Vulkan result skips message formatting", "[vulkan]")
{
    Probe::s_formats = 0;
    vulkan::requireSuccess(VK_SUCCESS, "probe {}", Probe{});
    REQUIRE(Probe::s_formats == 0);
}

TEST_CASE("an instance table that lacks an entry is Unsupported and keeps vkDestroyInstance", "[vulkan]")
{
    Loader loader;
    loader.vkGetInstanceProcAddr = fakeInstanceProcAddr;
    g_dropped = "vkGetDeviceProcAddr";
    InstanceTable table;
    const Result<void> loaded = loadInstanceTable(loader, VK_NULL_HANDLE, false, table);
    REQUIRE_FALSE(loaded.has_value());
    CHECK(loaded.error().category == ErrorCategory::Unsupported);
    CHECK(loaded.error().message == "the Vulkan loader does not provide vkGetDeviceProcAddr");
    // Teardown needs it, and it loads first.
    CHECK(table.vkDestroyInstance != nullptr);
    CHECK(table.vkCreateDebugUtilsMessengerEXT == nullptr);
}

TEST_CASE("a device table that lacks an entry is Unsupported and keeps vkDestroyDevice and vkDeviceWaitIdle", "[vulkan]")
{
    InstanceTable instance;
    instance.vkGetDeviceProcAddr = fakeDeviceProcAddr;
    g_dropped = "vkGetDeviceQueue";
    DeviceTable table;
    const Result<void> loaded = loadDeviceTable(instance, VK_NULL_HANDLE, table);
    REQUIRE_FALSE(loaded.has_value());
    CHECK(loaded.error().category == ErrorCategory::Unsupported);
    CHECK(loaded.error().message == "the Vulkan loader does not provide vkGetDeviceQueue");
    CHECK(table.vkDestroyDevice != nullptr);
    CHECK(table.vkDeviceWaitIdle != nullptr);
}

TEST_CASE("a physical device whose query fails is refused, naming it, and another is chosen", "[vulkan]")
{
    PhysicalDeviceReport failed;
    failed.name = "A";
    failed.type = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    failed.queried = std::unexpected(Error{ ErrorCategory::DriverFailure, "vkEnumerateDeviceExtensionProperties failed" });
    const Result<void> refused = floorOf(failed);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().category == ErrorCategory::DriverFailure);
    CHECK(refused.error().message == "vkEnumerateDeviceExtensionProperties failed (A)");

    // A device below the floor's version reports its version alone, and the floor names the version.
    PhysicalDeviceReport old;
    old.name = "B";
    old.type = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
#if defined(ROJORHI_VULKAN_SETS)
    old.query.properties.core.properties.apiVersion = VK_API_VERSION_1_2;
#else
    old.query.properties.core.properties.apiVersion = VK_API_VERSION_1_3;
#endif
    const Result<void> below = floorOf(old);
    REQUIRE_FALSE(below.has_value());
#if defined(ROJORHI_VULKAN_SETS)
    CHECK(below.error().message == "the Vulkan floor is not met on B: Vulkan 1.3 (the device reports 1.2.0)");
#else
    CHECK(below.error().message == "the Vulkan floor is not met on B: Vulkan 1.4 (the device reports 1.3.0)");
#endif

    const std::vector<DeviceCandidate> candidates = { { failed.name, failed.type, refused },
                                                      { old.name, old.type, below },
                                                      { "C", VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, {} } };
    CHECK(chooseDevice(candidates) == size_t{ 2 });
    const std::vector<DeviceCandidate> none(candidates.begin(), candidates.begin() + 2);
    const Result<size_t> chosen = chooseDevice(none);
    REQUIRE_FALSE(chosen.has_value());
    CHECK(chosen.error().message == "vkEnumerateDeviceExtensionProperties failed (A)");
}

TEST_CASE("an empty Vulkan list ends at its count, even when the list grows before a second call", "[vulkan]")
{
    int calls = 0;
    const Result<std::vector<uint32_t>> items = enumerate<uint32_t>("vkEnumeratePhysicalDevices", [&](uint32_t* count, uint32_t*) {
        // The first call counts none; a second would report one item it never writes.
        *count = calls++ == 0 ? 0 : 1;
        return VK_SUCCESS;
    });
    REQUIRE(items.has_value());
    CHECK(items->empty());
    CHECK(calls == 1);
}
