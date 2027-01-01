//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanFloor.cpp
/// @brief Implements the Vulkan hardware floor over what a physical device reports, and the choices of device and queues; `VulkanCommon.h` declares them.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanCommon.h"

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

        // The most slots of the descriptor heaps, and of the set of a `sets` build. A driver may allow heaps of gigabytes
        // and refuse to allocate one, or report UINT32_MAX for a set's limit. The set's samplers are sized first, and are
        // few enough to leave the views nearly all of a pool's total.
        constexpr uint32_t kMaxViewSlots = 1'048'576;
        constexpr uint32_t kMaxSamplerSlots = 4'096;
#if defined(ROJORHI_VULKAN_SETS)
        constexpr uint32_t kAndroidMinViewSlots = 65'536;
#else
        constexpr uint32_t kDesktopMinViewSlots = 996'926;
#endif

        uint32_t atMost(uint64_t value, uint32_t cap)
        {
            return static_cast<uint32_t>(std::min<uint64_t>(value, cap));
        }

        // A `sets` build's floor is Android's: what Vulkan 1.3 requires, where that is below the desktop
        // floor's. The features marked ROJORHI_VULKAN_BEYOND_ANDROID are reported there instead of required, and the
        // format cells marked ROJORHI_VULKAN_DESKTOP_CELL are not guaranteed there.
#if defined(ROJORHI_VULKAN_SETS)
#define ROJORHI_VULKAN_BOUND(desktop, android) android
#define ROJORHI_VULKAN_DESKTOP_CELL false
#else
#define ROJORHI_VULKAN_BOUND(desktop, android) desktop
#define ROJORHI_VULKAN_DESKTOP_CELL true
#endif

        // A row reads one native field, as its own type, unless it is written out.
#define ROJORHI_VULKAN_LIMIT(name, bound, atMost, field)                                                                                                       \
    FloorLimit                                                                                                                                                 \
    {                                                                                                                                                          \
        name, bound, atMost, [](const FloorQuery& query) { return static_cast<uint64_t>(query.field); },                                                       \
            [](FloorQuery& query, uint64_t value) { query.field = static_cast<std::remove_cvref_t<decltype(query.field)>>(value); }                            \
    }

#if defined(ROJORHI_VULKAN_SETS)
        // The two rows whose count is the least of several limits.
        constexpr std::string_view kViewSlotsRow = "the global set's view slots (Limits::maxViews)";
        constexpr std::string_view kSamplerSlotsRow = "the global set's sampler slots (Limits::maxSamplers)";
