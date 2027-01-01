//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanDevice.cpp
/// @brief Implements Vulkan device creation and teardown, the handle seams, and stubs for the entries still to come.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanDevice.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "Core/Memory.h"
#include "Core/Swapchains.h"
#include "Core/Upscalers.h"
#include "TestSeams.h"
#include "VulkanCommon.h"
#include "VulkanPipelines.h"
#include "VulkanPresentation.h"
#include "VulkanResources.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rojoRHI {
    namespace {
        constexpr std::string_view kQueueNames[] = { "graphics", "compute", "copy" };

        template<typename T> uint64_t handleBits(T handle)
        {
            return reinterpret_cast<uint64_t>(handle);
        }

#if defined(ROJORHI_VULKAN_PRESENTS)
        void enableSurfaceExtensions(vulkan::SurfaceExtensions& enabled, std::span<const VkExtensionProperties> available, std::vector<const char*>& names)
        {
            const auto enable = [&](const char* name) {
                if (!std::ranges::any_of(available, [&](const auto& extension) { return name == std::string_view(extension.extensionName); }))
                {
                    return false;
                }
                names.push_back(name);
                return true;
            };
            // VkInstanceCreateInfo requires the dependencies of each enabled extension.
            enabled.surface = enable(VK_KHR_SURFACE_EXTENSION_NAME);
            enabled.platformSurface = enabled.surface && enable(ROJORHI_VULKAN_PLATFORM_SURFACE_EXTENSION);
            enabled.surfaceCapabilities2 = enabled.surface && enable(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
            enabled.surfaceMaintenance1 = enabled.surfaceCapabilities2 && enable(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
            enabled.surfaceMaintenance1Ext = enabled.surfaceCapabilities2 && enable(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
            enabled.swapchainColorspace = enabled.surface && enable(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
        }

        struct PresentationFeatures
        {
            VkPhysicalDevicePresentId2FeaturesKHR id{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR };
            VkPhysicalDevicePresentWait2FeaturesKHR wait{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_2_FEATURES_KHR };
            VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR maintenance{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR };

            void link(VkPhysicalDeviceFeatures2& root, const vulkan::SwapchainExtensions& enabled)
            {
                if (enabled.presentId2)
                {
                    id.pNext = std::exchange(root.pNext, &id);
                }
                if (enabled.presentWait2)
                {
                    wait.pNext = std::exchange(root.pNext, &wait);
                }
                if (enabled.presentFences()) // The KHR and EXT feature structures are one.
                {
                    maintenance.pNext = std::exchange(root.pNext, &maintenance);
                }
            }
        };

        void enableSwapchainExtensions(DeviceImpl& impl, VkPhysicalDeviceFeatures2& enabled, PresentationFeatures& features, std::vector<const char*>& names)
        {
            const vulkan::SurfaceExtensions& surface = impl.surfaceExtensions;
            const vulkan::SwapchainExtensions& advertised = impl.floor.extensions.presentation;
            vulkan::SwapchainExtensions& extensions = impl.swapchainExtensions;
            // The floor's Vulkan, 1.3 or 1.4, supplies the core properties2 dependency of swapchain maintenance1.
            extensions.swapchain = surface.surface && advertised.swapchain;
            const bool waits = !vulkan::presentWaitsHidden();
            extensions.presentId2 = extensions.swapchain && surface.surfaceCapabilities2 && advertised.presentId2 && waits;
            extensions.presentWait2 = extensions.presentId2 && advertised.presentWait2;
            extensions.swapchainMaintenance1 =
                extensions.swapchain && surface.surfaceMaintenance1 && advertised.swapchainMaintenance1 && !vulkan::khrSwapchainMaintenanceHidden();
            extensions.swapchainMaintenance1Ext =
                extensions.swapchain && surface.surfaceMaintenance1Ext && advertised.swapchainMaintenance1Ext && !extensions.swapchainMaintenance1;
            VkPhysicalDeviceFeatures2 queried{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
            features.link(queried, extensions);
            if (queried.pNext != nullptr)
            {
                impl.vki.vkGetPhysicalDeviceFeatures2(impl.physical, &queried);
            }
            extensions.presentId2 &= features.id.presentId2 == VK_TRUE;
            extensions.presentWait2 &= extensions.presentId2 && features.wait.presentWait2 == VK_TRUE;
            extensions.swapchainMaintenance1 &= features.maintenance.swapchainMaintenance1 == VK_TRUE;
            extensions.swapchainMaintenance1Ext &= features.maintenance.swapchainMaintenance1 == VK_TRUE;
            features.link(enabled, extensions);
            for (const auto& [active, name] : { std::pair{ extensions.swapchain, VK_KHR_SWAPCHAIN_EXTENSION_NAME },
                                                std::pair{ extensions.presentId2, VK_KHR_PRESENT_ID_2_EXTENSION_NAME },
                                                std::pair{ extensions.presentWait2, VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME },
                                                std::pair{ extensions.swapchainMaintenance1, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME },
                                                std::pair{ extensions.swapchainMaintenance1Ext, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME } })
            {
                if (active)
                {
                    names.push_back(name);
                }
            }
        }
#endif

        // The loader must offer Vulkan 1.4 (1.3 on a `sets` build), and VK_EXT_debug_utils in a Debug build; the validation layer must be
        // installed when the build selects it.
        Result<void> createInstance(DeviceImpl& impl, const vulkan::DebugSelection& debug)
        {
            uint32_t version = 0;
            if (const VkResult result = impl.loader.vkEnumerateInstanceVersion(&version); result != VK_SUCCESS)
            {
                return std::unexpected(vulkan::failure(result, "vkEnumerateInstanceVersion"));
            }
#if defined(ROJORHI_VULKAN_SETS)
            if (version < VK_API_VERSION_1_3)
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported,
                           std::format(
                               "the Vulkan loader offers {}.{}, and the floor needs Vulkan 1.3", VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version)
                           ) }
                );
            }
#else
            if (version < VK_API_VERSION_1_4)
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported,
                           std::format(
                               "the Vulkan loader offers {}.{}, and the floor needs Vulkan 1.4", VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version)
                           ) }
                );
            }
