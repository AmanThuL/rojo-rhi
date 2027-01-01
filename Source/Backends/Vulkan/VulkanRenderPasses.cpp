//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanRenderPasses.cpp
/// @brief Records Vulkan dynamic rendering and the dynamic state of a render pass.
//----------------------------------------------------------------------------------------------------------------------

#include <rojoRHI/RHI.h>

#include "Core/Recording.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"
#include "VulkanRecording.h"
#include "VulkanResources.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace rojoRHI {
    namespace {
        // Chained to a resolving attachment of an sRGB format on a device that averages in linear space only when asked
        // (VUID-VkRenderingAttachmentInfo-pNext-11752 and -11753). One constant serves every such attachment.
        constexpr VkRenderingAttachmentFlagsInfoKHR kResolveInLinearSpace{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_FLAGS_INFO_KHR,
                                                                           nullptr,
                                                                           VK_RENDERING_ATTACHMENT_RESOLVE_ENABLE_TRANSFER_FUNCTION_BIT_KHR };

        VkRenderingAttachmentInfo colorAttachmentOf(DeviceImpl& impl, const vulkan::NativeTexture& texture, const ColorAttachment& color)
        {
            VkRenderingAttachmentInfo attachment{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
            attachment.imageView = vulkan::attachmentView(texture, color.mip, color.layer);
            attachment.imageLayout = color.readInPass ? VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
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
                // RGBA8Unorm_sRGB is the one sRGB format that is an attachment (chapter 15).
                if (impl.forceSrgbResolve && texture.format == Format::RGBA8Unorm_sRGB)
                {
                    attachment.pNext = &kResolveInLinearSpace;
                }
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
#if defined(ROJORHI_VULKAN_SETS)
        std::array<VkDescriptorImageInfo, vulkan::kMaxColorReadAttachments> colorReadImages{};
        std::array<uint32_t, vulkan::kMaxColorReadAttachments> colorReadBindings{};
        uint32_t colorReadCount = 0;
#else
        std::array<uint32_t, vulkan::kMaxColorReadAttachments> colorReadIndices{};
        bool hasReadInPass = false;
#endif
        for (size_t i = 0; i < desc.colors.size(); ++i)
        {
            const ColorAttachment& color = desc.colors[i];
            const auto& texture = *vulkan::texturePayload(impl.core, color.texture);
            colors[i] = colorAttachmentOf(impl, texture, color);
            if (color.readInPass && i < vulkan::kMaxColorReadAttachments)
            {
#if defined(ROJORHI_VULKAN_SETS)
                colorReadImages[colorReadCount] = VkDescriptorImageInfo{ VK_NULL_HANDLE, colors[i].imageView, VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ };
                colorReadBindings[colorReadCount] = static_cast<uint32_t>(i);
                ++colorReadCount;
#else
                colorReadIndices[i] = vulkan::colorReadSlot(texture, color.mip, color.layer);
                hasReadInPass = true;
#endif
            }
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
#if defined(ROJORHI_VULKAN_SETS)
        if (colorReadCount != 0)
        {
            // One set per reading pass from the list's own pools; no lock, bound once on the first reading pipeline.
            const VkDescriptorSet set = list.native.colorReadSets.allocate(list);
            std::array<VkWriteDescriptorSet, vulkan::kMaxColorReadAttachments> writes{};
            for (uint32_t k = 0; k < colorReadCount; ++k)
            {
                writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[k].dstSet = set;
                writes[k].dstBinding = colorReadBindings[k];
                writes[k].dstArrayElement = 0;
                writes[k].descriptorCount = 1;
                writes[k].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
                writes[k].pImageInfo = &colorReadImages[k];
            }
            impl.vkd.vkUpdateDescriptorSets(impl.device, colorReadCount, writes.data(), 0, nullptr);
            list.native.descriptorWrites += colorReadCount;
            list.native.passColorReadSet = set;
            list.native.passColorReadSetBound = false;
        }
#else
        if (hasReadInPass)
        {
            // Draws write only bytes 0 to 19, so the four slot indices at bytes 20 to 35 survive the whole pass.
            VkPushDataInfoEXT push{ VK_STRUCTURE_TYPE_PUSH_DATA_INFO_EXT };
            push.offset = vulkan::kPushColorReadOffset;
            push.data = { colorReadIndices.data(), sizeof(colorReadIndices) };
            impl.vkd.vkCmdPushDataEXT(commands, &push);
            core::noteNativeCall(list.core);
        }
#endif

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
#if defined(ROJORHI_VULKAN_SETS)
        if (list.native.passColorReadSet != VK_NULL_HANDLE)
        {
            list.native.passColorReadSet = VK_NULL_HANDLE;
            list.native.passColorReadSetBound = false;
        }
#endif
        vulkan::endNativeScope(list);
    }

    void CommandList::colorReadBarrier() noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::colorReadBarrier(list.core);
        constexpr VkPipelineStageFlags2 kStages = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        constexpr VkAccessFlags2 kAccesses = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
        VkMemoryBarrier2 memory{ VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
        memory.srcStageMask = kStages;
        memory.srcAccessMask = kAccesses;
        memory.dstStageMask = kStages;
        memory.dstAccessMask = kAccesses;
        VkDependencyInfo dependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        dependency.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &memory;
        vulkan::deviceOf(list).vkd.vkCmdPipelineBarrier2(list.native.commands, &dependency);
        core::noteNativeCall(list.core);
        ++list.core.counts.nativeBarriers;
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
