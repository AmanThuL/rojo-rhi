//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanGraphicsState.h
/// @brief Maps render-pass operations and direct-draw state to Vulkan.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "VulkanApi.h"

#include <cstdint>

namespace rojoRHI::vulkan {
    constexpr VkAttachmentLoadOp loadOpOf(LoadOp load)
    {
        switch (load)
        {
        case LoadOp::Load: return VK_ATTACHMENT_LOAD_OP_LOAD;
        case LoadOp::Clear: return VK_ATTACHMENT_LOAD_OP_CLEAR;
        default: return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        }
    }

    constexpr VkAttachmentStoreOp storeOpOf(StoreOp store)
    {
        return store == StoreOp::Store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
    }

    constexpr VkViewport viewportOf(const Viewport& viewport)
    {
        return { viewport.x, viewport.y + viewport.height, viewport.width, -viewport.height, viewport.minDepth, viewport.maxDepth };
    }

    constexpr VkRect2D rectOf(const Rect2D& rect)
    {
        return { { static_cast<int32_t>(rect.x), static_cast<int32_t>(rect.y) }, { rect.width, rect.height } };
    }

    constexpr VkPrimitiveTopology topologyOf(PrimitiveTopology topology)
    {
        switch (topology)
        {
        case PrimitiveTopology::PointList: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        case PrimitiveTopology::LineList: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case PrimitiveTopology::LineStrip: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case PrimitiveTopology::TriangleList: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        case PrimitiveTopology::TriangleStrip: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        }
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }

    constexpr VkIndexType indexTypeOf(IndexType type)
    {
        return type == IndexType::UInt16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    }
} // namespace rojoRHI::vulkan