#endif

            const Result<std::vector<VkExtensionProperties>> available =
                vulkan::enumerate<VkExtensionProperties>("vkEnumerateInstanceExtensionProperties", [&](uint32_t* count, VkExtensionProperties* data) {
                    return impl.loader.vkEnumerateInstanceExtensionProperties(nullptr, count, data);
                });
            if (!available)
            {
                return std::unexpected(available.error());
            }
            bool debugUtils = false;
            for (const VkExtensionProperties& extension : *available)
            {
                debugUtils |= std::string_view(extension.extensionName) == VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
            }

            std::vector<const char*> layers;
            std::vector<const char*> extensions;
            if (debug.validationLayer)
            {
                const Result<std::vector<VkLayerProperties>> installed =
                    vulkan::enumerate<VkLayerProperties>("vkEnumerateInstanceLayerProperties", [&](uint32_t* count, VkLayerProperties* data) {
                        return impl.loader.vkEnumerateInstanceLayerProperties(count, data);
                    });
                if (!installed)
                {
                    return std::unexpected(installed.error());
                }
                bool found = false;
                for (const VkLayerProperties& layer : *installed)
                {
                    found |= std::string_view(layer.layerName) == vulkan::kValidationLayer;
                }
                if (!found)
                {
                    return std::unexpected(
                        Error{ ErrorCategory::Unsupported,
                               std::format(
                                   "{} is not installed, and this build selects it: install the Vulkan SDK, or build with its debug features off "
                                   "(xmake --rojorhi_vulkan_debug=off, CMake -DROJORHI_VULKAN_DEBUG=off)",
                                   vulkan::kValidationLayer
                               ) }
                    );
                }
                layers.push_back(vulkan::kValidationLayer.data());
                // The layer provides its own instance extensions, VK_EXT_debug_utils among them.
                debugUtils = true;
                if (debug.syncValidation)
                {
                    extensions.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
                }
            }
            if (debug.debugUtilsRequired && !debugUtils)
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported, "the Vulkan loader does not expose VK_EXT_debug_utils, which a Debug build requires" }
                );
            }
            if (debugUtils)
            {
                extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            }
#if defined(ROJORHI_VULKAN_PRESENTS)
            enableSurfaceExtensions(impl.surfaceExtensions, *available, extensions);
