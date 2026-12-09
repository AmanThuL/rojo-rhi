//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanCompare.h
/// @brief Maps the comparison operation shared by pipelines and samplers.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "VulkanApi.h"

#include <utility>

namespace rojoRHI::vulkan {
    inline VkCompareOp nativeCompareOp(CompareOp compare)
    {
        constexpr VkCompareOp ops[] = {
            VK_COMPARE_OP_NEVER,
            VK_COMPARE_OP_LESS,
            VK_COMPARE_OP_EQUAL,
            VK_COMPARE_OP_LESS_OR_EQUAL,
            VK_COMPARE_OP_GREATER,
            VK_COMPARE_OP_NOT_EQUAL,
            VK_COMPARE_OP_GREATER_OR_EQUAL,
            VK_COMPARE_OP_ALWAYS,
        };
        return ops[std::to_underlying(compare)];
    }
} // namespace rojoRHI::vulkan
