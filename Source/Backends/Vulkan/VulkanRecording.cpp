//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanRecording.cpp
/// @brief Implements Vulkan command recording: ending a list, frame data, buffer copies and fills, barriers, scopes and the upscaling stub.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanRecording.h"

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "Core/Upscalers.h"
#if defined(ROJORHI_VULKAN_SETS)
#include "VulkanBlocks.h"
#endif
#include "VulkanCommon.h"
#include "VulkanDevice.h"
#include "VulkanResources.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace rojoRHI {
    namespace vulkan {
        namespace {
            constexpr bool has(Stage stages, Stage stage)
            {
                return (stages & stage) != Stage::None;
            }

            constexpr bool has(Access accesses, Access access)
            {
                return (accesses & access) != Access::None;
            }

            // Chapter 09's Vulkan `Stage` cells. Every queue is in the graphics family, so every stage is valid on every list.
            constexpr VkPipelineStageFlags2 stagesOf(Stage stages)
            {
                if (stages == Stage::All)
                {
                    return VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                }
                VkPipelineStageFlags2 native = VK_PIPELINE_STAGE_2_NONE;
                if ((stages & Stage::AllGraphics) == Stage::AllGraphics)
                {
                    native |= VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
                }
                // An indirect draw also reads its record's drawId in the vertex, task or mesh shader.
                if (has(stages, Stage::IndirectArgs))
                {
                    native |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT |
                              VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT;
                }
                native |= has(stages, Stage::IndexInput) ? VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT : 0;
                native |= has(stages, Stage::VertexShader) ? VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT : 0;
                native |= has(stages, Stage::TaskShader) ? VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT : 0;
                native |= has(stages, Stage::MeshShader) ? VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT : 0;
                native |= has(stages, Stage::FragmentShader) ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : 0;
                native |= has(stages, Stage::ComputeShader) ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : 0;
                native |= has(stages, Stage::ColorAttachment) ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : 0;
                native |= has(stages, Stage::DepthStencil) ? VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT : 0;
                // Copies are `COPY`; `vkCmdFillMemoryKHR`, as `vkCmdFillBuffer`, is `CLEAR`.
                native |= has(stages, Stage::Copy) ? VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT : 0;
                native |= has(stages, Stage::Resolve) ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : 0;
#if defined(ROJORHI_VULKAN_SETS)
                // No mesh shading, so no barrier may name its stages.
                constexpr VkPipelineStageFlags2 meshStages = VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT | VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT;
                if ((native & meshStages) != 0)
                {
                    native = (native & ~meshStages) | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
                }
#endif
                return native;
            }

            // Chapter 09's Vulkan `Access` cells.
            constexpr VkAccessFlags2 accessesOf(Access accesses)
            {
                VkAccessFlags2 native = VK_ACCESS_2_NONE;
                native |= has(accesses, Access::IndirectArgs) ? VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT : 0;
                native |= has(accesses, Access::IndexRead) ? VK_ACCESS_2_INDEX_READ_BIT : 0;
                native |= has(accesses, Access::ShaderRead) ? VK_ACCESS_2_SHADER_READ_BIT : 0;
                native |= has(accesses, Access::ShaderWrite) ? VK_ACCESS_2_SHADER_WRITE_BIT : 0;
                native |= has(accesses, Access::ColorAttachmentRead) ? VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT : 0;
                native |= has(accesses, Access::ColorAttachmentWrite) ? VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT : 0;
                native |= has(accesses, Access::DepthStencilRead) ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT : 0;
                native |= has(accesses, Access::DepthStencilWrite) ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0;
                native |= has(accesses, Access::CopyRead) ? VK_ACCESS_2_TRANSFER_READ_BIT : 0;
                native |= has(accesses, Access::CopyWrite) ? VK_ACCESS_2_TRANSFER_WRITE_BIT : 0;
                native |= has(accesses, Access::Resolve) ? VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT : 0;
                return native;
            }

            // Chapter 09 part 2: a barrier from `Undefined` names no source access (VU-rojo-sync-0016), yet still
            // orders writes of its source stages before the layout change, so `srcAccessMask` widens to every write
            // access those stages perform.
            constexpr VkAccessFlags2 writeAccessesOf(Stage stages)
            {
                if (stages == Stage::None)
                {
                    return VK_ACCESS_2_NONE;
                }
                if (stages == Stage::All)
                {
                    return VK_ACCESS_2_MEMORY_WRITE_BIT;
                }
                VkAccessFlags2 native = VK_ACCESS_2_NONE;
                constexpr Stage kShaders = Stage::VertexShader | Stage::TaskShader | Stage::MeshShader | Stage::FragmentShader | Stage::ComputeShader;
                if ((stages & kShaders) != Stage::None)
                {
                    native |= VK_ACCESS_2_SHADER_WRITE_BIT;
                }
                if (has(stages, Stage::ColorAttachment) || has(stages, Stage::Resolve))
                {
                    native |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                }
                if (has(stages, Stage::DepthStencil))
                {
                    native |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                }
                if (has(stages, Stage::Copy))
                {
                    native |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
                }
                return native;
            }

            void recordBarrier(CommandListImpl& list, const VkDependencyInfo& dependency)
            {
                deviceOf(list).vkd.vkCmdPipelineBarrier2(list.native.commands, &dependency);
                core::noteNativeCall(list.core);
                ++list.core.counts.nativeBarriers;
            }

            void sendBarriers(CommandListImpl& list)
            {
                const ListNative& native = list.native;
                VkDependencyInfo dependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
                dependency.memoryBarrierCount = static_cast<uint32_t>(native.globals.size());
                dependency.pMemoryBarriers = native.globals.data();
                dependency.bufferMemoryBarrierCount = static_cast<uint32_t>(native.buffers.size());
                dependency.pBufferMemoryBarriers = native.buffers.data();
                dependency.imageMemoryBarrierCount = static_cast<uint32_t>(native.images.size());
                dependency.pImageMemoryBarriers = native.images.data();
                recordBarrier(list, dependency);
            }
        } // namespace

        void appendTextureBarrier(const TextureBarrier& barrier, const NativeTexture& texture, ListNative& batch)
        {
            VkPipelineStageFlags2 srcStage = stagesOf(barrier.srcStage);
            VkPipelineStageFlags2 dstStage = stagesOf(barrier.dstStage);
            if (texture.swapchainImage)
            {
                if ((batch.familyFlags & VK_QUEUE_GRAPHICS_BIT) != 0)
                {
                    // Chain the graphics acquire barrier to this barrier, even for a discard.
                    srcStage |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
                }
                else if (batch.type == QueueType::Compute && srcStage == VK_PIPELINE_STAGE_2_NONE)
                {
                    // Give a layout transition an execution scope that meets the acquire timeline wait.
                    srcStage = dstStage != VK_PIPELINE_STAGE_2_NONE ? dstStage : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                }
                if (batch.type == QueueType::Compute)
                {
                    batch.swapchainBarrierStages |= srcStage | dstStage;
                }
            }
            const bool discard = barrier.oldLayout == Layout::Undefined;
            const VkAccessFlags2 srcAccess = discard ? writeAccessesOf(barrier.srcStage) : accessesOf(barrier.srcAccess);
            VkAccessFlags2 dstAccess = accessesOf(barrier.dstAccess);
            if (barrier.newLayout == Layout::AttachmentRead)
            {
                // ColorAttachmentRead does not include input attachment reads, so any barrier into AttachmentRead adds them.
                dstStage |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
                dstAccess |= VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
            }
            if (discard && texture.placed && srcAccess != VK_ACCESS_2_NONE && std::ranges::none_of(batch.aliasing, [&](const VkMemoryBarrier2& existing) {
                    return existing.srcStageMask == srcStage && existing.srcAccessMask == srcAccess;
                }))
            {
                // Chain availability of writes through earlier aliases into the image barrier's source scope.
                batch.aliasing.push_back(
                    VkMemoryBarrier2{ .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                      .srcStageMask = srcStage,
                                      .srcAccessMask = srcAccess,
                                      .dstStageMask = srcStage,
                                      .dstAccessMask = VK_ACCESS_2_NONE }
                );
            }
            batch.images.push_back(
                VkImageMemoryBarrier2{ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                       .srcStageMask = srcStage,
                                       .srcAccessMask = srcAccess,
                                       .dstStageMask = dstStage,
                                       .dstAccessMask = dstAccess,
                                       .oldLayout = imageLayout(barrier.oldLayout),
                                       .newLayout = imageLayout(barrier.newLayout),
                                       .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                       .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                       .image = texture.image,
                                       .subresourceRange = subresourceRange(texture.aspect, barrier.range) }
            );
        }

        VkMemoryBarrier2 globalBarrierOf(const GlobalBarrier& global, bool colorAttachmentRead)
        {
            VkPipelineStageFlags2 dstStage = stagesOf(global.dstStage);
            VkAccessFlags2 dstAccess = accessesOf(global.dstAccess);
            if (colorAttachmentRead && has(global.dstStage, Stage::ColorAttachment) && has(global.dstAccess, Access::ColorAttachmentRead))
            {
                dstStage |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
                dstAccess |= VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
            }
            return VkMemoryBarrier2{ .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                     .srcStageMask = stagesOf(global.srcStage),
                                     .srcAccessMask = accessesOf(global.srcAccess),
                                     .dstStageMask = dstStage,
                                     .dstAccessMask = dstAccess };
        }
    } // namespace vulkan

    namespace core {
        CommandListCore& coreOf(CommandList list)
        {
            return CommandListImpl::of(list).core;
        }
    } // namespace core

    void CommandList::end() noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::endList(list.core);
        DeviceImpl& impl = vulkan::deviceOf(list);
        vulkan::ListNative& native = list.native;
        // Chapter 10's signal cell: the list's writes are made visible to the host, so a host wait on a fence the
        // submission signals, or on the frame, is followed by reads that see them.
        native.globals.assign(
            1,
            VkMemoryBarrier2{ .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                              .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                              .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                              .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                              .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT | VK_ACCESS_2_HOST_WRITE_BIT }
        );
        native.buffers.clear();
        native.images.clear();
        vulkan::sendBarriers(list);
        vulkan::endSubmitTiming(list);
        vulkan::requireSuccess(impl.vkd.vkEndCommandBuffer(native.commands), "vkEndCommandBuffer in CommandList::end");
        core::noteNativeCall(list.core);
    }

    Addr CommandList::uploadFrameData(std::span<const std::byte> bytes, uint32_t alignment) noexcept
    {
        CommandListImpl& impl = CommandListImpl::of(*this);
        core::CommandListCore& list = impl.core;
        // Only a list with no page, or with too little room left for the aligned request, takes the arena's
        // lock to claim a page; a first bump that fits the list's kept page adopts it with no arena lock.
        const core::ArenaAllocation place = core::allocateFrameData(*list.device, list, bytes, alignment, vulkan::createArenaPage, list.device);
        std::memcpy(place.memory, bytes.data(), bytes.size());
        return vulkan::encodeAddr(place.address);
    }

    void CommandList::copyBuffer(Buffer src, uint64_t srcOffset, Buffer dst, uint64_t dstOffset, uint64_t size) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::copyBuffer(list.core, src, srcOffset, dst, dstOffset, size);
