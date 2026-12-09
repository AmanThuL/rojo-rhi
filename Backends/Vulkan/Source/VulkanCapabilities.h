//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanCapabilities.h
/// @brief Declares the query of what a physical device reports and the capability, limit and format reports of a device.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "VulkanApi.h"
#include "VulkanFloor.h"
#include "VulkanLoader.h"

#include <string>

namespace rojoRHI {
    struct DeviceImpl;
}

namespace rojoRHI::vulkan {
    struct PhysicalDeviceReport
    {
        std::string name;
        VkPhysicalDeviceType type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
        FloorQuery query;
        Result<void> queried; // The query's failure, which refuses the device as an item below the floor does.
    };

    // Reads the version first, through vkGetPhysicalDeviceProperties. Below Vulkan 1.4 the report holds those properties
    // alone, so no structure the device does not define is chained and `checkFloor` names the version. Otherwise each
    // structure of an extension is linked only when the device lists the extension; the result is unlinked.
    PhysicalDeviceReport queryPhysicalDevice(const InstanceTable& table, VkPhysicalDevice physical);

    // `checkFloor`'s answer for the device, or its query's failure, naming the device.
    Result<void> floorOf(const PhysicalDeviceReport& report);

    // Fills the core's capabilities, limits and format table from `impl.floor`. Nothing past the floor is reported until
    // the backend implements it. Fails only when a format query fails other than by refusing the format.
    Result<void> reportCapabilities(DeviceImpl& impl);
} // namespace rojoRHI::vulkan
