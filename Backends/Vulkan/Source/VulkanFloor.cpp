//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanFloor.cpp
/// @brief Implements the Vulkan floor of ADR 0050 over what a physical device reports, and the choices of device and queues.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanFloor.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <initializer_list>
#include <limits>
#include <type_traits>
#include <utility>

namespace rojoRHI::vulkan {
    namespace {
        std::unexpected<Error> belowFloor(std::string_view deviceName, std::string item)
        {
            return std::unexpected(Error{ ErrorCategory::Unsupported, std::format("the Vulkan floor is not met on {}: {}", deviceName, std::move(item)) });
        }

        // Links `next` after `*tail` when `present`, and moves the tail to it.
        template<typename T> void append(void**& tail, T& next, bool present)
        {
            next.pNext = nullptr;
            if (present)
            {
                *tail = &next;
                tail = &next.pNext;
            }
        }

        uint64_t roundUp(uint64_t value, uint64_t alignment)
        {
            return alignment == 0 ? value : (value + alignment - 1) / alignment * alignment;
        }

        uint32_t clampToUint32(uint64_t value)
        {
            return static_cast<uint32_t>(std::min<uint64_t>(value, std::numeric_limits<uint32_t>::max()));
        }

        // A row reads one native field, as its own type, unless it is written out.
#define ROJORHI_VULKAN_LIMIT(name, bound, atMost, field)                                                                                                       \
    FloorLimit                                                                                                                                                 \
    {                                                                                                                                                          \
        name, bound, atMost, [](const FloorQuery& query) { return static_cast<uint64_t>(query.field); },                                                       \
            [](FloorQuery& query, uint64_t value) { query.field = static_cast<std::remove_cvref_t<decltype(query.field)>>(value); }                            \
    }

