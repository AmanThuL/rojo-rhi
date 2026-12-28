//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanDraws.cpp
/// @brief Records Vulkan pipeline binding, push data or push constants, draws and dispatches; `VulkanRecording.h` declares the list state.
//----------------------------------------------------------------------------------------------------------------------

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#if defined(ROJORHI_VULKAN_SETS)
#include "VulkanBlocks.h"
#endif
#include "VulkanDevice.h"
#include "VulkanPipelines.h"
#include "VulkanRecording.h"
#include "VulkanResources.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rojoRHI {
    namespace {
#if defined(ROJORHI_VULKAN_SETS)
        // `VulkanSets.h` owns the push constants' layout.
        static_assert(vulkan::kPushRootOffset == 0);
        constexpr uint32_t kRecordOffset = vulkan::kPushRecordOffset;
        constexpr uint32_t kStrideOffset = vulkan::kPushStrideOffset;
        constexpr uint32_t kPushDataBytes = vulkan::kPushBytes;
#else
        // Chapter 05 places the root `Addr` at 0, the record `Addr` at 8 and the record stride at 16.
        constexpr uint32_t kRecordOffset = 8;
        constexpr uint32_t kStrideOffset = 16;
        constexpr uint32_t kPushDataBytes = 20;
#endif
        constexpr uint32_t kDrawCommandOffset = sizeof(uint32_t);

        static_assert(sizeof(DrawIndirectArgs) == kDrawCommandOffset + sizeof(VkDrawIndirectCommand));
        static_assert(sizeof(DrawIndexedIndirectArgs) == kDrawCommandOffset + sizeof(VkDrawIndexedIndirectCommand));
        static_assert(sizeof(DrawMeshTasksIndirectArgs) == kDrawCommandOffset + sizeof(VkDrawMeshTasksIndirectCommandEXT));

#if defined(ROJORHI_VULKAN_SETS)
        void pushData(CommandListImpl& list, const void* data, size_t size, uint32_t offset = 0)
        {
            DeviceImpl& impl = vulkan::deviceOf(list);
            impl.vkd.vkCmdPushConstants(list.native.commands, impl.globalSet.pipelineLayout, vulkan::kShaderStages, offset, static_cast<uint32_t>(size), data);
            core::noteNativeCall(list.core);
        }
#else
        void pushData(CommandListImpl& list, const void* data, size_t size, uint32_t offset = 0)
        {
            VkPushDataInfoEXT push{ VK_STRUCTURE_TYPE_PUSH_DATA_INFO_EXT };
            push.offset = offset;
            push.data = { data, size };
            vulkan::deviceOf(list).vkd.vkCmdPushDataEXT(list.native.commands, &push);
            core::noteNativeCall(list.core);
        }
#endif

        void pushBlock(CommandListImpl& list, VkDeviceAddress root, VkDeviceAddress record, uint32_t stride, uint32_t begin, uint32_t end)
        {
            std::array<std::byte, kPushDataBytes> block;
            std::memcpy(block.data(), &root, sizeof(root));
            std::memcpy(block.data() + kRecordOffset, &record, sizeof(record));
            std::memcpy(block.data() + kStrideOffset, &stride, sizeof(stride));
            pushData(list, block.data() + begin, end - begin, begin);
        }

        void prepareDraw(CommandListImpl& list, VkDeviceAddress record, uint32_t stride)
        {
            vulkan::ListNative& native = list.native;
            const VkDeviceAddress root = vulkan::decodeAddress(list.core.root);
            if (!native.pushed) [[unlikely]]
            {
                pushBlock(list, root, record, stride, 0, kPushDataBytes);
            }
            else if (native.pushedDrawRecord != record)
            {
                const uint32_t begin = native.pushedRoot == root ? kRecordOffset : 0;
                const uint32_t end = native.pushedDrawStride == stride ? kStrideOffset : kPushDataBytes;
                pushBlock(list, root, record, stride, begin, end);
            }
            else
            {
                if (native.pushedRoot != root)
                {
                    pushData(list, &root, sizeof(root));
                }
                if (native.pushedDrawStride != stride)
                {
                    pushData(list, &stride, sizeof(stride), kStrideOffset);
                }
            }
            native.pushedRoot = root;
            native.pushedDrawRecord = record;
            native.pushedDrawStride = stride;
            native.pushed = true;
        }

        void prepareDispatch(CommandListImpl& list)
        {
            const VkDeviceAddress root = vulkan::decodeAddress(list.core.root);
            // A shader's statically used push values must be set before dispatch (VUID-vkCmdDispatch-None-11376), so the
            // first push writes the whole block. Compute leaves any previously pushed draw record in place.
            if (!list.native.pushed) [[unlikely]]
            {
                prepareDraw(list, 0, 0);
            }
            else if (list.native.pushedRoot != root)
            {
                pushData(list, &root, sizeof(root));
                list.native.pushedRoot = root;
            }
        }

        void prepareDirectDraw(CommandListImpl& list)
        {
            prepareDraw(list, vulkan::deviceOf(list).zeroRecord.address, 0);
        }

        void bindIndexBuffer(CommandListImpl& list, Buffer indices, IndexType type)
        {
            vulkan::ListNative& native = list.native;
            if (native.indexBuffer != indices || native.indexType != type)
            {
                DeviceImpl& impl = vulkan::deviceOf(list);
                const vulkan::NativeBuffer& buffer = *vulkan::bufferPayload(impl.core, indices);
#if defined(ROJORHI_VULKAN_SETS)
                // The range's offset, a multiple of 16, is a multiple of the index size
                // (VUID-vkCmdBindIndexBuffer-offset-08783). The bind runs to the end of the block's buffer.
                impl.vkd.vkCmdBindIndexBuffer(native.commands, buffer.buffer, buffer.offset, vulkan::indexTypeOf(type));
#else
                VkBindIndexBuffer3InfoKHR bind{ VK_STRUCTURE_TYPE_BIND_INDEX_BUFFER_3_INFO_KHR };
                bind.addressRange = { buffer.address, buffer.size };
                bind.addressFlags = vulkan::kBufferRangeFlags;
                bind.indexType = vulkan::indexTypeOf(type);
                impl.vkd.vkCmdBindIndexBuffer3KHR(native.commands, &bind);
#endif
                core::noteNativeCall(list.core);
                native.indexBuffer = indices;
                native.indexType = type;
            }
        }

#if defined(ROJORHI_VULKAN_SETS)
        void recordIndirectDraw(
            CommandListImpl& list,
            Addr args,
            uint32_t recordStride,
            uint32_t maxCount,
            Addr count,
            PFN_vkCmdDrawIndirect draw,
            PFN_vkCmdDrawIndirectCount drawCounted
        )
        {
            const VkDeviceAddress record = vulkan::decodeAddress(args);
            const VkDeviceAddress countAddress = vulkan::decodeAddress(count);
            const std::optional<vulkan::BlockRange> records = vulkan::blockRange(list, record);
            std::optional<vulkan::BlockRange> counted;
            if (countAddress != 0)
            {
                counted = vulkan::blockRange(list, countAddress);
            }
            if (!records || (countAddress != 0 && !counted))
            {
                return;
            }
            prepareDraw(list, record, recordStride);
            // The first command follows its record's drawId. The stride is the record stride, at least the command's size
            // and a multiple of four, and never 0 (VUID-vkCmdDrawIndirectCount-stride-03110).
            const VkDeviceSize offset = records->offset + kDrawCommandOffset;
            if (!counted)
            {
                draw(list.native.commands, records->buffer, offset, maxCount, recordStride);
            }
            else
            {
                drawCounted(list.native.commands, records->buffer, offset, counted->buffer, counted->offset, maxCount, recordStride);
            }
            core::noteNativeCall(list.core);
        }
#else
        void recordIndirectDraw(
            CommandListImpl& list,
            Addr args,
            uint32_t recordStride,
            uint32_t maxCount,
            Addr count,
            PFN_vkCmdDrawIndirect2KHR draw,
            PFN_vkCmdDrawIndirectCount2KHR drawCounted
        )
        {
            const VkDeviceAddress record = vulkan::decodeAddress(args);
            prepareDraw(list, record, recordStride);

            // The range starts at the first command and ends just after the last command (VUID-vkCmdDrawIndirect2KHR-pInfo-13110
            // and the equivalent indexed and Count2 VUIDs). Its end fits in an exactly sized buffer
            // (VUID-VkStridedDeviceAddressRangeKHR-address-11365).
            // A stride of 0 is valid for one command (VUID-vkCmdDrawIndirectCount2KHR-pInfo-13111), but the counted forms
            // crashed with STATUS_INTEGER_DIVIDE_BY_ZERO (0xC0000094) on an RTX 3080 Ti with driver 621.14, so the backend never passes 0.
            // For one record, the command size excludes the four-byte drawId and equals the range size
            // (VUID-VkStridedDeviceAddressRangeKHR-stride-10957). It meets the minimum stride
            // (VUID-vkCmdDrawIndirectCount2KHR-pInfo-13112) and is a multiple of four (VUID-vkCmdDrawIndirectCount2KHR-pInfo-13113).
            const uint32_t nativeStride = maxCount == 1 ? recordStride - kDrawCommandOffset : recordStride;
            const VkStridedDeviceAddressRangeKHR range{ record + kDrawCommandOffset, uint64_t{ maxCount } * recordStride - kDrawCommandOffset, nativeStride };
            // Both ranges are fully bound and backed by indirect storage buffers (VUID-VkDrawIndirect2InfoKHR-addressRange-13097,
            // -13107 and -13122, and VUID-VkDrawIndirectCount2InfoKHR-countAddressRange-13097, -13114 and -13122).
            const VkDeviceAddress countAddress = vulkan::decodeAddress(count);
            if (countAddress == 0)
            {
                VkDrawIndirect2InfoKHR info{ VK_STRUCTURE_TYPE_DRAW_INDIRECT_2_INFO_KHR };
                info.addressRange = range;
                info.addressFlags = vulkan::kBufferRangeFlags;
                info.drawCount = maxCount;
                draw(list.native.commands, &info);
            }
            else
            {
                VkDrawIndirectCount2InfoKHR info{ VK_STRUCTURE_TYPE_DRAW_INDIRECT_COUNT_2_INFO_KHR };
                info.addressRange = range;
                info.addressFlags = vulkan::kBufferRangeFlags;
                // The count is one uint32_t (VUID-VkDrawIndirectCount2InfoKHR-countAddressRange-13117).
                info.countAddressRange = { countAddress, sizeof(uint32_t) };
                info.countAddressFlags = vulkan::kBufferRangeFlags;
                // The floor requires a native maximum of UINT32_MAX, so every stored count satisfies
                // VUID-VkDrawIndirectCount2InfoKHR-countAddressRange-13116.
                info.maxDrawCount = maxCount;
                drawCounted(list.native.commands, &info);
            }
            core::noteNativeCall(list.core);
        }
#endif
    } // namespace

    // A record's payload is fixed from creation to retirement, so it is read with no lock.
    void CommandList::setPipeline(Pipeline pipeline) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::bindPipeline(list.core, pipeline);
        const auto* payload = static_cast<const vulkan::PipelinePayload*>(list.core.device->pool<Pipeline>().native(pipeline));
        VkPipeline& bound = list.native.bound[payload->point == VK_PIPELINE_BIND_POINT_COMPUTE ? 1 : 0];
        if (bound != payload->pipeline)
        {
            vulkan::deviceOf(list).vkd.vkCmdBindPipeline(list.native.commands, payload->point, payload->pipeline);
            core::noteNativeCall(list.core);
            bound = payload->pipeline;
        }
