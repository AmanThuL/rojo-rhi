//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanCapabilities.cpp
/// @brief Implements the physical-device query and the capability, limit and format reports of a device; `VulkanDevice.h` declares them.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanDevice.h"

#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "VulkanCommon.h"
#include "VulkanResources.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <vector>

namespace rojoRHI::vulkan {
    namespace {
        // The sample counts of a 2D optimal-tiling attachment of `format`, as `FormatCapabilities::sampleCounts` sets
        // them: Vulkan's VkSampleCountFlagBits use the same bit for each count. Vulkan answers for the usages it is asked
        // about, so the query carries every usage a multisampled texture of the format may have: the attachment, copies,
        // which every non-Transient texture allows, and sampling where the format is sampled. Storage never is (VU-rojo-texture-0008).
        Result<uint32_t> attachmentSampleCounts(const InstanceTable& table, VkPhysicalDevice physical, VkFormat format, bool depth, bool sampled)
        {
            VkPhysicalDeviceImageFormatInfo2 info{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2 };
            info.format = format;
            info.type = VK_IMAGE_TYPE_2D;
            info.tiling = VK_IMAGE_TILING_OPTIMAL;
            info.usage = (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | (sampled ? VkImageUsageFlags{ VK_IMAGE_USAGE_SAMPLED_BIT } : 0u);
            VkImageFormatProperties2 properties{ VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 };
            const VkResult result = table.vkGetPhysicalDeviceImageFormatProperties2(physical, &info, &properties);
            if (result == VK_ERROR_FORMAT_NOT_SUPPORTED)
            {
                return 1u;
            }
            if (result != VK_SUCCESS)
            {
                return std::unexpected(failure(result, "vkGetPhysicalDeviceImageFormatProperties2"));
            }
            return properties.imageFormatProperties.sampleCounts;
        }

        FormatCapabilities intersect(const FormatCapabilities& ceiling, const FormatCapabilities& native)
        {
            FormatCapabilities capabilities;
            capabilities.sampled = ceiling.sampled && native.sampled;
            capabilities.filterLinear = ceiling.filterLinear && native.filterLinear;
            capabilities.storageRead = ceiling.storageRead && native.storageRead;
            capabilities.storageWrite = ceiling.storageWrite && native.storageWrite;
            capabilities.colorAttachment = ceiling.colorAttachment && native.colorAttachment;
            capabilities.blend = ceiling.blend && native.blend;
            capabilities.depthAttachment = ceiling.depthAttachment && native.depthAttachment;
            capabilities.resolve = ceiling.resolve && native.resolve;
            capabilities.sparse = false; // Until the backend maps tiles.
            capabilities.sampleCounts = (ceiling.sampleCounts & native.sampleCounts) | 1u;
            return capabilities;
        }

        // The classes of wave operation a compute entry may use. Without the compute stage or the basic operations, which
        // every device has, it may use none.
        uint32_t waveClassesOf(const VkPhysicalDeviceVulkan11Properties& properties)
        {
            const VkSubgroupFeatureFlags operations = properties.subgroupSupportedOperations;
            if ((properties.subgroupSupportedStages & VK_SHADER_STAGE_COMPUTE_BIT) == 0 || (operations & VK_SUBGROUP_FEATURE_BASIC_BIT) == 0)
            {
                return 0;
            }
            return ((operations & VK_SUBGROUP_FEATURE_BALLOT_BIT) != 0 ? core::kWaveBallot : 0u) |
                   ((operations & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT) != 0 ? core::kWaveArithmetic : 0u);
        }
    } // namespace