        const FloorLimit kLimits[] = {
            FloorLimit{ "the resource heap's view slots (Limits::maxViews)",
                        996'926,
                        false,
                        [](const FloorQuery& query) -> uint64_t { return heapSlots(query.properties.descriptorHeap).views; },
                        [](FloorQuery& query, uint64_t value) {
                            VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap = query.properties.descriptorHeap;
                            heap.maxResourceHeapSize =
                                heap.minResourceHeapReservedRange + value * roundUp(heap.imageDescriptorSize, heap.imageDescriptorAlignment);
                        } },
            FloorLimit{ "the sampler heap's sampler slots (Limits::maxSamplers)",
                        996,
                        false,
                        [](const FloorQuery& query) -> uint64_t { return heapSlots(query.properties.descriptorHeap).samplers; },
                        [](FloorQuery& query, uint64_t value) {
                            VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap = query.properties.descriptorHeap;
                            heap.maxSamplerHeapSize =
                                heap.minSamplerHeapReservedRange + value * roundUp(heap.samplerDescriptorSize, heap.samplerDescriptorAlignment);
                        } },
            ROJORHI_VULKAN_LIMIT(
                "minUniformBufferOffsetAlignment (Limits::rootAlignment)", 256, true, properties.core.properties.limits.minUniformBufferOffsetAlignment
            ),
            ROJORHI_VULKAN_LIMIT("maxBufferSize (Limits::maxAddrOffset)", uint64_t{ 1 } << 29, false, properties.v13.maxBufferSize),
            // The texture setters change only their own image limits because lowering a shared framebuffer limit can fail an earlier row.
            FloorLimit{ "maxImageDimension1D and maxFramebufferWidth (Limits::maxTextureDimension1D)",
                        16'384,
                        false,
                        [](const FloorQuery& query) -> uint64_t {
                            const VkPhysicalDeviceLimits& limits = query.properties.core.properties.limits;
                            return std::min(limits.maxImageDimension1D, limits.maxFramebufferWidth);
                        },
                        [](FloorQuery& query, uint64_t value) {
                            VkPhysicalDeviceLimits& limits = query.properties.core.properties.limits;
                            limits.maxImageDimension1D = static_cast<uint32_t>(value);
                        } },
            FloorLimit{ "maxImageDimension2D, maxFramebufferWidth and maxFramebufferHeight (Limits::maxTextureDimension2D)",
                        16'384,
                        false,
                        [](const FloorQuery& query) -> uint64_t {
                            const VkPhysicalDeviceLimits& limits = query.properties.core.properties.limits;
                            return std::min({ limits.maxImageDimension2D, limits.maxFramebufferWidth, limits.maxFramebufferHeight });
                        },
                        [](FloorQuery& query, uint64_t value) {
                            VkPhysicalDeviceLimits& limits = query.properties.core.properties.limits;
                            limits.maxImageDimension2D = static_cast<uint32_t>(value);
                        } },
            FloorLimit{ "maxImageDimension3D, maxFramebufferWidth and maxFramebufferHeight (Limits::maxTextureDimension3D)",
                        2'048,
                        false,
                        [](const FloorQuery& query) -> uint64_t {
                            const VkPhysicalDeviceLimits& limits = query.properties.core.properties.limits;
                            return std::min({ limits.maxImageDimension3D, limits.maxFramebufferWidth, limits.maxFramebufferHeight });
                        },
                        [](FloorQuery& query, uint64_t value) {
                            VkPhysicalDeviceLimits& limits = query.properties.core.properties.limits;
                            limits.maxImageDimension3D = static_cast<uint32_t>(value);
                        } },
            FloorLimit{ "maxImageDimensionCube, maxFramebufferWidth and maxFramebufferHeight (Limits::maxTextureDimensionCube)",
                        16'384,
                        false,
                        [](const FloorQuery& query) -> uint64_t {
                            const VkPhysicalDeviceLimits& limits = query.properties.core.properties.limits;
                            return std::min({ limits.maxImageDimensionCube, limits.maxFramebufferWidth, limits.maxFramebufferHeight });
                        },
                        [](FloorQuery& query, uint64_t value) {
                            VkPhysicalDeviceLimits& limits = query.properties.core.properties.limits;
                            limits.maxImageDimensionCube = static_cast<uint32_t>(value);
                        } },
            ROJORHI_VULKAN_LIMIT("maxImageArrayLayers (Limits::maxTextureLayers)", 2'048, false, properties.core.properties.limits.maxImageArrayLayers),
            ROJORHI_VULKAN_LIMIT("maxColorAttachments (Limits::maxColorAttachments)", 8, false, properties.core.properties.limits.maxColorAttachments),
            ROJORHI_VULKAN_LIMIT("maxSamplerAnisotropy (Limits::maxSamplerAnisotropy)", 16, false, properties.core.properties.limits.maxSamplerAnisotropy),
            ROJORHI_VULKAN_LIMIT("maxSamplerLodBias (a sampler's mipLodBias)", 15, false, properties.core.properties.limits.maxSamplerLodBias),
            ROJORHI_VULKAN_LIMIT(
                "maxDrawIndirectCount (a GPU count up to UINT32_MAX)",
                std::numeric_limits<uint32_t>::max(),
                false,
                properties.core.properties.limits.maxDrawIndirectCount
            ),
            FloorLimit{ "maxComputeWorkGroupCount (Limits::maxDispatchGroups)",
                        65'535,
                        false,
                        [](const FloorQuery& query) -> uint64_t {
                            const uint32_t* count = query.properties.core.properties.limits.maxComputeWorkGroupCount;
                            return std::min({ count[0], count[1], count[2] });
                        },
                        [](FloorQuery& query, uint64_t value) {
                            for (uint32_t& count : query.properties.core.properties.limits.maxComputeWorkGroupCount)
                            {
                                count = static_cast<uint32_t>(value);
                            }
                        } },
            ROJORHI_VULKAN_LIMIT(
                "maxComputeWorkGroupInvocations (Limits::maxThreadsPerGroup)", 1'024, false, properties.core.properties.limits.maxComputeWorkGroupInvocations
            ),
            ROJORHI_VULKAN_LIMIT(
                "maxComputeWorkGroupSize[0] (Limits::maxGroupSize)", 1'024, false, properties.core.properties.limits.maxComputeWorkGroupSize[0]
            ),
            ROJORHI_VULKAN_LIMIT(
                "maxComputeWorkGroupSize[1] (Limits::maxGroupSize)", 1'024, false, properties.core.properties.limits.maxComputeWorkGroupSize[1]
            ),
            ROJORHI_VULKAN_LIMIT("maxComputeWorkGroupSize[2] (Limits::maxGroupSize)", 64, false, properties.core.properties.limits.maxComputeWorkGroupSize[2]),
            ROJORHI_VULKAN_LIMIT(
                "maxComputeSharedMemorySize (Limits::maxGroupSharedMemory)", 32'768, false, properties.core.properties.limits.maxComputeSharedMemorySize
            ),
            FloorLimit{ "maxMeshWorkGroupCount and maxTaskWorkGroupCount (Limits::maxMeshTaskGroups)",
                        65'535,
                        false,
                        [](const FloorQuery& query) -> uint64_t {
                            const VkPhysicalDeviceMeshShaderPropertiesEXT& mesh = query.properties.meshShader;
                            return std::min(
                                { mesh.maxMeshWorkGroupCount[0],
                                  mesh.maxMeshWorkGroupCount[1],
                                  mesh.maxMeshWorkGroupCount[2],
                                  mesh.maxTaskWorkGroupCount[0],
                                  mesh.maxTaskWorkGroupCount[1],
                                  mesh.maxTaskWorkGroupCount[2] }
                            );
                        },
                        [](FloorQuery& query, uint64_t value) {
                            VkPhysicalDeviceMeshShaderPropertiesEXT& mesh = query.properties.meshShader;
                            for (int i = 0; i < 3; ++i)
                            {
                                mesh.maxMeshWorkGroupCount[i] = static_cast<uint32_t>(value);
                                mesh.maxTaskWorkGroupCount[i] = static_cast<uint32_t>(value);
                            }
                        } },
            FloorLimit{ "maxMeshWorkGroupTotalCount and maxTaskWorkGroupTotalCount (Limits::maxMeshTaskGroupsTotal)",
                        4'194'304,
                        false,
                        [](const FloorQuery& query) -> uint64_t {
                            return std::min(query.properties.meshShader.maxMeshWorkGroupTotalCount, query.properties.meshShader.maxTaskWorkGroupTotalCount);
                        },
                        [](FloorQuery& query, uint64_t value) {
                            query.properties.meshShader.maxMeshWorkGroupTotalCount = static_cast<uint32_t>(value);
                            query.properties.meshShader.maxTaskWorkGroupTotalCount = static_cast<uint32_t>(value);
                        } },
        };
#undef ROJORHI_VULKAN_LIMIT

#define ROJORHI_VULKAN_FEATURE(member, structure, field, need)                                                                                                 \
    FloorFeature                                                                                                                                               \
    {                                                                                                                                                          \
        #structure "::" #field, FeatureNeed::need, [](const FeatureChain& chain) { return chain.member.field; },                                               \
            [](FeatureChain& chain, VkBool32 value) { chain.member.field = value; }                                                                            \
    }
#define ROJORHI_VULKAN_CORE_FEATURE(field, need) ROJORHI_VULKAN_FEATURE(core.features, VkPhysicalDeviceFeatures, field, need)

        // The floor itself, then what the reference's Vulkan column relies on, then
        // unifiedImageLayouts, enabled where present (ADR 0050). A feature that Vulkan 1.4 with the floor's extensions does not
        // already require names what relies on it.
        constexpr FloorFeature kFeatures[] = {
            ROJORHI_VULKAN_FEATURE(descriptorHeap, VkPhysicalDeviceDescriptorHeapFeaturesEXT, descriptorHeap, Enabled),
            ROJORHI_VULKAN_FEATURE(untypedPointers, VkPhysicalDeviceShaderUntypedPointersFeaturesKHR, shaderUntypedPointers, Enabled),
            ROJORHI_VULKAN_FEATURE(addressCommands, VkPhysicalDeviceDeviceAddressCommandsFeaturesKHR, deviceAddressCommands, Enabled),
            ROJORHI_VULKAN_FEATURE(meshShader, VkPhysicalDeviceMeshShaderFeaturesEXT, meshShader, Enabled),
            ROJORHI_VULKAN_FEATURE(meshShader, VkPhysicalDeviceMeshShaderFeaturesEXT, taskShader, Enabled),
            ROJORHI_VULKAN_FEATURE(accelerationStructure, VkPhysicalDeviceAccelerationStructureFeaturesKHR, accelerationStructure, Checked),
            ROJORHI_VULKAN_FEATURE(rayQuery, VkPhysicalDeviceRayQueryFeaturesKHR, rayQuery, Checked),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, bufferDeviceAddress, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(fullDrawIndexUint32, Enabled),
            // Chapter 08's indirect draws of more than one record.
            ROJORHI_VULKAN_CORE_FEATURE(multiDrawIndirect, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(drawIndirectFirstInstance, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(samplerAnisotropy, Enabled),
            // ADR 0050: the BC formats of chapter 15's guaranteed table.
            ROJORHI_VULKAN_CORE_FEATURE(textureCompressionBC, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(shaderStorageImageExtendedFormats, Enabled),
            // ADR 0050: a storage view is read without a declared format.
            ROJORHI_VULKAN_CORE_FEATURE(shaderStorageImageReadWithoutFormat, Enabled),
            // ADR 0050: a storage view is written without a declared format.
            ROJORHI_VULKAN_CORE_FEATURE(shaderStorageImageWriteWithoutFormat, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(imageCubeArray, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(independentBlend, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(fragmentStoresAndAtomics, Enabled),
            // Chapter 05's store and atomicAdd through an Addr, which a vertex entry may call: its writes through the root are legal.
            ROJORHI_VULKAN_CORE_FEATURE(vertexPipelineStoresAndAtomics, Enabled),
            // Chapter 05's Addr, which SPIR-V converts to a 64-bit buffer device address (ADR 0011).
            ROJORHI_VULKAN_CORE_FEATURE(shaderInt64, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(shaderInt16, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(depthClamp, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(depthBiasClamp, Enabled),
            // Chapter 06's FillMode::Wireframe: VK_POLYGON_MODE_LINE needs it (VUID-VkPipelineRasterizationStateCreateInfo-polygonMode-01507).
            ROJORHI_VULKAN_CORE_FEATURE(fillModeNonSolid, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(shaderImageGatherExtended, Enabled),
            // Chapter 05 part 3's DrawIndex, and the base vertex and base instance of chapter 08's draws.
            ROJORHI_VULKAN_FEATURE(v11, VkPhysicalDeviceVulkan11Features, shaderDrawParameters, Enabled),
            ROJORHI_VULKAN_FEATURE(v11, VkPhysicalDeviceVulkan11Features, storageBuffer16BitAccess, Enabled),
            // Chapter 08's counted draws.
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, drawIndirectCount, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, timelineSemaphore, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, scalarBlockLayout, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, vulkanMemoryModel, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, vulkanMemoryModelDeviceScope, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, shaderInt8, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, storageBuffer8BitAccess, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, hostQueryReset, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, shaderSampledImageArrayNonUniformIndexing, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, runtimeDescriptorArray, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, separateDepthStencilLayouts, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, uniformBufferStandardLayout, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, subgroupBroadcastDynamicId, Enabled),
            ROJORHI_VULKAN_FEATURE(v13, VkPhysicalDeviceVulkan13Features, dynamicRendering, Enabled),
            ROJORHI_VULKAN_FEATURE(v13, VkPhysicalDeviceVulkan13Features, synchronization2, Enabled),
            ROJORHI_VULKAN_FEATURE(v13, VkPhysicalDeviceVulkan13Features, maintenance4, Enabled),
            ROJORHI_VULKAN_FEATURE(v13, VkPhysicalDeviceVulkan13Features, shaderDemoteToHelperInvocation, Enabled),
            ROJORHI_VULKAN_FEATURE(v13, VkPhysicalDeviceVulkan13Features, subgroupSizeControl, Enabled),
            ROJORHI_VULKAN_FEATURE(v13, VkPhysicalDeviceVulkan13Features, computeFullSubgroups, Enabled),
            ROJORHI_VULKAN_FEATURE(v13, VkPhysicalDeviceVulkan13Features, pipelineCreationCacheControl, Enabled),
            ROJORHI_VULKAN_FEATURE(v14, VkPhysicalDeviceVulkan14Features, maintenance5, Enabled),
            ROJORHI_VULKAN_FEATURE(v14, VkPhysicalDeviceVulkan14Features, maintenance6, Enabled),
            ROJORHI_VULKAN_FEATURE(v14, VkPhysicalDeviceVulkan14Features, indexTypeUint8, Enabled),
            ROJORHI_VULKAN_FEATURE(unifiedImageLayouts, VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR, unifiedImageLayouts, Optional),
        };
#undef ROJORHI_VULKAN_CORE_FEATURE
#undef ROJORHI_VULKAN_FEATURE

#define ROJORHI_VULKAN_FORMAT(format, native, sampled, filter, storageRead, storageWrite, color, blend, depth)                                                 \
    FormatGuarantee                                                                                                                                            \
    {                                                                                                                                                          \
        Format::format, #format, native, #native, sampled, filter, storageRead, storageWrite, color, blend, depth                                              \
    }

        // Chapter 15's guaranteed table, a "yes" cell as true: sampled, linear filter, storage read, storage write, color
        // attachment, blend and depth attachment.
        constexpr FormatGuarantee kFormats[] = {
            ROJORHI_VULKAN_FORMAT(BGRA8Unorm, VK_FORMAT_B8G8R8A8_UNORM, true, true, false, false, true, true, false),
            ROJORHI_VULKAN_FORMAT(RGBA8Unorm, VK_FORMAT_R8G8B8A8_UNORM, true, true, true, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(RGBA8Unorm_sRGB, VK_FORMAT_R8G8B8A8_SRGB, true, true, false, false, true, true, false),
            ROJORHI_VULKAN_FORMAT(RGBA16Float, VK_FORMAT_R16G16B16A16_SFLOAT, true, true, true, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(RG16Float, VK_FORMAT_R16G16_SFLOAT, true, true, false, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(R8Unorm, VK_FORMAT_R8_UNORM, true, true, true, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(BC1Unorm, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, true, true, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(BC1Unorm_sRGB, VK_FORMAT_BC1_RGBA_SRGB_BLOCK, true, true, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(D32Float, VK_FORMAT_D32_SFLOAT, true, false, false, false, false, false, true),
            ROJORHI_VULKAN_FORMAT(R16Float, VK_FORMAT_R16_SFLOAT, true, true, true, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(R32Float, VK_FORMAT_R32_SFLOAT, true, false, true, true, false, false, false),
            ROJORHI_VULKAN_FORMAT(D32FloatS8, VK_FORMAT_D32_SFLOAT_S8_UINT, true, false, false, false, false, false, true),
            ROJORHI_VULKAN_FORMAT(RGB10A2Unorm, VK_FORMAT_A2B10G10R10_UNORM_PACK32, true, true, false, false, true, true, false),
            ROJORHI_VULKAN_FORMAT(R8Uint, VK_FORMAT_R8_UINT, true, false, true, true, true, false, false),
            ROJORHI_VULKAN_FORMAT(R16Uint, VK_FORMAT_R16_UINT, true, false, true, true, true, false, false),
            ROJORHI_VULKAN_FORMAT(R32Uint, VK_FORMAT_R32_UINT, true, false, true, true, true, false, false),
            ROJORHI_VULKAN_FORMAT(RG16Uint, VK_FORMAT_R16G16_UINT, true, false, false, true, true, false, false),
            ROJORHI_VULKAN_FORMAT(RG32Uint, VK_FORMAT_R32G32_UINT, true, false, false, true, true, false, false),
            ROJORHI_VULKAN_FORMAT(RGBA8Uint, VK_FORMAT_R8G8B8A8_UINT, true, false, true, true, true, false, false),
            ROJORHI_VULKAN_FORMAT(RGBA16Uint, VK_FORMAT_R16G16B16A16_UINT, true, false, true, true, true, false, false),
            ROJORHI_VULKAN_FORMAT(RGBA32Uint, VK_FORMAT_R32G32B32A32_UINT, true, false, true, true, true, false, false),
            ROJORHI_VULKAN_FORMAT(RG8Unorm, VK_FORMAT_R8G8_UNORM, true, true, false, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(R16Unorm, VK_FORMAT_R16_UNORM, true, true, false, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(RG16Unorm, VK_FORMAT_R16G16_UNORM, true, true, false, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(RGBA16Unorm, VK_FORMAT_R16G16B16A16_UNORM, true, true, false, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(RG32Float, VK_FORMAT_R32G32_SFLOAT, true, false, false, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(RGBA32Float, VK_FORMAT_R32G32B32A32_SFLOAT, true, false, true, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(RG11B10Float, VK_FORMAT_B10G11R11_UFLOAT_PACK32, true, true, false, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(RGB9E5Float, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, true, true, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(D16Unorm, VK_FORMAT_D16_UNORM, true, true, false, false, false, false, true),
            ROJORHI_VULKAN_FORMAT(BC3Unorm, VK_FORMAT_BC3_UNORM_BLOCK, true, true, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(BC3Unorm_sRGB, VK_FORMAT_BC3_SRGB_BLOCK, true, true, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(BC4Unorm, VK_FORMAT_BC4_UNORM_BLOCK, true, true, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(BC5Unorm, VK_FORMAT_BC5_UNORM_BLOCK, true, true, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(BC6HUfloat, VK_FORMAT_BC6H_UFLOAT_BLOCK, true, true, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(BC6HFloat, VK_FORMAT_BC6H_SFLOAT_BLOCK, true, true, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(BC7Unorm, VK_FORMAT_BC7_UNORM_BLOCK, true, true, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(BC7Unorm_sRGB, VK_FORMAT_BC7_SRGB_BLOCK, true, true, false, false, false, false, false),
        };
#undef ROJORHI_VULKAN_FORMAT

        static_assert(std::size(kFormats) == core::kFormatCount - 1, "every Format but Undefined has a row");

        // The first guaranteed cell the device's features lack, or nothing.
        std::string_view missingCell(const FormatGuarantee& row, const FormatCapabilities& have)
        {
            const std::pair<bool, bool> cells[] = {
                { row.sampled, have.sampled },
                { row.filterLinear, have.filterLinear },
                { row.storageRead, have.storageRead },
                { row.storageWrite, have.storageWrite },
                { row.colorAttachment, have.colorAttachment },
                { row.blend, have.blend },
                { row.depthAttachment, have.depthAttachment },
            };
            constexpr std::string_view names[] = {
                "sampling", "a linear filter",   "storage reads without a format", "storage writes without a format", "a color attachment",
                "blending", "a depth attachment"
            };
            for (size_t i = 0; i < std::size(cells); ++i)
            {
                if (cells[i].first && !cells[i].second)
                {
                    return names[i];
                }
            }
            return {};
        }
    } // namespace

    ExtensionSet extensionSet(std::span<const VkExtensionProperties> extensions)
    {
        ExtensionSet set;
        for (const VkExtensionProperties& extension : extensions)
        {
            const std::string_view name = extension.extensionName;
            set.descriptorHeap |= name == VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME;
            set.untypedPointers |= name == VK_KHR_SHADER_UNTYPED_POINTERS_EXTENSION_NAME;
            set.addressCommands |= name == VK_KHR_DEVICE_ADDRESS_COMMANDS_EXTENSION_NAME;
            set.meshShader |= name == VK_EXT_MESH_SHADER_EXTENSION_NAME;
            set.accelerationStructure |= name == VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME;
            set.rayQuery |= name == VK_KHR_RAY_QUERY_EXTENSION_NAME;
            set.unifiedImageLayouts |= name == VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME;
            set.memoryBudget |= name == VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
            set.depthRangeUnrestricted |= name == VK_EXT_DEPTH_RANGE_UNRESTRICTED_EXTENSION_NAME;
            set.calibratedTimestamps |= name == VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
            set.calibratedTimestampsExt |= name == VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
            set.presentation.swapchain |= name == VK_KHR_SWAPCHAIN_EXTENSION_NAME;
            set.presentation.presentId2 |= name == VK_KHR_PRESENT_ID_2_EXTENSION_NAME;
            set.presentation.presentWait2 |= name == VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME;
            set.presentation.swapchainMaintenance1 |= name == VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
        }
        return set;
    }

    std::vector<const char*> enabledExtensions(const ExtensionSet& present)
    {
        std::vector<const char*> names = { VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME,
                                           VK_KHR_SHADER_UNTYPED_POINTERS_EXTENSION_NAME,
                                           VK_KHR_DEVICE_ADDRESS_COMMANDS_EXTENSION_NAME,
                                           VK_EXT_MESH_SHADER_EXTENSION_NAME };
        // The floor requires one of the two spellings (ADR 0058), so one of them is always enabled: KHR where present.
        names.push_back(present.calibratedTimestamps ? VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME : VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
        if (present.unifiedImageLayouts)
        {
            names.push_back(VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);
        }
        if (present.memoryBudget)
        {
            names.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        }
        if (present.depthRangeUnrestricted)
        {
            names.push_back(VK_EXT_DEPTH_RANGE_UNRESTRICTED_EXTENSION_NAME);
        }
        return names;
    }

    void FeatureChain::link(const ExtensionSet& extensions)
    {
        void** tail = &core.pNext;
        append(tail, v11, true);
        append(tail, v12, true);
        append(tail, v13, true);
        append(tail, v14, true);
        append(tail, descriptorHeap, extensions.descriptorHeap);
        append(tail, untypedPointers, extensions.untypedPointers);
        append(tail, addressCommands, extensions.addressCommands);
        append(tail, meshShader, extensions.meshShader);
        append(tail, accelerationStructure, extensions.accelerationStructure);
        append(tail, rayQuery, extensions.rayQuery);
        append(tail, unifiedImageLayouts, extensions.unifiedImageLayouts);
        *tail = nullptr;
    }

    void FeatureChain::unlink()
    {
        for (void** next : { &core.pNext,
                             &v11.pNext,
                             &v12.pNext,
                             &v13.pNext,
                             &v14.pNext,
                             &descriptorHeap.pNext,
                             &untypedPointers.pNext,
                             &addressCommands.pNext,
                             &meshShader.pNext,
                             &accelerationStructure.pNext,
                             &rayQuery.pNext,
                             &unifiedImageLayouts.pNext })
        {
            *next = nullptr;
        }
    }

    void PropertyChain::link(const ExtensionSet& extensions)
    {
        void** tail = &core.pNext;
        append(tail, v11, true);
        append(tail, v12, true);
        append(tail, v13, true);
        append(tail, v14, true);
        append(tail, descriptorHeap, extensions.descriptorHeap);
        append(tail, meshShader, extensions.meshShader);
        *tail = nullptr;
    }

    void PropertyChain::unlink()
    {
        for (void** next : { &core.pNext, &v11.pNext, &v12.pNext, &v13.pNext, &v14.pNext, &descriptorHeap.pNext, &meshShader.pNext })
        {
            *next = nullptr;
        }
    }

    std::span<const FloorFeature> floorFeatures()
    {
        return kFeatures;
    }

    std::span<const FloorLimit> floorLimits()
    {
        return kLimits;
    }

    std::span<const FormatGuarantee> formatGuarantees()
    {
        return kFormats;
    }

    VkFormat nativeFormat(Format format)
    {
        const size_t index = static_cast<size_t>(format);
        return index == 0 || index > std::size(kFormats) ? VK_FORMAT_UNDEFINED : kFormats[index - 1].native;
    }

    FormatCapabilities nativeFormatCapabilities(VkFormatFeatureFlags2 features)
    {
        const auto has = [features](VkFormatFeatureFlags2 bits) { return (features & bits) == bits; };
        FormatCapabilities capabilities;
        capabilities.sampled = has(VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT);
        capabilities.filterLinear = has(VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
        capabilities.storageRead = has(VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT);
        capabilities.storageWrite = has(VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT);
        capabilities.colorAttachment = has(VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT);
        capabilities.blend = has(VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BLEND_BIT);
        capabilities.depthAttachment = has(VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT);
        // Vulkan resolves every attachment format, an integer or depth one by its first sample; the core's ceiling
        // keeps only what the reference allows.
        capabilities.resolve = capabilities.colorAttachment || capabilities.depthAttachment;
        return capabilities;
    }

    HeapSlots heapSlots(const VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap)
    {
        const uint64_t viewStride = roundUp(heap.imageDescriptorSize, heap.imageDescriptorAlignment);
        const uint64_t samplerStride = roundUp(heap.samplerDescriptorSize, heap.samplerDescriptorAlignment);
        // The reserved range follows the slots at an offset the descriptor alignments allow, so a slot that would push it
        // past the heap's largest size is not one.
        const auto fit = [](uint64_t maxSize, uint64_t reserved, uint64_t stride, uint64_t offsetAlignment) -> uint64_t {
            if (stride == 0 || maxSize <= reserved)
            {
                return 0;
            }
            uint64_t count = (maxSize - reserved) / stride;
            while (reserved != 0 && count > 0 && roundUp(count * stride, offsetAlignment) + reserved > maxSize)
            {
                --count;
            }
            return count;
        };
        HeapSlots slots;
        slots.views = clampToUint32(fit(
            heap.maxResourceHeapSize, heap.minResourceHeapReservedRange, viewStride, std::max(heap.imageDescriptorAlignment, heap.bufferDescriptorAlignment)
        ));
        slots.samplers = clampToUint32(fit(heap.maxSamplerHeapSize, heap.minSamplerHeapReservedRange, samplerStride, heap.samplerDescriptorAlignment));
        return slots;
    }

    Result<void> checkFloor(std::string_view deviceName, const FloorQuery& query)
    {
        const VkPhysicalDeviceProperties& properties = query.properties.core.properties;
        if (properties.apiVersion < VK_API_VERSION_1_4)
        {
            return belowFloor(
                deviceName,
                std::format(
                    "Vulkan 1.4 (the device reports {}.{}.{})",
                    VK_API_VERSION_MAJOR(properties.apiVersion),
                    VK_API_VERSION_MINOR(properties.apiVersion),
                    VK_API_VERSION_PATCH(properties.apiVersion)
                )
            );
        }

        const std::pair<bool, std::string_view> extensions[] = {
            { query.extensions.descriptorHeap, VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME },
            { query.extensions.untypedPointers, VK_KHR_SHADER_UNTYPED_POINTERS_EXTENSION_NAME },
            { query.extensions.addressCommands, VK_KHR_DEVICE_ADDRESS_COMMANDS_EXTENSION_NAME },
            { query.extensions.meshShader, VK_EXT_MESH_SHADER_EXTENSION_NAME },
            { query.extensions.accelerationStructure, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME },
            { query.extensions.rayQuery, VK_KHR_RAY_QUERY_EXTENSION_NAME },
            // Either spelling meets it (ADR 0058); the refusal names the KHR one, which a driver of the floor's date has.
            { query.extensions.calibratedTimestamps || query.extensions.calibratedTimestampsExt, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME },
        };
        for (const auto& [present, name] : extensions)
        {
            if (!present)
            {
                return belowFloor(deviceName, std::format("the device extension {}", name));
            }
        }

        for (const FloorFeature& feature : kFeatures)
        {
            if (feature.need != FeatureNeed::Optional && feature.get(query.features) == VK_FALSE)
            {
                return belowFloor(deviceName, std::format("the feature {}", feature.name));
            }
        }

        for (const FloorLimit& limit : kLimits)
        {
            const uint64_t value = limit.get(query);
            if (limit.atMost ? value > limit.bound : value < limit.bound)
            {
                return belowFloor(
                    deviceName, std::format("{} is {}, {} {}", limit.name, value, limit.atMost ? "above its ceiling of" : "below its floor of", limit.bound)
                );
            }
        }

        for (const FormatGuarantee& row : kFormats)
        {
            const FormatCapabilities have = nativeFormatCapabilities(query.formatFeatures[static_cast<size_t>(row.format)]);
            if (const std::string_view cell = missingCell(row, have); !cell.empty())
            {
                return belowFloor(deviceName, std::format("{} ({}) lacks {}, a guaranteed cell of chapter 15", row.name, row.nativeName, cell));
            }
        }
        return {};
    }

    Result<size_t> chooseDevice(std::span<const DeviceCandidate> candidates)
    {
        if (candidates.empty())
        {
            return std::unexpected(Error{ ErrorCategory::Unsupported, "the Vulkan loader reports no physical device" });
        }
        const auto meets = [](const DeviceCandidate& candidate) { return candidate.floor.has_value(); };
        const auto discrete = std::ranges::find_if(candidates, [&](const DeviceCandidate& candidate) {
            return meets(candidate) && candidate.type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
        });
        if (discrete != candidates.end())
        {
            return static_cast<size_t>(discrete - candidates.begin());
        }
        const auto any = std::ranges::find_if(candidates, meets);
        if (any != candidates.end())
        {
            return static_cast<size_t>(any - candidates.begin());
        }
        return std::unexpected(candidates.front().floor.error());
    }

    uint32_t QueueChoice::count(uint32_t family) const
    {
        uint32_t queues = upload.family == family ? upload.index + 1 : 0;
        if (spare && spare->family == family)
        {
            queues = std::max(queues, spare->index + 1);
        }
        for (const QueueSlot& slot : slots)
        {
            if (slot.family == family)
            {
                queues = std::max(queues, slot.index + 1);
            }
        }
        return queues;
    }

    Result<QueueChoice> chooseQueues(std::span<const VkQueueFamilyProperties> families, bool shared, bool presentationEnabled, uint32_t graphicsQueueLimit)
    {
        constexpr VkQueueFlags graphicsCompute = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        const auto first = [&](auto&& accepts) -> uint32_t {
            for (uint32_t i = 0; i < families.size(); ++i)
            {
                if (families[i].queueCount > 0 && accepts(families[i].queueFlags))
                {
                    return i;
                }
            }
            return UINT32_MAX;
        };
        const uint32_t graphics = first([](VkQueueFlags flags) { return (flags & graphicsCompute) == graphicsCompute; });
        if (graphics == UINT32_MAX)
        {
            return std::unexpected(Error{ ErrorCategory::Unsupported, "the Vulkan floor is not met: no queue family has graphics and compute" });
        }
        // Every queue is in the graphics family: a copy with a depth or stencil aspect needs `VK_QUEUE_GRAPHICS_BIT`
        // in the recording family (VUID-vkCmdCopyMemoryToImageKHR-commandBuffer-13106), and chapter 07 allows it on every queue type.
        QueueChoice choice;
        const uint32_t available = std::min(shared ? 1u : families[graphics].queueCount, graphicsQueueLimit);
        if (available == 0)
        {
            return std::unexpected(Error{ ErrorCategory::Unsupported, "the Vulkan graphics queue family has no available queues" });
        }
        const VkQueueFlags familyFlags = families[graphics].queueFlags;
        uint32_t used = 0;
        uint32_t fallback = 0;
        const auto next = [&] { return QueueSlot{ graphics, used < available ? used++ : fallback, familyFlags }; };
        choice.slots[static_cast<size_t>(QueueType::Graphics)] = next();
        if (presentationEnabled && available >= 2)
        {
            choice.spare = next();
            fallback = choice.spare->index;
        }
        choice.slots[static_cast<size_t>(QueueType::Compute)] = next();
        choice.slots[static_cast<size_t>(QueueType::Copy)] = next();
        choice.upload = next();
        return choice;
    }
} // namespace rojoRHI::vulkan
