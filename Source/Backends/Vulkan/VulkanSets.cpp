//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanSets.cpp
/// @brief Implements, for a `sets` build, the global descriptor set and the views and samplers written into it.
//----------------------------------------------------------------------------------------------------------------------

// A `heap` build removes this file (`xmake/targets.lua`).
#include "VulkanSets.h"

#include "Core/Counters.h"
#include "Core/Textures.h"
#include "TestSeams.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"
#include "VulkanRecording.h"
#include "VulkanResources.h"

#include <array>
#include <cstdint>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace rojoRHI::vulkan {
    namespace {
        template<typename T> uint64_t handleBits(T handle)
        {
            return reinterpret_cast<uint64_t>(handle);
        }

        // A slot is written while other slots are bound and in use, and most slots are never written at all.
        constexpr VkDescriptorBindingFlags kBindingFlags =
            VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;

        VkWriteDescriptorSet slotWrite(const DeviceImpl& impl, uint32_t binding, uint32_t slot, VkDescriptorType type, const VkDescriptorImageInfo& image)
        {
            VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            write.dstSet = impl.globalSet.set;
            write.dstBinding = binding;
            write.dstArrayElement = slot;
            write.descriptorCount = 1;
            write.descriptorType = type;
            write.pImageInfo = &image;
            return write;
        }

        // The host synchronizes its own writes of the set, so the caller holds `GlobalSet::writes`; the device may be
        // using other slots.
        void updateSet(DeviceImpl& impl, uint32_t count, const VkWriteDescriptorSet* writes)
        {
            impl.vkd.vkUpdateDescriptorSets(impl.device, count, writes, 0, nullptr);
        }

        // The caller holds `GlobalSet::writes`.
        void writeSamplerSlot(DeviceImpl& impl, uint32_t slot, VkSampler sampler)
        {
            const VkDescriptorImageInfo info{ sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
            const VkWriteDescriptorSet write = slotWrite(impl, kSamplerBinding, slot, VK_DESCRIPTOR_TYPE_SAMPLER, info);
            updateSet(impl, 1, &write);
        }

        VkResult createImageView(DeviceImpl& impl, const core::TextureRecord& texture, const TextureViewDesc& desc, VkImageView& view)
        {
            const auto& native = *static_cast<const NativeTexture*>(texture.native);
            VkImageViewUsageCreateInfo usage;
            const VkImageViewCreateInfo info = imageViewInfo(native.image, texture.format, desc, usage);
            const VkResult result = impl.vkd.vkCreateImageView(impl.device, &info, nullptr, &view);
            if (result == VK_SUCCESS && impl.vki.vkSetDebugUtilsObjectNameEXT != nullptr)
            {
                setName(impl.vki, impl.device, VK_OBJECT_TYPE_IMAGE_VIEW, handleBits(view), std::format("{}.view", texture.label));
            }
            return result;
        }

        VkResult createNativeSampler(DeviceImpl& impl, const SamplerDesc& desc, const std::string& label, VkSampler& sampler)
        {
            const VkSamplerCreateInfo info = samplerInfo(desc);
            const VkResult result = impl.vkd.vkCreateSampler(impl.device, &info, nullptr, &sampler);
            if (result == VK_SUCCESS && impl.vki.vkSetDebugUtilsObjectNameEXT != nullptr)
            {
                setName(impl.vki, impl.device, VK_OBJECT_TYPE_SAMPLER, handleBits(sampler), label);
            }
            return result;
        }

        VkImageUsageFlags imageUsage(const TextureViewDesc& desc)
        {
            return desc.usage == TextureUsage::Storage ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT;
        }
    } // namespace

    Result<void> createGlobalSet(DeviceImpl& impl, GlobalSet& global)
    {
        const HeapSlots slots = setSlots(impl.floor.properties);
        const auto binding = [](uint32_t number, VkDescriptorType type, uint32_t count) {
            return VkDescriptorSetLayoutBinding{ number, type, count, kShaderStages, nullptr };
        };
        const std::array bindings{
            binding(kSampledImageBinding, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, slots.views),
            binding(kStorageImageBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, slots.views),
            binding(kSamplerBinding, VK_DESCRIPTOR_TYPE_SAMPLER, slots.samplers),
        };
        const std::array<VkDescriptorBindingFlags, bindings.size()> flags{ kBindingFlags, kBindingFlags, kBindingFlags };
        VkDescriptorSetLayoutBindingFlagsCreateInfo bindingFlags{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO };
        bindingFlags.bindingCount = static_cast<uint32_t>(flags.size());
        bindingFlags.pBindingFlags = flags.data();
        VkDescriptorSetLayoutCreateInfo layout{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        layout.pNext = &bindingFlags;
        layout.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
        layout.bindingCount = static_cast<uint32_t>(bindings.size());
        layout.pBindings = bindings.data();

        // The floor's limits bound each array alone; a driver may still refuse the three together.
        VkDescriptorSetLayoutSupport support{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT };
        impl.vkd.vkGetDescriptorSetLayoutSupport(impl.device, &layout, &support);
        if (support.supported != VK_TRUE)
        {
            return std::unexpected(
                Error{ ErrorCategory::Unsupported,
                       std::format(
                           "the device cannot hold one descriptor set of {} sampled images, {} storage images and {} samplers",
                           slots.views,
                           slots.views,
                           slots.samplers
                       ) }
            );
        }

        core::DeviceCounts& counts = impl.core.counts();
        if (const VkResult result = impl.vkd.vkCreateDescriptorSetLayout(impl.device, &layout, nullptr, &global.setLayout); result != VK_SUCCESS)
        {
            return std::unexpected(failure(result, "vkCreateDescriptorSetLayout of the global set"));
        }
        core::DeviceCounts::add(counts.nativeCreateCalls);

        const std::array sizes{
            VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, slots.views },
            VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, slots.views },
            VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_SAMPLER, slots.samplers },
        };
        VkDescriptorPoolCreateInfo pool{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        pool.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        pool.maxSets = 1;
        pool.poolSizeCount = static_cast<uint32_t>(sizes.size());
        pool.pPoolSizes = sizes.data();
        if (const VkResult result = impl.vkd.vkCreateDescriptorPool(impl.device, &pool, nullptr, &global.pool); result != VK_SUCCESS)
        {
            return std::unexpected(failure(result, "vkCreateDescriptorPool of the global set"));
        }
        core::DeviceCounts::add(counts.nativeCreateCalls);

        VkDescriptorSetAllocateInfo allocation{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        allocation.descriptorPool = global.pool;
        allocation.descriptorSetCount = 1;
        allocation.pSetLayouts = &global.setLayout;
        if (const VkResult result = impl.vkd.vkAllocateDescriptorSets(impl.device, &allocation, &global.set); result != VK_SUCCESS)
        {
            return std::unexpected(failure(result, "vkAllocateDescriptorSets of the global set"));
        }

        static_assert(kSetNumber == 0, "the pipeline layout has the one set");
        const VkPushConstantRange push{ kShaderStages, 0, kPushBytes };
        VkPipelineLayoutCreateInfo pipeline{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        pipeline.setLayoutCount = 1;
        pipeline.pSetLayouts = &global.setLayout;
        pipeline.pushConstantRangeCount = 1;
        pipeline.pPushConstantRanges = &push;
        if (const VkResult result = impl.vkd.vkCreatePipelineLayout(impl.device, &pipeline, nullptr, &global.pipelineLayout); result != VK_SUCCESS)
        {
            return std::unexpected(failure(result, "vkCreatePipelineLayout of the global set"));
        }
        core::DeviceCounts::add(counts.nativeCreateCalls);

        if (impl.vki.vkSetDebugUtilsObjectNameEXT != nullptr)
        {
            setName(impl.vki, impl.device, VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT, handleBits(global.setLayout), "rojorhi.set-layout");
            setName(impl.vki, impl.device, VK_OBJECT_TYPE_DESCRIPTOR_POOL, handleBits(global.pool), "rojorhi.descriptor-pool");
            setName(impl.vki, impl.device, VK_OBJECT_TYPE_DESCRIPTOR_SET, handleBits(global.set), "rojorhi.descriptor-set");
            setName(impl.vki, impl.device, VK_OBJECT_TYPE_PIPELINE_LAYOUT, handleBits(global.pipelineLayout), "rojorhi.pipeline-layout");
        }
        return {};
    }

    void destroyGlobalSet(DeviceImpl& impl, GlobalSet& global)
    {
        if (global.pipelineLayout != VK_NULL_HANDLE)
        {
            impl.vkd.vkDestroyPipelineLayout(impl.device, global.pipelineLayout, nullptr);
        }
        // The pool frees its set.
        if (global.pool != VK_NULL_HANDLE)
        {
            impl.vkd.vkDestroyDescriptorPool(impl.device, global.pool, nullptr);
        }
        if (global.setLayout != VK_NULL_HANDLE)
        {
            impl.vkd.vkDestroyDescriptorSetLayout(impl.device, global.setLayout, nullptr);
        }
        global.pipelineLayout = VK_NULL_HANDLE;
        global.pool = VK_NULL_HANDLE;
        global.set = VK_NULL_HANDLE;
        global.setLayout = VK_NULL_HANDLE;
    }

    void bindGlobalSet(DeviceImpl& impl, CommandListImpl& list, QueueType type)
    {
        const auto bind = [&](VkPipelineBindPoint point) {
            impl.vkd.vkCmdBindDescriptorSets(list.native.commands, point, impl.globalSet.pipelineLayout, kSetNumber, 1, &impl.globalSet.set, 0, nullptr);
            core::noteNativeCall(list.core);
        };
        bind(VK_PIPELINE_BIND_POINT_COMPUTE);
        if (type == QueueType::Graphics)
        {
            bind(VK_PIPELINE_BIND_POINT_GRAPHICS);
        }
    }

    void writeImageSlot(DeviceImpl& impl, uint32_t slot, VkImageView view, VkImageUsageFlags usage)
    {
        // Shader reads and writes both use GENERAL.
        const VkDescriptorImageInfo image{ VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL };
        std::array<VkWriteDescriptorSet, 2> writes{};
        uint32_t count = 0;
        if ((usage & VK_IMAGE_USAGE_SAMPLED_BIT) != 0)
        {
            writes[count++] = slotWrite(impl, kSampledImageBinding, slot, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, image);
        }
        if ((usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0)
        {
            writes[count++] = slotWrite(impl, kStorageImageBinding, slot, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, image);
        }
        const std::lock_guard lock(impl.globalSet.writes);
        updateSet(impl, count, writes.data());
    }

    void retireView(void* context, void* native)
    {
        const DeviceImpl& impl = *static_cast<const DeviceImpl*>(context);
        impl.vkd.vkDestroyImageView(impl.device, static_cast<VkImageView>(native), nullptr);
    }

    void retireSampler(void* context, void* native)
    {
        const DeviceImpl& impl = *static_cast<const DeviceImpl*>(context);
        impl.vkd.vkDestroySampler(impl.device, static_cast<VkSampler>(native), nullptr);
    }
} // namespace rojoRHI::vulkan

namespace rojoRHI {
    // A slot's native object is made with the slot and destroyed when the core retires it, so no pending work holds it.
    // The one exception is a sampler that `writeSampler` replaces: the caller promises that no submitted, unretired work
    // reads the slot, so it is destroyed once the set no longer names it, and rewrites do not pile samplers up against
    // the device's allocation limit.
    // The core forbids destroying a still-viewed texture and defers the image's destruction to frame retirement.
    Result<ViewIndex> Device::createView(Texture texture, const TextureViewDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const core::TextureRecord& record = core::checkView(impl.core, texture, desc);
        VkImageView view = VK_NULL_HANDLE;
        const VkResult result = vulkan::takeDescriptorWriteFailure() ? VK_ERROR_OUT_OF_HOST_MEMORY : vulkan::createImageView(impl, record, desc, view);
        if (result != VK_SUCCESS)
        {
            return std::unexpected(vulkan::failure(result, std::format("vkCreateImageView of view of texture \"{}\"", record.label)));
        }
        Result<ViewIndex> slot = core::addView(impl.core, texture, view);
        if (!slot)
        {
            impl.vkd.vkDestroyImageView(impl.device, view, nullptr);
            return slot;
        }
        vulkan::writeImageSlot(impl, std::to_underlying(*slot), view, vulkan::imageUsage(desc));
        return slot;
    }

    void Device::writeView(IndexRange range, uint32_t index, Texture texture, const TextureViewDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const core::TextureRecord& record = core::checkViewWrite(impl.core, range, index, texture, desc);
        VkImageView view = VK_NULL_HANDLE;
        vulkan::requireSuccess(vulkan::createImageView(impl, record, desc, view), "vkCreateImageView of view of texture \"{}\"", record.label);
        if (!core::placeView(impl.core, range, index, texture, view))
        {
            impl.vkd.vkDestroyImageView(impl.device, view, nullptr);
            return;
        }
        core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
        vulkan::writeImageSlot(impl, range.base + index, view, vulkan::imageUsage(desc));
    }

    Result<SamplerIndex> Device::createSampler(const SamplerDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const std::string label = core::checkSampler(impl.core, desc);
        // One sampler call at a time, so at most one sampler is live beyond those the slots hold.
        const std::lock_guard lock(impl.globalSet.writes);
        VkSampler sampler = VK_NULL_HANDLE;
        const VkResult result = vulkan::takeDescriptorWriteFailure() ? VK_ERROR_OUT_OF_HOST_MEMORY : vulkan::createNativeSampler(impl, desc, label, sampler);
        if (result != VK_SUCCESS)
        {
            return std::unexpected(vulkan::failure(result, std::format("vkCreateSampler of sampler \"{}\"", label)));
        }
        Result<SamplerIndex> slot = core::addSampler(impl.core, sampler);
        if (!slot)
        {
            impl.vkd.vkDestroySampler(impl.device, sampler, nullptr);
            return slot;
        }
        vulkan::writeSamplerSlot(impl, std::to_underlying(*slot), sampler);
        return slot;
    }

    void Device::writeSampler(IndexRange range, uint32_t index, const SamplerDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const std::string label = core::checkSamplerWrite(impl.core, range, index, desc);
        const std::lock_guard lock(impl.globalSet.writes);
        VkSampler sampler = VK_NULL_HANDLE;
        vulkan::requireSuccess(vulkan::createNativeSampler(impl, desc, label, sampler), "vkCreateSampler of sampler \"{}\"", label);
        const std::optional<void*> replaced = core::placeSamplerNow(impl.core, range, index, sampler);
        if (!replaced)
        {
            impl.vkd.vkDestroySampler(impl.device, sampler, nullptr);
            return;
        }
        core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
        vulkan::writeSamplerSlot(impl, range.base + index, sampler);
        // Only after the set names the new one. Null on the slot's first write.
        impl.vkd.vkDestroySampler(impl.device, static_cast<VkSampler>(*replaced), nullptr);
    }
} // namespace rojoRHI