    PhysicalDeviceReport queryPhysicalDevice(const InstanceTable& table, VkPhysicalDevice physical)
    {
        PhysicalDeviceReport report;
        FloorQuery& query = report.query;
        VkPhysicalDeviceProperties& base = query.properties.core.properties;
        table.vkGetPhysicalDeviceProperties(physical, &base);
        report.name = base.deviceName;
        report.type = base.deviceType;
#if defined(ROJORHI_VULKAN_SETS)
        if (base.apiVersion < VK_API_VERSION_1_3)
#else
        if (base.apiVersion < VK_API_VERSION_1_4)
#endif
        {
            return report;
        }

        Result<std::vector<VkExtensionProperties>> extensions =
            enumerate<VkExtensionProperties>("vkEnumerateDeviceExtensionProperties", [&](uint32_t* count, VkExtensionProperties* data) {
                return table.vkEnumerateDeviceExtensionProperties(physical, nullptr, count, data);
            });
        if (!extensions)
        {
            report.queried = std::unexpected(std::move(extensions.error()));
            return report;
        }
        query.extensions = extensionSet(*extensions);
        query.features.link(query.extensions);
        table.vkGetPhysicalDeviceFeatures2(physical, &query.features.core);
        query.features.unlink();
        query.properties.link(query.extensions);
        table.vkGetPhysicalDeviceProperties2(physical, &query.properties.core);
        query.properties.unlink();
        // A descriptor heap is one buffer, so the floor, the limits and the allocation all take its size as at most the
        // largest buffer (VUID-VkBufferCreateInfo-size-06409).
        VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap = query.properties.descriptorHeap;
        heap.maxResourceHeapSize = std::min(heap.maxResourceHeapSize, query.properties.v13.maxBufferSize);
        heap.maxSamplerHeapSize = std::min(heap.maxSamplerHeapSize, query.properties.v13.maxBufferSize);
        for (const FormatGuarantee& row : formatGuarantees())
        {
            VkFormatProperties3 features{ VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 };
            VkFormatProperties2 properties{ VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &features };
            table.vkGetPhysicalDeviceFormatProperties2(physical, row.native, &properties);
            query.formatFeatures[static_cast<size_t>(row.format)] = features.optimalTilingFeatures;
        }
#if defined(ROJORHI_VULKAN_FEATURES_FLOOR)
        maskToAndroidFloor(query);
#endif
        return report;
    }

    Result<void> floorOf(const PhysicalDeviceReport& report)
    {
        if (!report.queried)
        {
            const Error& error = report.queried.error();
            return std::unexpected(Error{ error.category, std::format("{} ({})", error.message, report.name) });
        }
        return checkFloor(report.name, report.query);
    }