#if defined(ROJORHI_VULKAN_SETS)
        if (payload->readsColorAttachment && !list.native.passColorReadSetBound && list.native.passColorReadSet != VK_NULL_HANDLE)
        {
            DeviceImpl& impl = vulkan::deviceOf(list);
            impl.vkd.vkCmdBindDescriptorSets(
                list.native.commands,
                VK_PIPELINE_BIND_POINT_GRAPHICS,
                impl.globalSet.colorReadPipelineLayout,
                vulkan::kColorReadSetNumber,
                1,
                &list.native.passColorReadSet,
                0,
                nullptr
            );
            core::noteNativeCall(list.core);
            list.native.passColorReadSetBound = true;
        }
#endif
        if (payload->defaultTopology != VK_PRIMITIVE_TOPOLOGY_MAX_ENUM)
        {
            // Even binding the same pipeline resets a topology that the caller may have changed.
            vulkan::deviceOf(list).vkd.vkCmdSetPrimitiveTopology(list.native.commands, payload->defaultTopology);
            core::noteNativeCall(list.core);
        }
    }

    void CommandList::setRoot(Addr root) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        // An `Addr` is the buffer's device address, so the next draw or dispatch pushes it as is.
        // Push data has no pipeline layout to match and survives every pipeline bind, as the push constants of a `sets`
        // build's one layout do.
        core::setRoot(list.core, root);
    }

    void CommandList::draw(uint32_t vertices, uint32_t instances, uint32_t firstVertex, uint32_t firstInstance) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::draw(list.core, vertices, instances);
        if (vertices == 0 || instances == 0)
        {
            return;
        }
        prepareDirectDraw(list);
        vulkan::deviceOf(list).vkd.vkCmdDraw(list.native.commands, vertices, instances, firstVertex, firstInstance);
        core::noteNativeCall(list.core);
    }

    void CommandList::drawIndexed(
        Buffer indices, IndexType type, uint32_t count, uint32_t instances, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance
    ) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawIndexed(list.core, indices, type, count, instances, firstIndex);
        if (count == 0 || instances == 0)
        {
            return;
        }
        prepareDirectDraw(list);
        bindIndexBuffer(list, indices, type);
        vulkan::deviceOf(list).vkd.vkCmdDrawIndexed(list.native.commands, count, instances, firstIndex, baseVertex, firstInstance);
        core::noteNativeCall(list.core);
    }

    void CommandList::drawMeshTasks(uint32_t x, uint32_t y, uint32_t z) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawMeshTasks(list.core, x, y, z);
        if (x == 0 || y == 0 || z == 0)
        {
            return;
        }
