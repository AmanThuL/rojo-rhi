//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanRenderPasses.cpp
/// @brief Records Vulkan dynamic rendering and the dynamic state of a render pass.
//----------------------------------------------------------------------------------------------------------------------

#include <rojoRHI/RHI.h>

#include "Core/CommandLists.h"
#include "Core/RenderPasses.h"
#include "VulkanDevice.h"
#include "VulkanFloor.h"
#include "VulkanGraphicsState.h"
#include "VulkanLists.h"
#include "VulkanTextures.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace rojoRHI {
    namespace {
        VkRenderingAttachmentInfo colorAttachmentOf(DeviceImpl& impl, const ColorAttachment& color)
        {
            const auto& texture = *vulkan::texturePayload(impl.core, color.texture);
            VkRenderingAttachmentInfo attachment{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
            attachment.imageView = vulkan::attachmentView(texture, color.mip, color.layer);
            attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            attachment.loadOp = vulkan::loadOpOf(color.load);
            attachment.storeOp = vulkan::storeOpOf(color.store);
            if (color.load == LoadOp::Clear)
            {
                attachment.clearValue.color = vulkan::colorClearValue(texture.format, color.clear, color.clearUint);
            }
            if (color.resolve.bits != 0)
            {
                const auto& resolve = *vulkan::texturePayload(impl.core, color.resolve);
                attachment.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
                attachment.resolveImageView = vulkan::attachmentView(resolve, 0, 0);
                attachment.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            }
            return attachment;
        }
    } // namespace

    void CommandList::beginRenderPass(const RenderPassDesc& desc) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::beginPass(list.core, desc);
        vulkan::beginNativeScope(list, desc.label);

        DeviceImpl& impl = vulkan::deviceOf(list);
        std::array<VkRenderingAttachmentInfo, vulkan::kMaxColorAttachments> colors;
        for (size_t i = 0; i < desc.colors.size(); ++i)
        {
            colors[i] = colorAttachmentOf(impl, desc.colors[i]);
        }
        VkRenderingInfo info{ VK_STRUCTURE_TYPE_RENDERING_INFO };
        info.renderArea = vulkan::rectOf(desc.area);
        info.layerCount = 1;
        info.colorAttachmentCount = static_cast<uint32_t>(desc.colors.size());
        info.pColorAttachments = colors.data();
        VkRenderingAttachmentInfo depth{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        VkRenderingAttachmentInfo stencil{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        if (desc.depth.texture.bits != 0)
        {
            const auto& texture = *vulkan::texturePayload(impl.core, desc.depth.texture);
            depth.imageView = vulkan::attachmentView(texture, desc.depth.mip, desc.depth.layer);
            depth.imageLayout = vulkan::imageLayout(Layout::DepthStencilWrite);
            depth.loadOp = vulkan::loadOpOf(desc.depth.load);
            depth.storeOp = vulkan::storeOpOf(desc.depth.store);
            depth.clearValue.depthStencil = { desc.depth.clearDepth, desc.depth.clearStencil };
            info.pDepthAttachment = &depth;
            if ((texture.aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0)
            {
                stencil = depth;
                stencil.loadOp = vulkan::loadOpOf(desc.depth.stencilLoad);
                stencil.storeOp = vulkan::storeOpOf(desc.depth.stencilStore);
                info.pStencilAttachment = &stencil;
            }
        }
        const VkCommandBuffer commands = list.native.commands;
        impl.vkd.vkCmdBeginRendering(commands, &info);
        core::noteNativeCall(list.core);
        ++list.core.counts.encodersOpened;

        constexpr std::array<float, 4> zeros = {};
        impl.vkd.vkCmdSetStencilReference(commands, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
        core::noteNativeCall(list.core);
        impl.vkd.vkCmdSetBlendConstants(commands, zeros.data());
        core::noteNativeCall(list.core);
        impl.vkd.vkCmdSetDepthBias(commands, 0.0f, 0.0f, 0.0f);
        core::noteNativeCall(list.core);
    }

    void CommandList::endRenderPass() noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::endPass(list.core);
        vulkan::deviceOf(list).vkd.vkCmdEndRendering(list.native.commands);
        core::noteNativeCall(list.core);
        // A pass unbinds the pipeline, including the compute binding from before the pass.
        list.native.bound = {};
        vulkan::endNativeScope(list);
    }

    void CommandList::setViewport(const Viewport& viewport) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::setViewport(list.core, viewport);
        const VkViewport native = vulkan::viewportOf(viewport);
        vulkan::deviceOf(list).vkd.vkCmdSetViewport(list.native.commands, 0, 1, &native);
        core::noteNativeCall(list.core);
    }

    void CommandList::setScissor(const Rect2D& rect) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::setScissor(list.core, rect);
        const VkRect2D native = vulkan::rectOf(rect);
        vulkan::deviceOf(list).vkd.vkCmdSetScissor(list.native.commands, 0, 1, &native);
        core::noteNativeCall(list.core);
    }

    void CommandList::setStencilReference(uint8_t reference) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::setStencilReference(list.core);
        vulkan::deviceOf(list).vkd.vkCmdSetStencilReference(list.native.commands, VK_STENCIL_FACE_FRONT_AND_BACK, reference);
        core::noteNativeCall(list.core);
    }

    void CommandList::setBlendConstants(float r, float g, float b, float a) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::setBlendConstants(list.core);
        const std::array constants{ r, g, b, a };
        vulkan::deviceOf(list).vkd.vkCmdSetBlendConstants(list.native.commands, constants.data());
        core::noteNativeCall(list.core);
    }

    void CommandList::setPrimitiveTopology(PrimitiveTopology topology) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::setPrimitiveTopology(list.core, topology);
        vulkan::deviceOf(list).vkd.vkCmdSetPrimitiveTopology(list.native.commands, vulkan::topologyOf(topology));
        core::noteNativeCall(list.core);
    }

    void CommandList::setDepthBias(float constant, float slopeScaled, float clamp) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::setDepthBias(list.core);
        vulkan::deviceOf(list).vkd.vkCmdSetDepthBias(list.native.commands, constant, clamp, slopeScaled);
        core::noteNativeCall(list.core);
    }
} // namespace rojoRHI