#endif

            // Messages of vkCreateInstance and vkDestroyInstance reach the messenger chained here.
            VkDebugUtilsMessengerCreateInfoEXT messenger = vulkan::messengerInfo();
            constexpr VkValidationFeatureEnableEXT sync = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
            VkValidationFeaturesEXT features{ VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT };
            features.enabledValidationFeatureCount = 1;
            features.pEnabledValidationFeatures = &sync;
            messenger.pNext = debug.syncValidation ? &features : nullptr;

            const std::string label(impl.core.label());
            VkApplicationInfo application{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
            application.pApplicationName = label.c_str();
            application.pEngineName = "RojoRHI";
            application.engineVersion = VK_MAKE_API_VERSION(0, ROJORHI_VERSION_MAJOR, ROJORHI_VERSION_MINOR, ROJORHI_VERSION_PATCH);
#if defined(ROJORHI_VULKAN_SETS)
            application.apiVersion = VK_API_VERSION_1_3;
#else
            application.apiVersion = VK_API_VERSION_1_4;
#endif

            VkInstanceCreateInfo info{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
            info.pNext = debugUtils ? &messenger : nullptr;
            info.pApplicationInfo = &application;
            info.enabledLayerCount = static_cast<uint32_t>(layers.size());
            info.ppEnabledLayerNames = layers.data();
            info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
            info.ppEnabledExtensionNames = extensions.data();
            if (const VkResult result = impl.loader.vkCreateInstance(&info, nullptr, &impl.instance); result != VK_SUCCESS)
            {
                impl.instance = VK_NULL_HANDLE;
                return std::unexpected(vulkan::failure(result, "vkCreateInstance"));
            }
            // Into the device's own table, so that vkDestroyInstance, loaded first, reaches teardown however the load ends.
            if (Result<void> table = vulkan::loadInstanceTable(impl.loader, impl.instance, debugUtils, impl.vki); !table)
            {
                return table;
            }
            vulkan::loadSurfaceEntries(impl.loader, impl.instance, impl.vki, impl.surfaceExtensions);
            impl.validationLayer = debug.validationLayer;
            return debugUtils ? impl.messenger.create(impl.vki, impl.instance) : Result<void>{};
        }

        std::vector<VkQueueFamilyProperties> queueFamilies(const vulkan::InstanceTable& table, VkPhysicalDevice physical)
        {
            uint32_t count = 0;
            table.vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
            std::vector<VkQueueFamilyProperties> families(count);
            table.vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
            families.resize(count);
            return families;
        }

        Result<void> createLogicalDevice(DeviceImpl& impl, bool& heapsRefused);

        // Every physical device is checked against the floor, and its queue families against the queues the backend
        // takes; the logical device is then created on the one `chooseDevice` picks. The heap types are the one item only
        // a `VkDevice` answers: a device they refuse counts as below the floor, and the next is picked. The error names
        // the first device's first missing item. A device whose query fails is refused as one below the floor is, so
        // creation fails only when no device meets it, or when creating on the picked one fails some other way.
        Result<void> choosePhysicalDevice(DeviceImpl& impl)
        {
            const Result<std::vector<VkPhysicalDevice>> found =
                vulkan::enumerate<VkPhysicalDevice>("vkEnumeratePhysicalDevices", [&](uint32_t* count, VkPhysicalDevice* data) {
                    return impl.vki.vkEnumeratePhysicalDevices(impl.instance, count, data);
                });
            if (!found)
            {
                return std::unexpected(found.error());
            }
            std::vector<VkPhysicalDevice> physicals = *found;
            if (vulkan::physicalDevicesListedTwice())
            {
                physicals.insert(physicals.end(), found->begin(), found->end());
            }

            std::vector<vulkan::PhysicalDeviceReport> reports;
            std::vector<vulkan::DeviceCandidate> candidates;
            reports.reserve(physicals.size());
            for (VkPhysicalDevice physical : physicals)
            {
                reports.push_back(vulkan::queryPhysicalDevice(impl.vki, physical));
            }
            for (size_t i = 0; i < physicals.size(); ++i)
            {
                const vulkan::PhysicalDeviceReport& report = reports[i];
                Result<void> floor = vulkan::floorOf(report);
                if (floor)
                {
                    const std::vector<VkQueueFamilyProperties> families = queueFamilies(impl.vki, physicals[i]);
                    if (const Result<vulkan::QueueChoice> choice = vulkan::chooseQueues(families); !choice)
                    {
                        floor = std::unexpected(Error{ ErrorCategory::Unsupported, std::format("{} ({})", choice.error().message, report.name) });
                    }
                }
                candidates.push_back(vulkan::DeviceCandidate{ report.name, report.type, std::move(floor) });
            }
            const Result<size_t> opened = vulkan::openFirstDevice(candidates, [&](size_t index, bool& passOver) {
                impl.physical = physicals[index];
                impl.floor = reports[index].query;
                return createLogicalDevice(impl, passOver);
            });
            if (!opened)
            {
                return std::unexpected(opened.error());
            }
            return {};
        }

        Result<void> openInstance(DeviceImpl& impl)
        {
            Result<vulkan::Loader> loader = vulkan::Loader::open();
            if (!loader)
            {
                return std::unexpected(std::move(loader.error()));
            }
            impl.loader = std::move(*loader);
            return createInstance(impl, vulkan::debugSelection());
        }

        // Enables every required feature but the two the floor only checks, the optional ones the device has, and the
        // floor's extensions. `heapsRefused` is set when the heap types refuse the device, which is then destroyed, with
        // nothing made on it.
        Result<void> createLogicalDevice(DeviceImpl& impl, bool& heapsRefused)
        {
            // The two seams of the sRGB resolve change what the device reported, before anything reads it.
            if (vulkan::maintenance10Hidden())
            {
                impl.floor.extensions.maintenance10 = false;
                impl.floor.features.maintenance10.maintenance10 = VK_FALSE;
            }
            if (vulkan::srgbResolveTransferIgnored())
            {
                impl.floor.properties.maintenance10.resolveSrgbFormatAppliesTransferFunction = VK_FALSE;
            }
            impl.forceSrgbResolve = vulkan::forcesSrgbResolve(impl.floor);
            vulkan::FeatureChain enabled;
            for (const vulkan::FloorFeature& feature : vulkan::floorFeatures())
            {
                if (feature.need == vulkan::FeatureNeed::Enabled)
                {
                    feature.set(enabled, VK_TRUE);
                }
                else if (feature.need == vulkan::FeatureNeed::Optional)
                {
                    feature.set(enabled, feature.get(impl.floor.features));
                }
            }
            vulkan::ExtensionSet linked = impl.floor.extensions;
            linked.accelerationStructure = false;
            linked.rayQuery = false;
            enabled.link(linked);
            std::vector<const char*> extensions = vulkan::enabledExtensions(impl.floor.extensions);
            bool presentationEnabled = false;
#if defined(ROJORHI_VULKAN_PRESENTS)
            PresentationFeatures presentation;
            enableSwapchainExtensions(impl, enabled.core, presentation, extensions);
            // Present waits are not needed: a swapchain bounded by its images presents with the fences alone.
            presentationEnabled = impl.surfaceExtensions.platformSurface && impl.swapchainExtensions.presentFences();
#endif

            // The floor selects the adapter without requiring presentation. The enabled features decide its final indices.
            const std::vector<VkQueueFamilyProperties> families = queueFamilies(impl.vki, impl.physical);
            const Result<vulkan::QueueChoice> choice =
                vulkan::chooseQueues(families, vulkan::sharedQueuesForced(), presentationEnabled, vulkan::graphicsQueueCountLimit());
            if (!choice)
            {
                return std::unexpected(choice.error());
            }
            impl.queueChoice = *choice;
            constexpr float priorities[] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
            // All indices are from the graphics family and fit its reported count (VUID-VkDeviceQueueCreateInfo-queueCount-00382).
            const uint32_t family = choice->slots[static_cast<size_t>(QueueType::Graphics)].family;
            VkDeviceQueueCreateInfo queues{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
            queues.queueFamilyIndex = family;
            queues.queueCount = choice->count(family);
            queues.pQueuePriorities = priorities;

            VkDeviceCreateInfo info{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
            info.pNext = &enabled.core;
            info.queueCreateInfoCount = 1;
            info.pQueueCreateInfos = &queues;
            info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
            info.ppEnabledExtensionNames = extensions.data();
#if !defined(NDEBUG)
            vulkan::CaptureDeviceCreateInfo::notify(info);
#endif
            if (const VkResult result = impl.vki.vkCreateDevice(impl.physical, &info, nullptr, &impl.device); result != VK_SUCCESS)
            {
                impl.device = VK_NULL_HANDLE;
                return std::unexpected(vulkan::failure(result, "vkCreateDevice"));
            }
            impl.depthRangeUnrestricted = impl.floor.extensions.depthRangeUnrestricted;
            impl.addressRead = vulkan::addressReadForced();
            impl.bufferUpload = vulkan::bufferUploadForced();
            // As the instance's: vkDestroyDevice and vkDeviceWaitIdle load first.
            if (Result<void> table = vulkan::loadDeviceTable(impl.vki, impl.device, impl.vkd); !table)
            {
                return table;
            }
            vulkan::setName(impl.vki, impl.device, VK_OBJECT_TYPE_DEVICE, handleBits(impl.device), impl.core.label());
            VkPhysicalDeviceMemoryProperties memory = {};
            impl.vki.vkGetPhysicalDeviceMemoryProperties(impl.physical, &memory);
            if (vulkan::takeHeapTypesRefusal())
            {
                memory.memoryTypeCount = 0;
            }
            if (Result<void> heaps = vulkan::readHeapTypes(impl, memory); !heaps)
            {
                impl.vkd.vkDestroyDevice(impl.device, nullptr);
                impl.device = VK_NULL_HANDLE;
                impl.vkd = {};
                heapsRefused = true;
                heaps.error().message += std::format(" ({})", impl.floor.properties.core.properties.deviceName);
                return heaps;
            }
            vulkan::loadSwapchainEntries(impl.vki, impl.device, impl.vkd, impl.swapchainExtensions);

            VkQueue spareQueue = VK_NULL_HANDLE;
#if defined(ROJORHI_VULKAN_PRESENTS)
            if (const auto& spare = impl.queueChoice.spare)
            {
                // The device queue count includes this slot (VUID-vkGetDeviceQueue-queueIndex-00385).
                impl.vkd.vkGetDeviceQueue(impl.device, spare->family, spare->index, &spareQueue);
                impl.presentation.spareQueue = spareQueue;
                vulkan::setName(impl.vki, impl.device, VK_OBJECT_TYPE_QUEUE, handleBits(spareQueue), "rojorhi.spare");
            }
#endif
            for (QueueImpl& queue : impl.queues)
            {
                queue.slot = impl.queueChoice.slots[static_cast<size_t>(queue.type)];
                impl.vkd.vkGetDeviceQueue(impl.device, queue.slot.family, queue.slot.index, &queue.native);
                // An alias keeps the name of its VkQueue.
                bool named = queue.native == spareQueue;
                for (const QueueImpl& other : impl.queues)
                {
                    named = named || (other.type < queue.type && other.native == queue.native);
                }
                if (named)
                {
                    continue;
                }
                vulkan::setName(
                    impl.vki,
                    impl.device,
                    VK_OBJECT_TYPE_QUEUE,
                    handleBits(queue.native),
                    std::format("{}.{}", impl.core.label(), kQueueNames[static_cast<size_t>(queue.type)])
                );
            }
            impl.upload.slot = impl.queueChoice.upload;
            impl.vkd.vkGetDeviceQueue(impl.device, impl.upload.slot.family, impl.upload.slot.index, &impl.upload.native);
            if (impl.upload.native != spareQueue && impl.upload.native != impl.queues[static_cast<size_t>(QueueType::Graphics)].native)
            {
                vulkan::setName(impl.vki, impl.device, VK_OBJECT_TYPE_QUEUE, handleBits(impl.upload.native), "rojorhi.upload");
            }
            vulkan::assignSubmitLocks(impl);
            impl.timestamps.create(impl, families);
            if (Result<void> frames = impl.frames.create(impl); !frames)
            {
                return frames;
            }
            if (const uint32_t lazyType = vulkan::forcedLazyMemoryType();
                lazyType < memory.memoryTypeCount && (memory.memoryTypes[lazyType].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0)
            {
                memory.memoryTypes[lazyType].propertyFlags |= VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
            }
#if defined(ROJORHI_VULKAN_SETS)
            // Each live memory object may take a slot of the block table, so the suballocator's refusal covers a full one.
            const uint32_t maxAllocations = std::min(impl.floor.properties.core.properties.limits.maxMemoryAllocationCount, vulkan::BlockTable::kCapacity);
#else
            const uint32_t maxAllocations = impl.floor.properties.core.properties.limits.maxMemoryAllocationCount;
#endif
            impl.memory.create(memory, vulkan::nativeMemory(impl), vulkan::smallBarForced(), maxAllocations);
            if (Result<void> stager = impl.stager.create(impl); !stager)
            {
                return stager;
            }
#if defined(ROJORHI_VULKAN_SETS)
            if (Result<void> set = vulkan::createGlobalSet(impl, impl.globalSet); !set)
            {
                return set;
            }
#else
            if (Result<void> heaps = vulkan::createDescriptorHeaps(impl); !heaps)
            {
                return heaps;
            }
#endif
            // The descriptor heaps open mapped, device-addressable buffer blocks at startup. Their memory policy lets
            // the zero record reuse that space and only selects coherent memory. A `sets` build has no heaps, and the
            // record takes memory of the same kind.
            constexpr size_t zeroRecordBytes = 16;
            Result<vulkan::NativeBuffer> record =
                vulkan::createNativeBuffer(impl, zeroRecordBytes, vulkan::MemoryUse::DescriptorHeap, "rojorhi.zero-record", nullptr, 0);
            if (!record)
            {
                return std::unexpected(std::move(record.error()));
            }
#if !defined(ROJORHI_VULKAN_SETS)
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
#endif
            std::memset(record->memory.host, 0, zeroRecordBytes);
            impl.zeroRecord = *record;
            return {};
        }

        // Runs whether or not all of the state was created: the device idles, the core retires every record, then
        // every native object is destroyed in reverse order of creation; deleting the state releases the loader.
        void teardown(DeviceImpl* impl)
        {
            // An entry is null only when its table failed before reaching it, which leaves nothing that needs it, or when
            // the loader lacks the destroy entry itself. vkDestroyDevice is then resolved through the instance, and if that
            // fails too the instance is left to the process's exit with its device, never destroyed while a child lives.
            bool deviceLost = false;
            if (impl->device != VK_NULL_HANDLE && impl->vkd.vkDeviceWaitIdle != nullptr)
            {
                // The device idle covers every queue, including the spare. A lost device runs nothing more, so
                // its objects may go. Any other failure may leave work using them, and destroyDevice cannot report it.
                const VkResult idle = impl->vkd.vkDeviceWaitIdle(impl->device);
                deviceLost = idle == VK_ERROR_DEVICE_LOST;
                if (!deviceLost)
                {
                    vulkan::requireSuccess(idle, "vkDeviceWaitIdle in destroyDevice");
                }
            }
            impl->frames.stopReleasing();
            if (impl->device != VK_NULL_HANDLE)
            {
                // Destroy retained upload resources before the core can retire their heaps.
                impl->stager.destroy(*impl);
            }
            impl->core.beginDestroy();
#if defined(ROJORHI_VULKAN_PRESENTS)
            vulkan::releaseSwapchains(*impl, deviceLost);
#endif
            // Every record has retired: each fence's semaphore into the kept list, each buffer's and heap's range back to
            // the suballocator. No queue holds work.
            if (impl->device != VK_NULL_HANDLE)
            {
                impl->lists.destroyAll(*impl);
                vulkan::destroySubmitTimings(*impl);
                if (impl->zeroRecord.buffer != VK_NULL_HANDLE)
                {
                    vulkan::destroyNativeBuffer(*impl, impl->zeroRecord);
                }
#if defined(ROJORHI_VULKAN_SETS)
                vulkan::destroyGlobalSet(*impl, impl->globalSet);
#else
                vulkan::destroyDescriptorHeaps(*impl);
#endif
                impl->pipelineCache.destroy(*impl);
                impl->memory.destroyAll();
                impl->frames.destroyAll(*impl);
            }
            bool deviceLive = false;
            if (impl->device != VK_NULL_HANDLE)
            {
                PFN_vkDestroyDevice destroy = impl->vkd.vkDestroyDevice;
                if (destroy == nullptr)
                {
                    destroy = reinterpret_cast<PFN_vkDestroyDevice>(impl->loader.vkGetInstanceProcAddr(impl->instance, "vkDestroyDevice"));
                }
                if (destroy != nullptr)
                {
                    destroy(impl->device, nullptr);
                }
                deviceLive = destroy == nullptr;
            }
            if (impl->instance != VK_NULL_HANDLE && !deviceLive)
            {
                impl->messenger.destroy(impl->vki, impl->instance);
                if (impl->vki.vkDestroyInstance != nullptr)
                {
                    impl->vki.vkDestroyInstance(impl->instance, nullptr);
                }
            }
            delete impl;
        }

        // Owns a device under construction: whatever leaves `createDevice` early, an error or an allocation's throw,
        // tears down what was created.
        struct Teardown
        {
            void operator()(DeviceImpl* impl) const
            {
                teardown(impl);
            }
        };
    } // namespace

    DeviceImpl& DeviceImpl::of(Device device)
    {
        core::checkObject(device.m_impl, "Device");
        return *device.m_impl;
    }

    Device DeviceImpl::wrap(DeviceImpl* impl)
    {
        Device device;
        device.m_impl = impl;
        return device;
    }

    QueueImpl& QueueImpl::of(Queue queue)
    {
        core::checkObject(queue.m_impl, "Queue");
        return *queue.m_impl;
    }

    Queue QueueImpl::wrap(QueueImpl* impl)
    {
        Queue queue;
        queue.m_impl = impl;
        return queue;
    }

    namespace core {
        DeviceCore& coreOf(Device device)
        {
            return DeviceImpl::of(device).core;
        }

        SwapchainCore& coreOf([[maybe_unused]] Swapchain swapchain)
        {
#if defined(ROJORHI_VULKAN_PRESENTS)
            return SwapchainImpl::of(swapchain).core;
#else
            vulkan::notImplemented("core::coreOf(Swapchain)");
#endif
        }
    } // namespace core

    Result<Device> createDevice(const DeviceDesc& desc) noexcept
    {
        if (Result<void> valid = core::validateDeviceDesc(desc); !valid)
        {
            return std::unexpected(std::move(valid.error()));
        }
        // The core resolves and checks the label before anything native opens.
        std::unique_ptr<DeviceImpl, Teardown> impl(new DeviceImpl(desc));
        Result<void> created = openInstance(*impl);
        if (created)
        {
            core::RetireHooks hooks;
            hooks.context = impl.get();
            hooks.buffer = vulkan::retireBuffer;
            hooks.texture = vulkan::retireTexture;
#if defined(ROJORHI_VULKAN_SETS)
            // A slot holds a `VkImageView` or a `VkSampler`, destroyed when the core retires it.
            hooks.view = vulkan::retireView;
            hooks.sampler = vulkan::retireSampler;
#else
            // Descriptor slots hold bytes only, so retiring them makes no native call.
            hooks.countDescriptorSlotReleases = false;
#endif
            hooks.heap = vulkan::retireHeap;
            hooks.fence = vulkan::retireFence;
            hooks.shaderLibrary = vulkan::retireShaderLibrary;
            hooks.pipeline = vulkan::retirePipeline;
            hooks.frameSlot = vulkan::reuseSlot;
            hooks.waitFrame = vulkan::waitFrame;
            hooks.scopeTimes = vulkan::scopeTimes;
            impl->core.setRetireHooks(hooks);
            impl->core.setArenaSource(vulkan::createArenaPage);
#if defined(_WIN32)
            impl->core.setSurfaceCheck(vulkan::isWindowSurface);
#endif
            // A suballocated resource is no memory object of its own: on Vulkan each `vkAllocateMemory` counts one
            // `gpuAllocations` and one `nativeCreateCalls` where it is made, so the buffer and texture pools count their
            // `vkCreateBuffer` and `vkCreateImage` alone, and the heap pool, whose one native call is that allocation,
            // counts nothing.
            core::DeviceCounts& counts = impl->core.counts();
#if defined(ROJORHI_VULKAN_SETS)
            // A buffer is a range of its memory's buffer, so creating one makes no native object; its memory is counted.
            impl->core.pool<Buffer>().countInto(nullptr);
            // The floor takes no maintenance 5, without which a point pipeline's vertex entry writes its point size.
            impl->core.requirePointSizeWrite();
#else
            impl->core.pool<Buffer>().countInto(&counts.nativeCreateCalls);
#endif
            impl->core.pool<Texture>().countInto(&counts.nativeCreateCalls);
            impl->core.pool<Heap>().countInto(nullptr);
            // A library makes one `VkShaderModule` per entry, each counted where it is made.
            impl->core.pool<ShaderLibrary>().countInto(nullptr);
            created = choosePhysicalDevice(*impl);
        }
        if (created)
        {
            created = vulkan::reportCapabilities(*impl);
        }
        if (created)
        {
            // Never an error: a blob it cannot use is a warning and a miss (chapter 06).
            impl->pipelineCache.open(*impl, desc.pipelineCache);
        }
        if (!created)
        {
            return std::unexpected(std::move(created.error()));
        }
        vulkan::noteMaxAddrOffset(impl->core.capabilities().limits.maxAddrOffset);
        return DeviceImpl::wrap(impl.release());
    }

    namespace vulkan {
        namespace {
            std::atomic<uint32_t> g_smallBarSeams = 0;
            constexpr uint32_t kNoForcedLazyMemoryType = UINT32_MAX;
            std::atomic<uint32_t> g_forcedLazyMemoryType = kNoForcedLazyMemoryType;
            std::atomic<uint32_t> g_sharedQueueSeams = 0;
            constinit std::atomic<uint32_t> g_graphicsQueueCountLimit = UINT32_MAX;
            std::atomic<uint32_t> g_addressReadSeams = 0;
            std::atomic<uint32_t> g_bufferUploadSeams = 0;
            std::atomic<uint32_t> g_ignorePresentWaitSeams = 0;
            std::atomic<uint32_t> g_hidePresentWaitSeams = 0;
            std::atomic<uint32_t> g_hideKhrMaintenanceSeams = 0;
            std::atomic<uint32_t> g_hideMaintenance10Seams = 0;
            std::atomic<uint32_t> g_ignoreSrgbResolveTransferSeams = 0;
            std::atomic<uint32_t> g_descriptorWriteFailures = 0;
            std::atomic<uint32_t> g_heapTypesRefusals = 0;
            // The seam can still be alive after all its refusals have been taken.
            std::atomic_flag g_heapTypesRefusalSeamAlive;
            std::atomic<uint32_t> g_listedTwiceSeams = 0;
            // The seam can still be alive after all its failures have been taken.
            std::atomic_flag g_descriptorWriteSeamAlive;

            // The upper word holds remaining failures and the lower word holds calls to let through first. An exhausted
            // seam keeps a nonzero state until its destructor, so it still rejects nesting.
            constexpr uint64_t kAttachmentViewFailure = uint64_t{ 1 } << 32;
            constexpr uint64_t kAttachmentViewSeamExhausted = 1;
            std::atomic<uint64_t> g_attachmentViewFailures = 0;

            struct GraphicsQueueCountSeams
            {
                std::mutex mutex;
                std::multiset<uint32_t> limits;
            };

            GraphicsQueueCountSeams& graphicsQueueCountSeams()
            {
                static GraphicsQueueCountSeams seams;
                return seams;
            }
        } // namespace

        ForceSmallBar::ForceSmallBar()
        {
            g_smallBarSeams.fetch_add(1, std::memory_order_relaxed);
        }

        ForceSmallBar::~ForceSmallBar()
        {
            g_smallBarSeams.fetch_sub(1, std::memory_order_relaxed);
        }

        bool smallBarForced()
        {
            return g_smallBarSeams.load(std::memory_order_relaxed) > 0;
        }

        ForceLazyMemoryType::ForceLazyMemoryType(uint32_t typeIndex)
        {
            ROJORHI_INTERNAL_ASSERT(typeIndex != kNoForcedLazyMemoryType, "ForceLazyMemoryType needs a memory type index");
            [[maybe_unused]] const uint32_t previous = g_forcedLazyMemoryType.exchange(typeIndex, std::memory_order_relaxed);
            ROJORHI_INTERNAL_ASSERT(previous == kNoForcedLazyMemoryType, "ForceLazyMemoryType does not support nesting");
        }

        ForceLazyMemoryType::~ForceLazyMemoryType()
        {
            g_forcedLazyMemoryType.store(kNoForcedLazyMemoryType, std::memory_order_relaxed);
        }

        uint32_t forcedLazyMemoryType()
        {
            return g_forcedLazyMemoryType.load(std::memory_order_relaxed);
        }

        ForceSharedQueues::ForceSharedQueues()
        {
            g_sharedQueueSeams.fetch_add(1, std::memory_order_relaxed);
        }

        ForceSharedQueues::~ForceSharedQueues()
        {
            g_sharedQueueSeams.fetch_sub(1, std::memory_order_relaxed);
        }

        bool sharedQueuesForced()
        {
            return g_sharedQueueSeams.load(std::memory_order_relaxed) > 0;
        }

        ForceGraphicsQueueCount::ForceGraphicsQueueCount(uint32_t count) : m_count(count)
        {
            auto& seams = graphicsQueueCountSeams();
            std::lock_guard lock(seams.mutex);
            seams.limits.insert(m_count);
            g_graphicsQueueCountLimit.store(*seams.limits.begin(), std::memory_order_relaxed);
        }

        ForceGraphicsQueueCount::~ForceGraphicsQueueCount()
        {
            auto& seams = graphicsQueueCountSeams();
            std::lock_guard lock(seams.mutex);
            seams.limits.erase(seams.limits.find(m_count));
            g_graphicsQueueCountLimit.store(seams.limits.empty() ? UINT32_MAX : *seams.limits.begin(), std::memory_order_relaxed);
        }

        uint32_t graphicsQueueCountLimit()
        {
            return g_graphicsQueueCountLimit.load(std::memory_order_relaxed);
        }

        ForceAddressRead::ForceAddressRead()
        {
            g_addressReadSeams.fetch_add(1, std::memory_order_relaxed);
        }

        ForceAddressRead::~ForceAddressRead()
        {
            g_addressReadSeams.fetch_sub(1, std::memory_order_relaxed);
        }

        bool addressReadForced()
        {
            return g_addressReadSeams.load(std::memory_order_relaxed) > 0;
        }

        ForceBufferUpload::ForceBufferUpload()
        {
            g_bufferUploadSeams.fetch_add(1, std::memory_order_relaxed);
        }

        ForceBufferUpload::~ForceBufferUpload()
        {
            g_bufferUploadSeams.fetch_sub(1, std::memory_order_relaxed);
        }

        bool bufferUploadForced()
        {
            return g_bufferUploadSeams.load(std::memory_order_relaxed) > 0;
        }

        IgnorePresentWaits::IgnorePresentWaits()
        {
            g_ignorePresentWaitSeams.fetch_add(1, std::memory_order_relaxed);
        }

        IgnorePresentWaits::~IgnorePresentWaits()
        {
            g_ignorePresentWaitSeams.fetch_sub(1, std::memory_order_relaxed);
        }

        bool presentWaitsIgnored()
        {
            return g_ignorePresentWaitSeams.load(std::memory_order_relaxed) > 0;
        }

        HidePresentWaits::HidePresentWaits()
        {
            g_hidePresentWaitSeams.fetch_add(1, std::memory_order_relaxed);
        }

        HidePresentWaits::~HidePresentWaits()
        {
            g_hidePresentWaitSeams.fetch_sub(1, std::memory_order_relaxed);
        }

        bool presentWaitsHidden()
        {
            return g_hidePresentWaitSeams.load(std::memory_order_relaxed) > 0;
        }

        HideKhrSwapchainMaintenance::HideKhrSwapchainMaintenance()
        {
            g_hideKhrMaintenanceSeams.fetch_add(1, std::memory_order_relaxed);
        }

        HideKhrSwapchainMaintenance::~HideKhrSwapchainMaintenance()
        {
            g_hideKhrMaintenanceSeams.fetch_sub(1, std::memory_order_relaxed);
        }

        bool khrSwapchainMaintenanceHidden()
        {
            return g_hideKhrMaintenanceSeams.load(std::memory_order_relaxed) > 0;
        }

        HideMaintenance10::HideMaintenance10()
        {
            g_hideMaintenance10Seams.fetch_add(1, std::memory_order_relaxed);
        }

        HideMaintenance10::~HideMaintenance10()
        {
            g_hideMaintenance10Seams.fetch_sub(1, std::memory_order_relaxed);
        }

        bool maintenance10Hidden()
        {
            return g_hideMaintenance10Seams.load(std::memory_order_relaxed) > 0;
        }

        IgnoreSrgbResolveTransfer::IgnoreSrgbResolveTransfer()
        {
            g_ignoreSrgbResolveTransferSeams.fetch_add(1, std::memory_order_relaxed);
        }

        IgnoreSrgbResolveTransfer::~IgnoreSrgbResolveTransfer()
        {
            g_ignoreSrgbResolveTransferSeams.fetch_sub(1, std::memory_order_relaxed);
        }

        bool srgbResolveTransferIgnored()
        {
            return g_ignoreSrgbResolveTransferSeams.load(std::memory_order_relaxed) > 0;
        }

        FailDescriptorWrites::FailDescriptorWrites(uint32_t count)
        {
            [[maybe_unused]] const bool wasAlive = g_descriptorWriteSeamAlive.test_and_set(std::memory_order_acquire);
            ROJORHI_INTERNAL_ASSERT(!wasAlive, "FailDescriptorWrites does not support nesting");
            g_descriptorWriteFailures.fetch_add(count, std::memory_order_relaxed);
        }

        FailDescriptorWrites::~FailDescriptorWrites()
        {
            g_descriptorWriteFailures.store(0, std::memory_order_relaxed);
            g_descriptorWriteSeamAlive.clear(std::memory_order_release);
        }

        bool takeDescriptorWriteFailure()
        {
            uint32_t remaining = g_descriptorWriteFailures.load(std::memory_order_relaxed);
            while (remaining != 0)
            {
                if (g_descriptorWriteFailures.compare_exchange_weak(remaining, remaining - 1, std::memory_order_relaxed))
                {
                    return true;
                }
            }
            return false;
        }

        FailAttachmentViews::FailAttachmentViews(uint32_t count, uint32_t skip)
        {
            const uint64_t state = count == 0 ? kAttachmentViewSeamExhausted : count * kAttachmentViewFailure + skip;
            [[maybe_unused]] const uint64_t previous = g_attachmentViewFailures.exchange(state, std::memory_order_relaxed);
            ROJORHI_INTERNAL_ASSERT(previous == 0, "FailAttachmentViews does not support nesting");
        }

        FailAttachmentViews::~FailAttachmentViews()
        {
            g_attachmentViewFailures.store(0, std::memory_order_relaxed);
        }

        bool takeAttachmentViewFailure()
        {
            uint64_t state = g_attachmentViewFailures.load(std::memory_order_relaxed);
            while (state >= kAttachmentViewFailure)
            {
                const bool fail = static_cast<uint32_t>(state) == 0;
                const uint64_t remaining = state - (fail ? kAttachmentViewFailure : 1);
                const uint64_t next = remaining == 0 ? kAttachmentViewSeamExhausted : remaining;
                if (g_attachmentViewFailures.compare_exchange_weak(state, next, std::memory_order_relaxed))
                {
                    return fail;
                }
            }
            return false;
        }

        RefuseHeapTypes::RefuseHeapTypes(uint32_t count)
        {
            [[maybe_unused]] const bool wasAlive = g_heapTypesRefusalSeamAlive.test_and_set(std::memory_order_acquire);
            ROJORHI_INTERNAL_ASSERT(!wasAlive, "RefuseHeapTypes does not support nesting");
            g_heapTypesRefusals.store(count, std::memory_order_relaxed);
        }

        RefuseHeapTypes::~RefuseHeapTypes()
        {
            g_heapTypesRefusals.store(0, std::memory_order_relaxed);
            g_heapTypesRefusalSeamAlive.clear(std::memory_order_release);
        }

        bool takeHeapTypesRefusal()
        {
            uint32_t remaining = g_heapTypesRefusals.load(std::memory_order_relaxed);
            while (remaining != 0)
            {
                if (g_heapTypesRefusals.compare_exchange_weak(remaining, remaining - 1, std::memory_order_relaxed))
                {
                    return true;
                }
            }
            return false;
        }

        ListPhysicalDevicesTwice::ListPhysicalDevicesTwice()
        {
            g_listedTwiceSeams.fetch_add(1, std::memory_order_relaxed);
        }

        ListPhysicalDevicesTwice::~ListPhysicalDevicesTwice()
        {
            g_listedTwiceSeams.fetch_sub(1, std::memory_order_relaxed);
        }

        bool physicalDevicesListedTwice()
        {
            return g_listedTwiceSeams.load(std::memory_order_relaxed) > 0;
        }

#if !defined(NDEBUG)
        namespace {
            thread_local const CaptureDeviceCreateInfo* g_deviceCreateCapture = nullptr;
        } // namespace

        CaptureDeviceCreateInfo::CaptureDeviceCreateInfo(DeviceCreateInfoCallback callback, void* context) noexcept
            : m_callback(callback), m_context(context), m_previous(g_deviceCreateCapture)
        {
            g_deviceCreateCapture = this;
        }

        CaptureDeviceCreateInfo::~CaptureDeviceCreateInfo()
        {
            ROJORHI_INTERNAL_ASSERT(g_deviceCreateCapture == this, "CaptureDeviceCreateInfo must unwind in LIFO order");
            g_deviceCreateCapture = m_previous;
        }

        void CaptureDeviceCreateInfo::notify(const VkDeviceCreateInfo& info)
        {
            if (g_deviceCreateCapture != nullptr && g_deviceCreateCapture->m_callback != nullptr)
            {
                g_deviceCreateCapture->m_callback(info, g_deviceCreateCapture->m_context);
            }
        }
#endif
    } // namespace vulkan

    void destroyDevice(Device device) noexcept
    {
        teardown(&DeviceImpl::of(device));
    }

    const Capabilities& Device::capabilities() const noexcept
    {
        return DeviceImpl::of(*this).core.capabilities();
    }

    FormatCapabilities Device::formatCapabilities(Format format) const noexcept
    {
        return DeviceImpl::of(*this).core.formatCapabilities(format);
    }

    Counters Device::counters() const noexcept
    {
        return DeviceImpl::of(*this).core.counters();
    }

    std::span<const ScopeTiming> Device::scopeTimings() noexcept
    {
        return DeviceImpl::of(*this).core.scopeTimings();
    }

    Result<void> Device::beginCapture(std::string_view path) noexcept
    {
        return core::beginCapture(DeviceImpl::of(*this).core, path);
    }

    // Vulkan installs no capture hook, so beginCapture cannot start a capture.
    void Device::endCapture() noexcept
    {
        core::endCapture(DeviceImpl::of(*this).core);
        vulkan::notImplemented("Device::endCapture");
    }

    // Both overloads require Sparse usage, which Vulkan does not support in 1.2.0.
    TileShape Device::tileShape(Texture texture) noexcept
    {
        core::tileShape(DeviceImpl::of(*this).core, texture);
        vulkan::notImplemented("Device::tileShape(Texture)");
    }

    TileShape Device::tileShape(Buffer buffer) noexcept
    {
        core::tileShape(DeviceImpl::of(*this).core, buffer);
        vulkan::notImplemented("Device::tileShape(Buffer)");
    }

    Queue Device::queue(QueueType type) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const size_t index = static_cast<size_t>(type);
        ROJORHI_INTERNAL_ASSERT(index < impl.queues.size(), "a QueueType outside the enumerators has no queue");
        return QueueImpl::wrap(&impl.queues[index]);
    }

    Result<std::vector<std::byte>> Device::pipelineCacheData() noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        return impl.pipelineCache.data(impl);
    }

    Result<Upscaler> Device::createUpscaler(const UpscalerDesc& desc) noexcept
    {
        if (Result<core::UpscalerRecord> prepared = core::prepareUpscaler(DeviceImpl::of(*this).core, desc); !prepared)
        {
            return std::unexpected(std::move(prepared.error()));
        }
        return vulkan::unsupported("Device::createUpscaler");
    }

    void Device::destroy(Upscaler upscaler) noexcept
    {
        DeviceImpl::of(*this).core.destroy(upscaler);
    }

    Extent2D Device::minInputContent(Upscaler upscaler) const noexcept
    {
        return core::minInputContent(DeviceImpl::of(*this).core, upscaler);
    }
} // namespace rojoRHI