#if defined(ROJORHI_VULKAN_SETS)
        // A `sets` build creates no mesh pipeline, so no valid list reaches this.
        vulkan::notImplemented("CommandList::drawMeshTasks");
#else
        prepareDirectDraw(list);
        vulkan::deviceOf(list).vkd.vkCmdDrawMeshTasksEXT(list.native.commands, x, y, z);
        core::noteNativeCall(list.core);
#endif
    }

    void CommandList::drawIndirect(Addr args, uint32_t maxCount, Addr count) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawIndirect(list.core, args, maxCount, count);
        if (maxCount == 0)
        {
            return;
        }
        const vulkan::DeviceTable& vk = vulkan::deviceOf(list).vkd;
#if defined(ROJORHI_VULKAN_SETS)
        recordIndirectDraw(list, args, sizeof(DrawIndirectArgs), maxCount, count, vk.vkCmdDrawIndirect, vk.vkCmdDrawIndirectCount);
#else
        recordIndirectDraw(list, args, sizeof(DrawIndirectArgs), maxCount, count, vk.vkCmdDrawIndirect2KHR, vk.vkCmdDrawIndirectCount2KHR);
#endif
    }

    void CommandList::drawIndexedIndirect(Buffer indices, IndexType type, Addr args, uint32_t maxCount, Addr count) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawIndexedIndirect(list.core, indices, args, maxCount, count);
        if (maxCount == 0)
        {
            return;
        }
        bindIndexBuffer(list, indices, type);
        const vulkan::DeviceTable& vk = vulkan::deviceOf(list).vkd;