#endif

        const FloorLimit kLimits[] = {
#if defined(ROJORHI_VULKAN_SETS)
            // Each setter moves the one limit its test lowers; the others bound the count too (`setSlots`).
            FloorLimit{
                kViewSlotsRow,
                kAndroidMinViewSlots,
                false,
                [](const FloorQuery& query) -> uint64_t { return setSlots(query.properties).views; },
                [](FloorQuery& query, uint64_t value) { query.properties.v12.maxDescriptorSetUpdateAfterBindSampledImages = static_cast<uint32_t>(value); } },
            FloorLimit{
                kSamplerSlotsRow,
                996,
                false,
                [](const FloorQuery& query) -> uint64_t { return setSlots(query.properties).samplers; },
                [](FloorQuery& query, uint64_t value) { query.properties.v12.maxDescriptorSetUpdateAfterBindSamplers = static_cast<uint32_t>(value); } },
#else
            FloorLimit{ "the resource heap's view slots (Limits::maxViews)",
                        kDesktopMinViewSlots,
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
#endif
            ROJORHI_VULKAN_LIMIT(
                "minUniformBufferOffsetAlignment (Limits::rootAlignment)", 256, true, properties.core.properties.limits.minUniformBufferOffsetAlignment
            ),
            ROJORHI_VULKAN_LIMIT("maxBufferSize (Limits::maxAddrOffset)", uint64_t{ 1 } << 29, false, properties.v13.maxBufferSize),
#if defined(ROJORHI_VULKAN_SETS)
            // A buffer lies within one memory object, so this bounds `Limits::maxBufferSize` too.
            ROJORHI_VULKAN_LIMIT("maxMemoryAllocationSize (Limits::maxAddrOffset)", uint64_t{ 1 } << 29, false, properties.v11.maxMemoryAllocationSize),
#endif
            // The texture setters change only their own image limits because lowering a shared framebuffer limit can fail an earlier row.
            FloorLimit{ "maxImageDimension1D and maxFramebufferWidth (Limits::maxTextureDimension1D)",
                        ROJORHI_VULKAN_BOUND(16'384, 4'096),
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
                        ROJORHI_VULKAN_BOUND(16'384, 4'096),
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
                        ROJORHI_VULKAN_BOUND(2'048, 256),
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
                        ROJORHI_VULKAN_BOUND(16'384, 4'096),
                        false,
                        [](const FloorQuery& query) -> uint64_t {
                            const VkPhysicalDeviceLimits& limits = query.properties.core.properties.limits;
                            return std::min({ limits.maxImageDimensionCube, limits.maxFramebufferWidth, limits.maxFramebufferHeight });
                        },
                        [](FloorQuery& query, uint64_t value) {
                            VkPhysicalDeviceLimits& limits = query.properties.core.properties.limits;
                            limits.maxImageDimensionCube = static_cast<uint32_t>(value);
                        } },
            ROJORHI_VULKAN_LIMIT(
                "maxImageArrayLayers (Limits::maxTextureLayers)", ROJORHI_VULKAN_BOUND(2'048, 256), false, properties.core.properties.limits.maxImageArrayLayers
            ),
            ROJORHI_VULKAN_LIMIT(
                "maxColorAttachments (Limits::maxColorAttachments)", ROJORHI_VULKAN_BOUND(8, 4), false, properties.core.properties.limits.maxColorAttachments
            ),
            ROJORHI_VULKAN_LIMIT("maxSamplerAnisotropy (Limits::maxSamplerAnisotropy)", 16, false, properties.core.properties.limits.maxSamplerAnisotropy),
// A `sets` build checks neither: no sampler of the backend sets a `mipLodBias`, and a native draw count below
// UINT32_MAX only lowers `Limits::maxDrawIndirectCount`.
#if !defined(ROJORHI_VULKAN_SETS)
            ROJORHI_VULKAN_LIMIT("maxSamplerLodBias (a sampler's mipLodBias)", 15, false, properties.core.properties.limits.maxSamplerLodBias),
            ROJORHI_VULKAN_LIMIT(
                "maxDrawIndirectCount (a GPU count up to UINT32_MAX)",
                std::numeric_limits<uint32_t>::max(),
                false,
                properties.core.properties.limits.maxDrawIndirectCount
            ),
#endif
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
                "maxComputeWorkGroupInvocations (Limits::maxThreadsPerGroup)",
                ROJORHI_VULKAN_BOUND(1'024, 128),
                false,
                properties.core.properties.limits.maxComputeWorkGroupInvocations
            ),
            ROJORHI_VULKAN_LIMIT(
                "maxComputeWorkGroupSize[0] (Limits::maxGroupSize)",
                ROJORHI_VULKAN_BOUND(1'024, 128),
                false,
                properties.core.properties.limits.maxComputeWorkGroupSize[0]
            ),
            ROJORHI_VULKAN_LIMIT(
                "maxComputeWorkGroupSize[1] (Limits::maxGroupSize)",
                ROJORHI_VULKAN_BOUND(1'024, 128),
                false,
                properties.core.properties.limits.maxComputeWorkGroupSize[1]
            ),
            ROJORHI_VULKAN_LIMIT("maxComputeWorkGroupSize[2] (Limits::maxGroupSize)", 64, false, properties.core.properties.limits.maxComputeWorkGroupSize[2]),
            ROJORHI_VULKAN_LIMIT(
                "maxComputeSharedMemorySize (Limits::maxGroupSharedMemory)",
                ROJORHI_VULKAN_BOUND(32'768, 16'384),
                false,
                properties.core.properties.limits.maxComputeSharedMemorySize
            ),
#if !defined(ROJORHI_VULKAN_SETS)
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
#endif
        };
#undef ROJORHI_VULKAN_LIMIT

#define ROJORHI_VULKAN_FEATURE(member, structure, field, need)                                                                                                 \
    FloorFeature                                                                                                                                               \
    {                                                                                                                                                          \
        #structure "::" #field, FeatureNeed::need, [](const FeatureChain& chain) { return chain.member.field; },                                               \
            [](FeatureChain& chain, VkBool32 value) { chain.member.field = value; }                                                                            \
    }
#define ROJORHI_VULKAN_CORE_FEATURE(field, need) ROJORHI_VULKAN_FEATURE(core.features, VkPhysicalDeviceFeatures, field, need)
// What the Android floor leaves optional: the desktop floor requires it, and a `sets` build enables it where present.
#if defined(ROJORHI_VULKAN_SETS)
#define ROJORHI_VULKAN_BEYOND_ANDROID Optional
#else
#define ROJORHI_VULKAN_BEYOND_ANDROID Enabled
#endif

        // The floor itself, then what the reference's Vulkan column relies on, then
        // unifiedImageLayouts, enabled where present. A `sets` build has neither the heap form's extensions nor mesh shading,
        // ray queries or a Vulkan 1.4 structure, adds what its one descriptor set uses and takes where present what the Android
        // floor leaves optional. A feature that Vulkan 1.4 with the floor's extensions does not already require names what
        // relies on it.
        constexpr FloorFeature kFeatures[] = {
#if !defined(ROJORHI_VULKAN_SETS)
            ROJORHI_VULKAN_FEATURE(descriptorHeap, VkPhysicalDeviceDescriptorHeapFeaturesEXT, descriptorHeap, Enabled),
            ROJORHI_VULKAN_FEATURE(untypedPointers, VkPhysicalDeviceShaderUntypedPointersFeaturesKHR, shaderUntypedPointers, Enabled),
            ROJORHI_VULKAN_FEATURE(addressCommands, VkPhysicalDeviceDeviceAddressCommandsFeaturesKHR, deviceAddressCommands, Enabled),
            ROJORHI_VULKAN_FEATURE(meshShader, VkPhysicalDeviceMeshShaderFeaturesEXT, meshShader, Enabled),
            ROJORHI_VULKAN_FEATURE(meshShader, VkPhysicalDeviceMeshShaderFeaturesEXT, taskShader, Enabled),
            ROJORHI_VULKAN_FEATURE(accelerationStructure, VkPhysicalDeviceAccelerationStructureFeaturesKHR, accelerationStructure, Checked),
            ROJORHI_VULKAN_FEATURE(rayQuery, VkPhysicalDeviceRayQueryFeaturesKHR, rayQuery, Checked),
#endif
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, bufferDeviceAddress, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(fullDrawIndexUint32, Enabled),
            // Chapter 08's indirect draws of more than one record.
            ROJORHI_VULKAN_CORE_FEATURE(multiDrawIndirect, ROJORHI_VULKAN_BEYOND_ANDROID),
            ROJORHI_VULKAN_CORE_FEATURE(drawIndirectFirstInstance, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(samplerAnisotropy, Enabled),
            // The BC formats of chapter 15's guaranteed table.
            ROJORHI_VULKAN_CORE_FEATURE(textureCompressionBC, ROJORHI_VULKAN_BEYOND_ANDROID),
            // ASTC LDR and ETC2 (covering EAC) formats of chapter 15, reported per device.
            ROJORHI_VULKAN_CORE_FEATURE(textureCompressionASTC_LDR, Optional),
            ROJORHI_VULKAN_CORE_FEATURE(textureCompressionETC2, Optional),
            ROJORHI_VULKAN_CORE_FEATURE(shaderStorageImageExtendedFormats, Enabled),
            // A storage view is read without a declared format.
            ROJORHI_VULKAN_CORE_FEATURE(shaderStorageImageReadWithoutFormat, Enabled),
            // A storage view is written without a declared format.
            ROJORHI_VULKAN_CORE_FEATURE(shaderStorageImageWriteWithoutFormat, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(imageCubeArray, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(independentBlend, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(fragmentStoresAndAtomics, Enabled),
            // Chapter 05's store and atomicAdd through an Addr, which a vertex entry may call: its writes through the root are legal.
            ROJORHI_VULKAN_CORE_FEATURE(vertexPipelineStoresAndAtomics, ROJORHI_VULKAN_BEYOND_ANDROID),
            // Chapter 05's Addr, which SPIR-V converts to a 64-bit buffer device address.
            ROJORHI_VULKAN_CORE_FEATURE(shaderInt64, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(shaderInt16, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(depthClamp, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(depthBiasClamp, Enabled),
            // Chapter 06's FillMode::Wireframe: VK_POLYGON_MODE_LINE needs it (VUID-VkPipelineRasterizationStateCreateInfo-polygonMode-01507).
            ROJORHI_VULKAN_CORE_FEATURE(fillModeNonSolid, ROJORHI_VULKAN_BEYOND_ANDROID),
            ROJORHI_VULKAN_CORE_FEATURE(shaderImageGatherExtended, Enabled),
            // Chapter 05 part 3's DrawIndex, and the base vertex and base instance of chapter 08's draws.
            ROJORHI_VULKAN_FEATURE(v11, VkPhysicalDeviceVulkan11Features, shaderDrawParameters, Enabled),
            ROJORHI_VULKAN_FEATURE(v11, VkPhysicalDeviceVulkan11Features, storageBuffer16BitAccess, Enabled),
            // Chapter 08's counted draws.
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, drawIndirectCount, ROJORHI_VULKAN_BEYOND_ANDROID),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, timelineSemaphore, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, scalarBlockLayout, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, vulkanMemoryModel, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, vulkanMemoryModelDeviceScope, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, shaderInt8, Enabled),
            // Chapter 05's half: `Capabilities::float16` on every floor, so never required.
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, shaderFloat16, Optional),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, storageBuffer8BitAccess, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, hostQueryReset, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, shaderSampledImageArrayNonUniformIndexing, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, runtimeDescriptorArray, Enabled),
#if defined(ROJORHI_VULKAN_SETS)
            // The set's slots are written while bound and while other slots are in use, and most are never written.
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, descriptorBindingSampledImageUpdateAfterBind, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, descriptorBindingStorageImageUpdateAfterBind, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, descriptorBindingUpdateUnusedWhilePending, Enabled),
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, descriptorBindingPartiallyBound, Enabled),
            // A shader indexes the arrays with a `ViewIndex` that may differ between its invocations.
            ROJORHI_VULKAN_FEATURE(v12, VkPhysicalDeviceVulkan12Features, shaderStorageImageArrayNonUniformIndexing, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(shaderSampledImageArrayDynamicIndexing, Enabled),
            ROJORHI_VULKAN_CORE_FEATURE(shaderStorageImageArrayDynamicIndexing, Enabled),
#endif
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
#if defined(ROJORHI_VULKAN_SETS)
            ROJORHI_VULKAN_FEATURE(dynamicRenderingLocalRead, VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR, dynamicRenderingLocalRead, Optional),
#else
            ROJORHI_VULKAN_FEATURE(v14, VkPhysicalDeviceVulkan14Features, maintenance5, Enabled),
            ROJORHI_VULKAN_FEATURE(v14, VkPhysicalDeviceVulkan14Features, maintenance6, Enabled),
            ROJORHI_VULKAN_FEATURE(v14, VkPhysicalDeviceVulkan14Features, indexTypeUint8, Enabled),
            ROJORHI_VULKAN_FEATURE(v14, VkPhysicalDeviceVulkan14Features, dynamicRenderingLocalRead, Optional),
#endif
            ROJORHI_VULKAN_FEATURE(unifiedImageLayouts, VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR, unifiedImageLayouts, Optional),
            // Chapter 07's sRGB resolve, `Capabilities::linearSrgbResolve`.
            ROJORHI_VULKAN_FEATURE(maintenance10, VkPhysicalDeviceMaintenance10FeaturesKHR, maintenance10, Optional),
        };
#undef ROJORHI_VULKAN_BEYOND_ANDROID
#undef ROJORHI_VULKAN_CORE_FEATURE
#undef ROJORHI_VULKAN_FEATURE
#undef ROJORHI_VULKAN_BOUND

#define ROJORHI_VULKAN_FORMAT(format, native, sampled, filter, storageRead, storageWrite, color, blend, depth)                                                 \
    FormatGuarantee                                                                                                                                            \
    {                                                                                                                                                          \
        Format::format, #format, native, #native, sampled, filter, storageRead, storageWrite, color, blend, depth                                              \
    }

        // Chapter 15's guaranteed table, a "yes" cell as true: sampled, linear filter, storage read, storage write, color
        // attachment, blend and depth attachment. On the Android floor D32Float's depth attachment and D32FloatS8's
        // sampling and depth attachment stay by design: Vulkan 1.3 does not require those of either format by name.
        constexpr FormatGuarantee kFormats[] = {
            ROJORHI_VULKAN_FORMAT(BGRA8Unorm, VK_FORMAT_B8G8R8A8_UNORM, true, true, false, false, true, true, false),
            ROJORHI_VULKAN_FORMAT(RGBA8Unorm, VK_FORMAT_R8G8B8A8_UNORM, true, true, true, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(RGBA8Unorm_sRGB, VK_FORMAT_R8G8B8A8_SRGB, true, true, false, false, true, true, false),
            ROJORHI_VULKAN_FORMAT(RGBA16Float, VK_FORMAT_R16G16B16A16_SFLOAT, true, true, true, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(RG16Float, VK_FORMAT_R16G16_SFLOAT, true, true, false, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(R8Unorm, VK_FORMAT_R8_UNORM, true, true, true, true, true, true, false),
            ROJORHI_VULKAN_FORMAT(
                BC1Unorm, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, ROJORHI_VULKAN_DESKTOP_CELL, ROJORHI_VULKAN_DESKTOP_CELL, false, false, false, false, false
            ),
            ROJORHI_VULKAN_FORMAT(
                BC1Unorm_sRGB, VK_FORMAT_BC1_RGBA_SRGB_BLOCK, ROJORHI_VULKAN_DESKTOP_CELL, ROJORHI_VULKAN_DESKTOP_CELL, false, false, false, false, false
            ),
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
            ROJORHI_VULKAN_FORMAT(
                R16Unorm,
                VK_FORMAT_R16_UNORM,
                ROJORHI_VULKAN_DESKTOP_CELL,
                ROJORHI_VULKAN_DESKTOP_CELL,
                false,
                ROJORHI_VULKAN_DESKTOP_CELL,
                ROJORHI_VULKAN_DESKTOP_CELL,
                ROJORHI_VULKAN_DESKTOP_CELL,
                false
            ),
            ROJORHI_VULKAN_FORMAT(
                RG16Unorm,
                VK_FORMAT_R16G16_UNORM,
                ROJORHI_VULKAN_DESKTOP_CELL,
                ROJORHI_VULKAN_DESKTOP_CELL,
                false,
                ROJORHI_VULKAN_DESKTOP_CELL,
                ROJORHI_VULKAN_DESKTOP_CELL,
                ROJORHI_VULKAN_DESKTOP_CELL,
                false
            ),
            ROJORHI_VULKAN_FORMAT(
                RGBA16Unorm,
                VK_FORMAT_R16G16B16A16_UNORM,
                ROJORHI_VULKAN_DESKTOP_CELL,
                ROJORHI_VULKAN_DESKTOP_CELL,
                false,
                ROJORHI_VULKAN_DESKTOP_CELL,
                ROJORHI_VULKAN_DESKTOP_CELL,
                ROJORHI_VULKAN_DESKTOP_CELL,
                false
            ),
            ROJORHI_VULKAN_FORMAT(RG32Float, VK_FORMAT_R32G32_SFLOAT, true, false, false, true, true, ROJORHI_VULKAN_DESKTOP_CELL, false),
            ROJORHI_VULKAN_FORMAT(RGBA32Float, VK_FORMAT_R32G32B32A32_SFLOAT, true, false, true, true, true, ROJORHI_VULKAN_DESKTOP_CELL, false),
            ROJORHI_VULKAN_FORMAT(
                RG11B10Float, VK_FORMAT_B10G11R11_UFLOAT_PACK32, true, true, false, true, ROJORHI_VULKAN_DESKTOP_CELL, ROJORHI_VULKAN_DESKTOP_CELL, false
            ),
            ROJORHI_VULKAN_FORMAT(RGB9E5Float, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, true, true, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(D16Unorm, VK_FORMAT_D16_UNORM, true, ROJORHI_VULKAN_DESKTOP_CELL, false, false, false, false, true),
            ROJORHI_VULKAN_FORMAT(
                BC3Unorm, VK_FORMAT_BC3_UNORM_BLOCK, ROJORHI_VULKAN_DESKTOP_CELL, ROJORHI_VULKAN_DESKTOP_CELL, false, false, false, false, false
            ),
            ROJORHI_VULKAN_FORMAT(
                BC3Unorm_sRGB, VK_FORMAT_BC3_SRGB_BLOCK, ROJORHI_VULKAN_DESKTOP_CELL, ROJORHI_VULKAN_DESKTOP_CELL, false, false, false, false, false
            ),
            ROJORHI_VULKAN_FORMAT(
                BC4Unorm, VK_FORMAT_BC4_UNORM_BLOCK, ROJORHI_VULKAN_DESKTOP_CELL, ROJORHI_VULKAN_DESKTOP_CELL, false, false, false, false, false
            ),
            ROJORHI_VULKAN_FORMAT(
                BC5Unorm, VK_FORMAT_BC5_UNORM_BLOCK, ROJORHI_VULKAN_DESKTOP_CELL, ROJORHI_VULKAN_DESKTOP_CELL, false, false, false, false, false
            ),
            ROJORHI_VULKAN_FORMAT(
                BC6HUfloat, VK_FORMAT_BC6H_UFLOAT_BLOCK, ROJORHI_VULKAN_DESKTOP_CELL, ROJORHI_VULKAN_DESKTOP_CELL, false, false, false, false, false
            ),
            ROJORHI_VULKAN_FORMAT(
                BC6HFloat, VK_FORMAT_BC6H_SFLOAT_BLOCK, ROJORHI_VULKAN_DESKTOP_CELL, ROJORHI_VULKAN_DESKTOP_CELL, false, false, false, false, false
            ),
            ROJORHI_VULKAN_FORMAT(
                BC7Unorm, VK_FORMAT_BC7_UNORM_BLOCK, ROJORHI_VULKAN_DESKTOP_CELL, ROJORHI_VULKAN_DESKTOP_CELL, false, false, false, false, false
            ),
            ROJORHI_VULKAN_FORMAT(
                BC7Unorm_sRGB, VK_FORMAT_BC7_SRGB_BLOCK, ROJORHI_VULKAN_DESKTOP_CELL, ROJORHI_VULKAN_DESKTOP_CELL, false, false, false, false, false
            ),
            ROJORHI_VULKAN_FORMAT(ASTC4x4Unorm, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, false, false, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(ASTC4x4Unorm_sRGB, VK_FORMAT_ASTC_4x4_SRGB_BLOCK, false, false, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(ASTC5x5Unorm, VK_FORMAT_ASTC_5x5_UNORM_BLOCK, false, false, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(ASTC5x5Unorm_sRGB, VK_FORMAT_ASTC_5x5_SRGB_BLOCK, false, false, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(ASTC6x6Unorm, VK_FORMAT_ASTC_6x6_UNORM_BLOCK, false, false, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(ASTC6x6Unorm_sRGB, VK_FORMAT_ASTC_6x6_SRGB_BLOCK, false, false, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(ASTC8x8Unorm, VK_FORMAT_ASTC_8x8_UNORM_BLOCK, false, false, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(ASTC8x8Unorm_sRGB, VK_FORMAT_ASTC_8x8_SRGB_BLOCK, false, false, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(ETC2RGB8Unorm, VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK, false, false, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(ETC2RGB8Unorm_sRGB, VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK, false, false, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(ETC2RGBA8Unorm, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, false, false, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(ETC2RGBA8Unorm_sRGB, VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK, false, false, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(EACR11Unorm, VK_FORMAT_EAC_R11_UNORM_BLOCK, false, false, false, false, false, false, false),
            ROJORHI_VULKAN_FORMAT(EACRG11Unorm, VK_FORMAT_EAC_R11G11_UNORM_BLOCK, false, false, false, false, false, false, false),
        };
#undef ROJORHI_VULKAN_FORMAT
#undef ROJORHI_VULKAN_DESKTOP_CELL

        static_assert(std::size(kFormats) == core::kFormatCount - 1, "every Format but Undefined has a row");

#if defined(ROJORHI_VULKAN_SETS)
        // Vulkan 1.3 does not require the BC formats, so their cells are guaranteed on the desktop floors alone.
        bool isBc(const FormatGuarantee& row)
        {
            return row.name.starts_with("BC");
        }

        // Lowers each limit of the floor's table to its bound: what a program may rely on at the least. A count or a size
        // is only lowered. An alignment, whose bound is a ceiling, is only raised: a program that keeps the coarser one is
        // right on the real device too. A row's setter moves one field, enough for the row to read the bound.
        void lowerLimitsToAndroidFloor(FloorQuery& query)
        {
            for (const FloorLimit& limit : kLimits)
            {
                const uint64_t have = limit.get(query);
                // A limit already short of its bound is left alone, so that `checkFloor` names the field that is short.
                if (limit.atMost ? have < limit.bound : have > limit.bound)
                {
                    limit.set(query, limit.bound);
                }
            }
        }
#endif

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
            set.dynamicRenderingLocalRead |= name == VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME;
            set.memoryBudget |= name == VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
            set.depthRangeUnrestricted |= name == VK_EXT_DEPTH_RANGE_UNRESTRICTED_EXTENSION_NAME;
            set.calibratedTimestamps |= name == VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
            set.calibratedTimestampsExt |= name == VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
            set.maintenance10 |= name == VK_KHR_MAINTENANCE_10_EXTENSION_NAME;
            set.presentation.swapchain |= name == VK_KHR_SWAPCHAIN_EXTENSION_NAME;
            set.presentation.presentId2 |= name == VK_KHR_PRESENT_ID_2_EXTENSION_NAME;
            set.presentation.presentWait2 |= name == VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME;
            set.presentation.swapchainMaintenance1 |= name == VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
            set.presentation.swapchainMaintenance1Ext |= name == VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
        }
        return set;
    }

    std::vector<const char*> enabledExtensions(const ExtensionSet& present)
    {
#if defined(ROJORHI_VULKAN_SETS)
        // The floor names no extension. Calibrated timestamps, dynamic rendering local read and unified image layouts are
        // enabled where present.
        std::vector<const char*> names;
        if (present.calibratedTimestamps || present.calibratedTimestampsExt)
        {
            names.push_back(present.calibratedTimestamps ? VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME : VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
        }
        if (present.dynamicRenderingLocalRead)
        {
            names.push_back(VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME);
        }
#else
        std::vector<const char*> names = { VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME,
                                           VK_KHR_SHADER_UNTYPED_POINTERS_EXTENSION_NAME,
                                           VK_KHR_DEVICE_ADDRESS_COMMANDS_EXTENSION_NAME,
                                           VK_EXT_MESH_SHADER_EXTENSION_NAME };
        // The floor requires one of the two spellings, so one of them is always enabled: KHR where present.
        names.push_back(present.calibratedTimestamps ? VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME : VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
#endif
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
        // Its dependency, VK_VERSION_1_1, and dynamic rendering, for the resolve's flag, are within every floor.
        if (present.maintenance10)
        {
            names.push_back(VK_KHR_MAINTENANCE_10_EXTENSION_NAME);
        }
        return names;
    }

    void FeatureChain::link(const ExtensionSet& extensions)
    {
        void** tail = &core.pNext;
        append(tail, v11, true);
        append(tail, v12, true);
        append(tail, v13, true);
#if defined(ROJORHI_VULKAN_SETS)
        append(tail, dynamicRenderingLocalRead, extensions.dynamicRenderingLocalRead);
#else
        append(tail, v14, true);
        append(tail, descriptorHeap, extensions.descriptorHeap);
        append(tail, untypedPointers, extensions.untypedPointers);
        append(tail, addressCommands, extensions.addressCommands);
        append(tail, meshShader, extensions.meshShader);
        append(tail, accelerationStructure, extensions.accelerationStructure);
        append(tail, rayQuery, extensions.rayQuery);
#endif
        append(tail, unifiedImageLayouts, extensions.unifiedImageLayouts);
        append(tail, maintenance10, extensions.maintenance10);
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
                             &unifiedImageLayouts.pNext,
                             &dynamicRenderingLocalRead.pNext,
                             &maintenance10.pNext })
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
#if !defined(ROJORHI_VULKAN_SETS)
        append(tail, v14, true);
        append(tail, descriptorHeap, extensions.descriptorHeap);
        append(tail, meshShader, extensions.meshShader);
#endif
        append(tail, maintenance10, extensions.maintenance10);
        *tail = nullptr;
    }

    void PropertyChain::unlink()
    {
        for (void** next : { &core.pNext, &v11.pNext, &v12.pNext, &v13.pNext, &v14.pNext, &descriptorHeap.pNext, &meshShader.pNext, &maintenance10.pNext })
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

    bool formatFeatureEnabled(Format format, const FeatureChain& features)
    {
        switch (format)
        {
        case Format::ASTC4x4Unorm:
        case Format::ASTC4x4Unorm_sRGB:
        case Format::ASTC5x5Unorm:
        case Format::ASTC5x5Unorm_sRGB:
        case Format::ASTC6x6Unorm:
        case Format::ASTC6x6Unorm_sRGB:
        case Format::ASTC8x8Unorm:
        case Format::ASTC8x8Unorm_sRGB: return features.core.features.textureCompressionASTC_LDR != VK_FALSE;
        case Format::ETC2RGB8Unorm:
        case Format::ETC2RGB8Unorm_sRGB:
        case Format::ETC2RGBA8Unorm:
        case Format::ETC2RGBA8Unorm_sRGB:
        case Format::EACR11Unorm:
        case Format::EACRG11Unorm: return features.core.features.textureCompressionETC2 != VK_FALSE;
        default: return true;
        }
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

    HeapSlots heapSlots(const VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap, bool localRead)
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
        const VkDeviceSize viewAlignment = std::max(heap.imageDescriptorAlignment, heap.bufferDescriptorAlignment);
        const uint64_t totalViews = fit(heap.maxResourceHeapSize, heap.minResourceHeapReservedRange, viewStride, viewAlignment);
        slots.views = atMost(totalViews, kMaxViewSlots);
#if !defined(ROJORHI_VULKAN_SETS)
        if (localRead && totalViews >= uint64_t{ kDesktopMinViewSlots } + kColorReadSlots && heap.maxPushDataSize >= kPushColorReadEnd &&
            viewStride <= std::numeric_limits<uint32_t>::max())
        {
            const uint32_t remainingViews = atMost(totalViews - kColorReadSlots, kMaxViewSlots);
            // VkDescriptorMappingSourcePushIndexEXT::heapOffset is 32 bits, so the range's base byte offset must fit.
            if (uint64_t{ remainingViews } * viewStride <= std::numeric_limits<uint32_t>::max())
            {
                slots.views = remainingViews;
                slots.colorReads = kColorReadSlots;
                slots.colorAttachmentRead = true;
            }
        }
#else
        static_cast<void>(localRead);
#endif
        slots.samplers =
            atMost(fit(heap.maxSamplerHeapSize, heap.minSamplerHeapReservedRange, samplerStride, heap.samplerDescriptorAlignment), kMaxSamplerSlots);
        return slots;
    }

#if defined(ROJORHI_VULKAN_SETS)
    namespace {
        // A slot count, and the limit that gives it with the value the device reports for that limit.
        struct SlotBound
        {
            uint32_t count;
            std::string_view limit;
            uint32_t value;
        };

        struct SetSlotBounds
        {
            SlotBound views;
            SlotBound samplers;
        };

        // Each count is the least of its bounds, and of those that give it the first listed is named.
        SetSlotBounds setSlotBounds(const PropertyChain& properties, uint32_t stageResourcesTaken = kMaxColorAttachments)
        {
            const VkPhysicalDeviceVulkan12Properties& v12 = properties.v12;
            // Each slot holds its own sampler object. `createSampler` and `writeSampler` run one at a time, and each makes its
            // sampler before it takes or overwrites a slot and destroys the one left over before it returns, so live samplers
            // are at most the slots and one more: a few of the device's sampler allocations are no slots.
            constexpr uint32_t kSpare = 16;
            const uint32_t allocations = properties.core.properties.limits.maxSamplerAllocationCount;
            // A view slot is a descriptor in each image array, and a stage's resources count attachments too.
            const auto half = [](uint32_t total, uint32_t taken) { return total > taken ? (total - taken) / 2 : 0; };
#define ROJORHI_VULKAN_WHOLE(field) SlotBound{ v12.field, #field, v12.field }
#define ROJORHI_VULKAN_HALF(field, taken)                                                                                                                      \
    SlotBound                                                                                                                                                  \
    {                                                                                                                                                          \
        half(v12.field, taken), #field, v12.field                                                                                                              \
    }
            const SlotBound samplers = std::ranges::min(
                { SlotBound{ kMaxSamplerSlots, "the set's own size", kMaxSamplerSlots },
                  SlotBound{ allocations > kSpare ? allocations - kSpare : 0, "maxSamplerAllocationCount", allocations },
                  ROJORHI_VULKAN_WHOLE(maxPerStageDescriptorUpdateAfterBindSamplers),
                  ROJORHI_VULKAN_WHOLE(maxDescriptorSetUpdateAfterBindSamplers) },
                {},
                &SlotBound::count
            );
            const SlotBound views = std::ranges::min(
                { SlotBound{ kMaxViewSlots, "the set's own size", kMaxViewSlots },
                  ROJORHI_VULKAN_WHOLE(maxPerStageDescriptorUpdateAfterBindSampledImages),
                  ROJORHI_VULKAN_WHOLE(maxPerStageDescriptorUpdateAfterBindStorageImages),
                  ROJORHI_VULKAN_WHOLE(maxDescriptorSetUpdateAfterBindSampledImages),
                  ROJORHI_VULKAN_WHOLE(maxDescriptorSetUpdateAfterBindStorageImages),
                  ROJORHI_VULKAN_HALF(maxPerStageUpdateAfterBindResources, stageResourcesTaken),
                  ROJORHI_VULKAN_HALF(maxUpdateAfterBindDescriptorsInAllPools, samplers.count) },
                {},
                &SlotBound::count
            );
#undef ROJORHI_VULKAN_HALF
#undef ROJORHI_VULKAN_WHOLE
            return { views, samplers };
        }
    } // namespace

    HeapSlots setSlots(const PropertyChain& properties, bool localRead)
    {
        if (localRead)
        {
            const SetSlotBounds withReads = setSlotBounds(properties, kMaxColorAttachments + kMaxColorReadAttachments);
            if (withReads.views.count >= kAndroidMinViewSlots)
            {
                return { withReads.views.count, withReads.samplers.count, 0, true };
            }
        }
        const SetSlotBounds bounds = setSlotBounds(properties, kMaxColorAttachments);
        return { bounds.views.count, bounds.samplers.count, 0, false };
    }
#endif

    Result<void> checkFloor(std::string_view deviceName, const FloorQuery& query)
    {
        const VkPhysicalDeviceProperties& properties = query.properties.core.properties;
#if defined(ROJORHI_VULKAN_SETS)
        if (properties.apiVersion < VK_API_VERSION_1_3)
        {
            return belowFloor(
                deviceName,
                std::format(
                    "Vulkan 1.3 (the device reports {}.{}.{})",
                    VK_API_VERSION_MAJOR(properties.apiVersion),
                    VK_API_VERSION_MINOR(properties.apiVersion),
                    VK_API_VERSION_PATCH(properties.apiVersion)
                )
            );
        }
#else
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
            // Either spelling meets it; the refusal names the KHR one, which a driver of the floor's date has.
            { query.extensions.calibratedTimestamps || query.extensions.calibratedTimestampsExt, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME },
        };
        for (const auto& [present, name] : extensions)
        {
            if (!present)
            {
                return belowFloor(deviceName, std::format("the device extension {}", name));
            }
        }
#endif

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
#if defined(ROJORHI_VULKAN_SETS)
                if (limit.name == kViewSlotsRow || limit.name == kSamplerSlotsRow)
                {
                    const SetSlotBounds bounds = setSlotBounds(query.properties);
                    const SlotBound& least = limit.name == kViewSlotsRow ? bounds.views : bounds.samplers;
                    return belowFloor(
                        deviceName,
                        std::format("{} is {}, below its floor of {}; {} is {} and bounds it", limit.name, value, limit.bound, least.limit, least.value)
                    );
                }
#endif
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

#if defined(ROJORHI_VULKAN_SETS)
    void maskToAndroidFloor(FloorQuery& query)
    {
        for (const FloorFeature& feature : kFeatures)
        {
            if (feature.need == FeatureNeed::Optional)
            {
                feature.set(query.features, VK_FALSE);
            }
        }
        // The floor names no extension. The presentation ones stay: a device without them has no swapchain to test.
        query.extensions = ExtensionSet{ .presentation = query.extensions.presentation };
        for (const FormatGuarantee& row : kFormats)
        {
            if (isBc(row))
            {
                query.formatFeatures[static_cast<size_t>(row.format)] = 0;
            }
        }
        // Vulkan 1.3 requires only the basic operations in compute, and every device keeps its size.
        query.properties.v11.subgroupSupportedOperations &=
            ~static_cast<VkSubgroupFeatureFlags>(VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT);
        lowerLimitsToAndroidFloor(query);
    }
#endif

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
