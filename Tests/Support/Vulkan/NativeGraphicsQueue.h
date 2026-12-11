//----------------------------------------------------------------------------------------------------------------------
/// @file NativeGraphicsQueue.h
/// @brief Exposes the test device's graphics queue and dispatch table to native comparison arms.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include "VulkanCommon.h"

#include <cstdint>

namespace rojoRHI::test {
    struct NativeGraphicsQueue
    {
        VkDevice device;
        VkQueue queue;
        uint32_t family;
        const vulkan::DeviceTable& vkd;
    };

    // The caller serializes native work with other calls using this queue and keeps the device alive.
    NativeGraphicsQueue nativeGraphicsQueue(Device device);
} // namespace rojoRHI::test