#if defined(ROJORHI_VULKAN_SETS)
        recordIndirectDraw(list, args, sizeof(DrawIndexedIndirectArgs), maxCount, count, vk.vkCmdDrawIndexedIndirect, vk.vkCmdDrawIndexedIndirectCount);
#else
        recordIndirectDraw(list, args, sizeof(DrawIndexedIndirectArgs), maxCount, count, vk.vkCmdDrawIndexedIndirect2KHR, vk.vkCmdDrawIndexedIndirectCount2KHR);
#endif
    }

    void CommandList::drawMeshTasksIndirect(Addr args, uint32_t maxCount, Addr count) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::drawMeshTasksIndirect(list.core, args, maxCount, count);
        if (maxCount == 0)
        {
            return;
        }
#if defined(ROJORHI_VULKAN_SETS)
        vulkan::notImplemented("CommandList::drawMeshTasksIndirect");
#else
        const vulkan::DeviceTable& vk = vulkan::deviceOf(list).vkd;
        recordIndirectDraw(
            list, args, sizeof(DrawMeshTasksIndirectArgs), maxCount, count, vk.vkCmdDrawMeshTasksIndirect2EXT, vk.vkCmdDrawMeshTasksIndirectCount2EXT
        );
#endif
    }

    void CommandList::dispatch(uint32_t x, uint32_t y, uint32_t z) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::dispatch(list.core, x, y, z);
        if (x == 0 || y == 0 || z == 0)
        {
            return;
        }
        prepareDispatch(list);
        vulkan::deviceOf(list).vkd.vkCmdDispatch(list.native.commands, x, y, z);
        core::noteNativeCall(list.core);
    }

    void CommandList::dispatchIndirect(Addr args) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        core::dispatchIndirect(list.core, args);
#if defined(ROJORHI_VULKAN_SETS)
        const std::optional<vulkan::BlockRange> command = vulkan::blockRange(list, vulkan::decodeAddress(args));
        if (!command)
        {
            return;
        }
        prepareDispatch(list);
        vulkan::deviceOf(list).vkd.vkCmdDispatchIndirect(list.native.commands, command->buffer, command->offset);
#else
        prepareDispatch(list);
        VkDispatchIndirect2InfoKHR info{ VK_STRUCTURE_TYPE_DISPATCH_INDIRECT_2_INFO_KHR };
        info.addressRange = { vulkan::decodeAddress(args), sizeof(VkDispatchIndirectCommand) };
        info.addressFlags = vulkan::kBufferRangeFlags;
        vulkan::deviceOf(list).vkd.vkCmdDispatchIndirect2KHR(list.native.commands, &info);
#endif
        core::noteNativeCall(list.core);
    }
} // namespace rojoRHI