#if defined(ROJORHI_VULKAN_SETS)
        const vulkan::NativeBuffer& source = *vulkan::bufferPayload(*list.core.device, src);
        const vulkan::NativeBuffer& target = *vulkan::bufferPayload(*list.core.device, dst);
        vulkan::copyRange(vulkan::deviceOf(list), list.native.commands, source, srcOffset, target, dstOffset, size);
#else
        VkDeviceMemoryCopyKHR region{ VK_STRUCTURE_TYPE_DEVICE_MEMORY_COPY_KHR };
        region.srcRange = { vulkan::addressIn(list.core, src, srcOffset), size };
        region.srcFlags = vulkan::kBufferRangeFlags;
        region.dstRange = { vulkan::addressIn(list.core, dst, dstOffset), size };
        region.dstFlags = vulkan::kBufferRangeFlags;
        VkCopyDeviceMemoryInfoKHR copy{ VK_STRUCTURE_TYPE_COPY_DEVICE_MEMORY_INFO_KHR };
        copy.regionCount = 1;
        copy.pRegions = &region;
        vulkan::deviceOf(list).vkd.vkCmdCopyMemoryKHR(list.native.commands, &copy);
#endif
        core::noteNativeCall(list.core);
    }

    void CommandList::fillBuffer(Buffer dst, uint64_t offset, uint64_t size, uint32_t pattern) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::fillBuffer(list.core, dst, offset, size);
        // The pattern's bytes land in little-endian order, as chapter 07 asks, and a fill needs no kernel.
