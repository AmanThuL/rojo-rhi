//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanPipelines.h
/// @brief Declares a Vulkan pipeline's payload and its retirement.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Records.h"
#include "VulkanApi.h"

namespace rojoRHI::vulkan {
    // Fixed from creation to retirement, so recording reads it with no lock (ADR 0041).
    struct PipelinePayload
    {
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipelineBindPoint point = VK_PIPELINE_BIND_POINT_GRAPHICS;
        VkPrimitiveTopology defaultTopology = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM; // Only vertex pipelines have a topology.
    };

    // For `RGB9E5Float` the core guarantees R, G and B. `VUID-VkGraphicsPipelineCreateInfo-None-09043` allows all
    // four component bits or none, so pass all four.
    VkColorComponentFlags colorWriteMask(Format format, ColorWriteMask mask);

    // `context` is the DeviceImpl; a null payload is skipped. Runs under the pipeline pool's lock.
    void retirePipeline(void* context, core::PipelineRecord& record);
} // namespace rojoRHI::vulkan