    Result<void> reportCapabilities(DeviceImpl& impl)
    {
        const FloorQuery& query = impl.floor;
        const VkPhysicalDeviceProperties& properties = query.properties.core.properties;
        const VkPhysicalDeviceLimits& native = properties.limits;
        const VkPhysicalDeviceMeshShaderPropertiesEXT& mesh = query.properties.meshShader;
        const bool localRead = hasLocalRead(query);
#if defined(ROJORHI_VULKAN_SETS)
        const HeapSlots slots = setSlots(query.properties, localRead);
#else
        const HeapSlots slots = heapSlots(query.properties.descriptorHeap, localRead);
#endif

        impl.adapterName = properties.deviceName;
        impl.floorName = std::format(
            "Vulkan {}.{}.{}",
            VK_API_VERSION_MAJOR(properties.apiVersion),
            VK_API_VERSION_MINOR(properties.apiVersion),
            VK_API_VERSION_PATCH(properties.apiVersion)
        );

        // Placement sparse and conservative rasterization wait for the entries that use them, upscalers for a runtime,
        // and capture for RenderDoc. Upload memory is in device memory where the coherent BAR type sits on the largest
        // device-local heap, the placement the suballocator uses.
        Capabilities& capabilities = impl.core.capabilities();
        capabilities.adapterName = impl.adapterName;
        capabilities.floorName = impl.floorName;
        capabilities.maxViews = slots.views;
        capabilities.maxSamplers = slots.samplers;
        capabilities.uploadInDeviceMemory = vulkan::uploadInDeviceMemory(impl.memory.properties()) && !impl.memory.smallBar();
        capabilities.placementSparse = false;
#if defined(ROJORHI_VULKAN_SETS)
        capabilities.meshTasks = false; // A `sets` build has no mesh shading, so its mesh limits are 0 too.
#else
        capabilities.meshTasks = query.features.meshShader.meshShader != VK_FALSE && query.features.meshShader.taskShader != VK_FALSE;
#endif
        capabilities.meshTasksIndirect = capabilities.meshTasks;
        // Read from what the device reports: a `sets` build enables fillModeNonSolid only where present.
        capabilities.wireframe = query.features.core.features.fillModeNonSolid != VK_FALSE;
        // A `sets` build's devices may lack what the next two read. Chapter 08 lets a stored count exceed maxCount,
        // and Vulkan bounds a stored count by maxDrawIndirectCount, so a counted draw needs that limit at UINT32_MAX.
        capabilities.vertexStageWrites = query.features.core.features.vertexPipelineStoresAndAtomics != VK_FALSE;
        capabilities.indirectDrawCount = query.features.v12.drawIndirectCount != VK_FALSE && native.maxDrawIndirectCount == UINT32_MAX;
        capabilities.float16 = query.features.v12.shaderFloat16 != VK_FALSE;
        impl.core.waveClasses() = waveClassesOf(query.properties.v11);
        capabilities.waveOps = impl.core.waveClasses() == core::kAllWaveClasses;
        // A scope's two timestamps are written by a queue of the graphics family, where every queue is, into pools reset from
        // the host, and calibrated timestamps make the begin times of different submissions comparable.
        capabilities.scopeTimings = impl.timestamps.frequency(QueueType::Graphics) != 0.0 && query.features.v12.hostQueryReset != VK_FALSE &&
                                    (query.extensions.calibratedTimestamps || query.extensions.calibratedTimestampsExt);
        capabilities.conservativeRaster = false;
        capabilities.capture = false;
#if defined(__ANDROID__)
        capabilities.sdrSwapchainFormat = Format::RGBA8Unorm;
#else
        capabilities.sdrSwapchainFormat = Format::BGRA8Unorm;
#endif
        capabilities.colorAttachmentRead = slots.colorAttachmentRead;
        capabilities.memorylessAttachments = vulkan::hasMemorylessAttachments(impl.memory.properties());
        capabilities.linearSrgbResolve = hasLinearSrgbResolve(query);
        capabilities.upscalers = {};
        capabilities.backend = Backend::Vulkan;
        capabilities.backendName = "Vulkan";

        Limits& limits = capabilities.limits;
        limits.maxViews = slots.views;
        limits.maxSamplers = slots.samplers;
        // A root block is read through its address, so only the buffer bounds it; the reference caps it.
        limits.maxRootBlockSize = 65'536;
        // The floor checks minUniformBufferOffsetAlignment is at most 256; the reference's value is 256 everywhere, the
        // alignment VU-rojo-abi-0002 checks, so a smaller native one is not reported.
        limits.rootAlignment = 256;
        limits.frameDataAlignment = 256;
#if defined(ROJORHI_VULKAN_SETS)
        // A buffer is a range of the one buffer over its memory object, so both limits bound it. The driver may round a
        // buffer's memory size up to its alignment, so the limit is a multiple of that and never rounds past them.
        const uint64_t largest = std::min(query.properties.v13.maxBufferSize, query.properties.v11.maxMemoryAllocationSize);
        limits.maxBufferSize = largest - largest % impl.bufferAlignment;
        limits.maxAddrOffset = limits.maxBufferSize - 1;
#else
        limits.maxBufferSize = query.properties.v13.maxBufferSize;
        limits.maxAddrOffset = query.properties.v13.maxBufferSize - 1;
#endif
        // Every texture type can be created with `RenderTarget` usage, so the framebuffer limits also bound its extent.
        limits.maxTextureDimension1D = std::min(native.maxImageDimension1D, native.maxFramebufferWidth);
        limits.maxTextureDimension2D = std::min({ native.maxImageDimension2D, native.maxFramebufferWidth, native.maxFramebufferHeight });
        limits.maxTextureDimension3D = std::min({ native.maxImageDimension3D, native.maxFramebufferWidth, native.maxFramebufferHeight });
        limits.maxTextureDimensionCube = std::min({ native.maxImageDimensionCube, native.maxFramebufferWidth, native.maxFramebufferHeight });
        limits.maxTextureLayers = native.maxImageArrayLayers;
        // The pipeline's attachment arrays hold the floor's 8, the most chapter 06 needs; a device that offers more
        // reports 8, as D3D12 and Metal 4 do.
        limits.maxColorAttachments = std::min(native.maxColorAttachments, vulkan::kMaxColorAttachments);
        // Vulkan has no per-sample byte budget, so the floor of 64 is what binds, as on D3D12.
        limits.maxColorBytesPerSample = 64;
        limits.maxSamplerAnisotropy = static_cast<uint32_t>(native.maxSamplerAnisotropy);
        // vkCmdClearColorImage takes no descriptor, so no count bounds the clears: UINT32_MAX, as on Metal 4.
        limits.maxStorageClearsPerFrame = UINT32_MAX;
        // The device's count, at most the largest the reference reports anywhere, 16,777,216 records, whose records
        // fit in a 384 MiB buffer: a type maximum such as 4,294,967,295 is no verified count.
        // The desktop floor requires a native count of UINT32_MAX, so it reports D3D12's verified count. Without
        // multiDrawIndirect a call draws one record.
        limits.maxDrawIndirectCount =
            query.features.core.features.multiDrawIndirect != VK_FALSE ? std::min<uint32_t>(native.maxDrawIndirectCount, 16'777'216) : 1;
        limits.maxDispatchGroups = std::min({ native.maxComputeWorkGroupCount[0], native.maxComputeWorkGroupCount[1], native.maxComputeWorkGroupCount[2] });
        limits.maxThreadsPerGroup = native.maxComputeWorkGroupInvocations;
        limits.maxGroupSize[0] = native.maxComputeWorkGroupSize[0];
        limits.maxGroupSize[1] = native.maxComputeWorkGroupSize[1];
        limits.maxGroupSize[2] = native.maxComputeWorkGroupSize[2];
        limits.maxGroupSharedMemory = native.maxComputeSharedMemorySize;
        // No pipeline allows a varying subgroup size or requires one, so every wave has the device's one size.
        limits.minWaveSize = query.properties.v11.subgroupSize;
        limits.maxWaveSize = query.properties.v11.subgroupSize;
        if (capabilities.meshTasks)
        {
            limits.maxMeshTaskGroups = std::min(
                { mesh.maxMeshWorkGroupCount[0],
                  mesh.maxMeshWorkGroupCount[1],
                  mesh.maxMeshWorkGroupCount[2],
                  mesh.maxTaskWorkGroupCount[0],
                  mesh.maxTaskWorkGroupCount[1],
                  mesh.maxTaskWorkGroupCount[2] }
            );
            limits.maxMeshTaskGroupsTotal = std::min(mesh.maxMeshWorkGroupTotalCount, mesh.maxTaskWorkGroupTotalCount);
        }

        core::FormatTable table = core::formatCeilings();
        for (const FormatGuarantee& row : formatGuarantees())
        {
            const size_t index = static_cast<size_t>(row.format);
            if (!formatFeatureEnabled(row.format, query.features))
            {
                table[index] = FormatCapabilities{};
                continue;
            }
            FormatCapabilities reported = nativeFormatCapabilities(query.formatFeatures[index]);
            if (reported.colorAttachment || reported.depthAttachment)
            {
                Result<uint32_t> counts = attachmentSampleCounts(impl.vki, impl.physical, row.native, reported.depthAttachment, reported.sampled);
                if (!counts)
                {
                    return std::unexpected(std::move(counts.error()));
                }
                reported.sampleCounts = *counts;
            }
            table[index] = intersect(table[index], reported);
        }
        impl.core.setFormatTable(table);
        return {};
    }
} // namespace rojoRHI::vulkan