#if defined(ROJORHI_VULKAN_SETS)
        // Chapter 07's offset and size are multiples of 4, as is every range's offset (VUID-vkCmdFillBuffer-dstOffset-00025).
        const vulkan::NativeBuffer& target = *vulkan::bufferPayload(*list.core.device, dst);
        vulkan::deviceOf(list).vkd.vkCmdFillBuffer(list.native.commands, target.buffer, target.offset + offset, size, pattern);
#else
        const VkDeviceAddressRangeKHR range{ vulkan::addressIn(list.core, dst, offset), size };
        vulkan::deviceOf(list).vkd.vkCmdFillMemoryKHR(list.native.commands, &range, vulkan::kBufferRangeFlags, pattern);
#endif
        core::noteNativeCall(list.core);
    }

    void CommandList::barrier(std::span<const GlobalBarrier> globals, std::span<const BufferBarrier> buffers, std::span<const TextureBarrier> textures) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::barrier(list.core, globals, buffers, textures);
        if (globals.empty() && buffers.empty() && textures.empty())
        {
            return;
        }
        vulkan::ListNative& native = list.native;
        native.globals.clear();
        native.aliasing.clear();
        native.buffers.clear();
        native.images.clear();
        const bool colorAttachmentRead = list.core.device->capabilities().colorAttachmentRead;
        for (const GlobalBarrier& global : globals)
        {
            native.globals.push_back(vulkan::globalBarrierOf(global, colorAttachmentRead));
        }
        // Every buffer and texture is `EXCLUSIVE` in the one family every queue is in, so no barrier transfers ownership.
        for (const BufferBarrier& buffer : buffers)
        {
            native.buffers.push_back(
                VkBufferMemoryBarrier2{ .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                                        .srcStageMask = vulkan::stagesOf(buffer.srcStage),
                                        .srcAccessMask = vulkan::accessesOf(buffer.srcAccess),
                                        .dstStageMask = vulkan::stagesOf(buffer.dstStage),
                                        .dstAccessMask = vulkan::accessesOf(buffer.dstAccess),
                                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                        .buffer = vulkan::bufferPayload(*list.core.device, buffer.buffer)->buffer,
                                        .offset = buffer.offset,
                                        .size = buffer.size }
            );
#if defined(ROJORHI_VULKAN_SETS)
            vulkan::toBlockRange(native.buffers.back(), *vulkan::bufferPayload(*list.core.device, buffer.buffer));
#endif
        }
        for (const TextureBarrier& texture : textures)
        {
            const vulkan::NativeTexture* payload = vulkan::texturePayload(*list.core.device, texture.texture);
            vulkan::appendTextureBarrier(texture, *payload, native);
        }
        if (!native.aliasing.empty())
        {
            VkDependencyInfo availability{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
            availability.memoryBarrierCount = static_cast<uint32_t>(native.aliasing.size());
            availability.pMemoryBarriers = native.aliasing.data();
            vulkan::recordBarrier(list, availability);
        }
        vulkan::sendBarriers(list);
    }

    namespace vulkan {
        void beginNativeScope(CommandListImpl& list, std::string_view label)
        {
            // A device without debug markers skips the label. The scope is still recorded and, with scope
            // timings enabled, timed.
            // The label opens first and closes last, so a capture shows the timestamps inside it.
            const DeviceImpl& impl = deviceOf(list);
            if (list.core.device->marksScopes() && impl.vki.vkCmdBeginDebugUtilsLabelEXT != nullptr)
            {
                // Copy the caller's string because the scope record's copy may sit in the frame arena, whose upload
                // memory the CPU reads uncached. An empty label takes the core's default.
                ListNative& native = list.native;
                native.event.assign(label.empty() ? list.core.scopeLog.back().label : label);
                VkDebugUtilsLabelEXT info{ VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT };
                info.pLabelName = native.event.c_str();
                impl.vki.vkCmdBeginDebugUtilsLabelEXT(native.commands, &info);
                core::noteNativeCall(list.core);
            }
            beginTimedScope(list);
        }

        void endNativeScope(CommandListImpl& list)
        {
            endTimedScope(list);
            const DeviceImpl& impl = deviceOf(list);
            if (list.core.device->marksScopes() && impl.vki.vkCmdEndDebugUtilsLabelEXT != nullptr)
            {
                impl.vki.vkCmdEndDebugUtilsLabelEXT(list.native.commands);
                core::noteNativeCall(list.core);
            }
        }
    } // namespace vulkan

    void CommandList::beginScope(std::string_view label) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::beginScope(list.core, label);
        vulkan::beginNativeScope(list, label);
    }

    void CommandList::endScope() noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::endScope(list.core);
        vulkan::endNativeScope(list);
    }

    void CommandList::declareAccessChecked(std::span<const ResourceAccess> accesses) noexcept
    {
        // A record for the validation tracker only: no native call.
        core::declareAccess(CommandListImpl::of(*this).core, accesses);
    }

    // Vulkan creates no upscaler, so valid recording cannot reach the abort.
    void CommandList::upscale(Upscaler upscaler, const UpscaleParams& params) noexcept
    {
        core::upscale(CommandListImpl::of(*this).core, upscaler, params);
        vulkan::notImplemented("CommandList::upscale");
    }
} // namespace rojoRHI
