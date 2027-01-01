//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanSwapchainTests.cpp
/// @brief Exercises Vulkan swapchain negotiation, acquisition, presentation and retirement.
//----------------------------------------------------------------------------------------------------------------------

#if defined(_WIN32) || defined(__ANDROID__)

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "SubmitTiming.h"
#include "Support/Backend.h"
#include "Support/MessageScope.h"
#include "Support/PassKit.h"
#include "TestSeams.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"
#include "VulkanPresentation.h"
#include "VulkanRecording.h"

#include <catch2/catch_test_macros.hpp>

#if defined(__ANDROID__)
#include "Support/Android/ReaderWindow.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <exception>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace rojoRHI;
using namespace std::chrono_literals;

namespace {
    constexpr Extent2D kSurfaceExtent{ 256, 256 };
    // Capabilities::sdrSwapchainFormat, which an Android surface takes where it need not take BGRA8Unorm.
#if defined(__ANDROID__)
    constexpr Format kSdrFormat = Format::RGBA8Unorm;
    constexpr VkFormat kSdrNativeFormat = VK_FORMAT_R8G8B8A8_UNORM;
    constexpr std::string_view kSdrFormatName = "RGBA8Unorm";
    constexpr bool kPresentsHdr = false;
    using PlatformSurfaceCreateInfo = VkAndroidSurfaceCreateInfoKHR;
    using PfnCreatePlatformSurface = PFN_vkCreateAndroidSurfaceKHR;
#else
    constexpr Format kSdrFormat = Format::BGRA8Unorm;
    constexpr VkFormat kSdrNativeFormat = VK_FORMAT_B8G8R8A8_UNORM;
    constexpr std::string_view kSdrFormatName = "BGRA8Unorm";
    constexpr bool kPresentsHdr = true;
    using PlatformSurfaceCreateInfo = VkWin32SurfaceCreateInfoKHR;
    using PfnCreatePlatformSurface = PFN_vkCreateWin32SurfaceKHR;
#endif
    constexpr auto kCheckpointTimeout = 2s;
    constexpr uint64_t kTestWaitNs = std::chrono::duration_cast<std::chrono::nanoseconds>(kCheckpointTimeout).count();
    constexpr std::string_view kMissingAcquireDiagnostic = "UNASSIGNED-non-acquired-swapchain-image-used";
    constexpr std::string_view kSingleQueueRefusal = "Vulkan presentation needs a second queue in the graphics queue family, which has one";

    bool presentationExtensionsEnabled(const DeviceImpl& impl)
    {
        return impl.surfaceExtensions.platformSurface && impl.swapchainExtensions.presentWait2 && impl.swapchainExtensions.swapchainMaintenance1;
    }

    enum class Presentation
    {
        Required,
        Optional
    };

    void requireUnsharedPresentationQueues()
    {
        if (vulkan::sharedQueuesForced())
        {
            SKIP(kSingleQueueRefusal);
        }
    }

    Device makeDevice(Presentation presentation, [[maybe_unused]] bool validationTracker)
    {
        if (presentation == Presentation::Required)
        {
            requireUnsharedPresentationQueues();
        }
        DeviceDesc desc{ .framesInFlight = 2, .pipelineCacheData = false };
#ifndef NDEBUG
        desc.validation = validationTracker;
#endif
        const Result<Device> created = createDevice(desc);
        if (!created && created.error().category == ErrorCategory::Unsupported && created.error().message.contains(vulkan::kValidationLayer) &&
            created.error().message.contains("is not installed"))
        {
            SKIP("the Vulkan swapchain tests require the Khronos validation layer in this build");
        }
        INFO((created ? "ok" : created.error().message));
        REQUIRE(created.has_value());
        return *created;
    }

    struct TestDevice
    {
        explicit TestDevice(Presentation presentation = Presentation::Required, bool validationTracker = true)
            : device(makeDevice(presentation, validationTracker))
        {
            const uint32_t family = impl.queues[static_cast<size_t>(QueueType::Graphics)].slot.family;
            if (presentation == Presentation::Required && impl.queueChoice.count(family) == 1 && presentationExtensionsEnabled(impl))
            {
                destroy();
                SKIP(kSingleQueueRefusal);
            }
        }

        ~TestDevice()
        {
            destroy();
        }

        void destroy()
        {
            if (std::exchange(m_alive, false))
            {
                destroyDevice(device);
            }
        }

        TestDevice(const TestDevice&) = delete;
        TestDevice& operator=(const TestDevice&) = delete;

        Device device;
        DeviceImpl& impl = DeviceImpl::of(device);

      private:
        bool m_alive = true;
    };

    void requireLayerWithoutWaitAnyTracking(const DeviceImpl& impl)
    {
        const auto layers = vulkan::enumerate<VkLayerProperties>("vkEnumerateInstanceLayerProperties", [&](uint32_t* count, VkLayerProperties* data) {
            return impl.loader.vkEnumerateInstanceLayerProperties(count, data);
        });
        REQUIRE(layers.has_value());
        const auto layer =
            std::ranges::find_if(*layers, [](const VkLayerProperties& info) { return std::string_view(info.layerName) == vulkan::kValidationLayer; });
        REQUIRE(layer != layers->end());
        constexpr uint32_t knownVersion = VK_MAKE_API_VERSION(0, 1, 4, 363);
        if (layer->specVersion != knownVersion || layer->implementationVersion != 1)
        {
            SKIP(
                "the negative wait-any case requires VK_LAYER_KHRONOS_validation 1.4.363 implementation 1, found "
                << VK_API_VERSION_MAJOR(layer->specVersion) << '.' << VK_API_VERSION_MINOR(layer->specVersion) << '.'
                << VK_API_VERSION_PATCH(layer->specVersion) << " implementation " << layer->implementationVersion
            );
        }
    }

    struct Frame
    {
        explicit Frame(Device device) : device(device)
        {
            device.beginFrame();
        }

        ~Frame()
        {
            device.endFrame();
        }

        Frame(const Frame&) = delete;
        Frame& operator=(const Frame&) = delete;

        Device device;
    };

    template<typename T> class Patch
    {
      public:
        Patch(T& entry, T replacement) : native(entry), m_entry(&entry)
        {
            entry = replacement;
        }

        ~Patch()
        {
            if (m_entry != nullptr)
            {
                *m_entry = native;
            }
        }

        void leaveInstalled()
        {
            m_entry = nullptr;
        }

        Patch(const Patch&) = delete;
        Patch& operator=(const Patch&) = delete;

        const T native;

      private:
        T* m_entry;
    };

    template<typename Predicate> bool waitUntil(Predicate ready, std::chrono::steady_clock::duration timeout = kCheckpointTimeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        do
        {
            if (ready())
            {
                return true;
            }
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }

    template<typename T> const T* findStructure(const void* chain, VkStructureType type) noexcept
    {
        for (auto* entry = static_cast<const VkBaseInStructure*>(chain); entry != nullptr; entry = entry->pNext)
        {
            if (entry->sType == type)
            {
                return reinterpret_cast<const T*>(entry);
            }
        }
        return nullptr;
    }

    VkResult submitRejectedPresent(PFN_vkQueueSubmit2 submit, VkQueue queue, VkSemaphore semaphore, VkFence fence, VkResult rejection) noexcept
    {
        // A present rejected as out of date or surface lost still queues its wait and fence.
        VkSemaphoreSubmitInfo wait{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
        wait.semaphore = semaphore;
        wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkSubmitInfo2 rejected{ VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
        rejected.waitSemaphoreInfoCount = 1;
        rejected.pWaitSemaphoreInfos = &wait;
        const VkResult result = submit(queue, 1, &rejected, fence);
        return result == VK_SUCCESS ? rejection : result;
    }

    struct SubmitCall
    {
        VkQueue queue;
        std::vector<VkCommandBufferSubmitInfo> commandBuffers;
        std::vector<VkSemaphoreSubmitInfo> waits;
        std::vector<VkSemaphoreSubmitInfo> signals;
    };

    class PresentCheckpoint
    {
      public:
        enum class Completion
        {
            Native,
            OutOfDate
        };

        PresentCheckpoint(DeviceImpl& impl, Swapchain swapchain, Completion completion = Completion::Native)
            : m_swapchain(SwapchainImpl::of(swapchain).current.handle), m_completion(completion), m_windowThread(std::this_thread::get_id()),
              m_submit(impl.vkd.vkQueueSubmit2, submit), m_present(impl.vkd.vkQueuePresentKHR, present)
        {
            s_probe = this;
        }

        ~PresentCheckpoint()
        {
            s_probe = nullptr;
        }

        bool entered() const
        {
            return m_entered.load(std::memory_order_acquire);
        }

        void reach()
        {
            m_reached.store(true, std::memory_order_release);
        }

        bool waitForCheckpoint() const
        {
            return waitUntil([&] {
#if defined(_WIN32)
                // Service synchronous Win32 messages to this thread's windows while the other thread calls into WSI.
                MSG message{};
                PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
#endif
                return m_reached.load(std::memory_order_acquire);
            });
        }

        bool reachedInPresent = false;
        VkQueue presentedQueue = VK_NULL_HANDLE;
        std::vector<VkQueue> windowSubmits;

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL submit(VkQueue queue, uint32_t count, const VkSubmitInfo2* infos, VkFence fence) noexcept
        {
            auto& probe = *s_probe;
            if (probe.entered() && !probe.m_reached.load(std::memory_order_acquire) && std::this_thread::get_id() == probe.m_windowThread)
            {
                probe.windowSubmits.push_back(queue);
            }
            return probe.m_submit.native(queue, count, infos, fence);
        }

        static VKAPI_ATTR VkResult VKAPI_CALL present(VkQueue queue, const VkPresentInfoKHR* info) noexcept
        {
            auto& probe = *s_probe;
            const std::span swapchains(info->pSwapchains, info->swapchainCount);
            if (std::ranges::find(swapchains, probe.m_swapchain) != swapchains.end())
            {
                probe.presentedQueue = queue;
                probe.m_entered.store(true, std::memory_order_release);
                probe.reachedInPresent = probe.waitForCheckpoint();
                if (probe.m_completion == Completion::OutOfDate)
                {
                    // Finish the mock even on a timeout, without a Win32 call that could wait on the blocked window thread.
                    const auto* fence = findStructure<VkSwapchainPresentFenceInfoKHR>(info->pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR);
                    return submitRejectedPresent(probe.m_submit.native, queue, info->pWaitSemaphores[0], fence->pFences[0], VK_ERROR_OUT_OF_DATE_KHR);
                }
            }
            return probe.m_present.native(queue, info);
        }

        // The patch outlives the presenting thread, which is joined before restoring the dispatch entry.
        static inline PresentCheckpoint* s_probe = nullptr;
        VkSwapchainKHR m_swapchain;
        Completion m_completion;
        std::thread::id m_windowThread;
        Patch<PFN_vkQueueSubmit2> m_submit;
        Patch<PFN_vkQueuePresentKHR> m_present;
        std::atomic<bool> m_entered = false;
        std::atomic<bool> m_reached = false;
    };

    class BoundedUploadWait
    {
      public:
        explicit BoundedUploadWait(DeviceImpl& impl) : m_wait(impl.vkd.vkWaitSemaphores, wait), m_idle(impl.vkd.vkQueueWaitIdle, skipIdle)
        {
            s_probe = this;
        }

        ~BoundedUploadWait()
        {
            s_probe = nullptr;
        }

        size_t waits = 0;
        uint32_t semaphoreCount = 0;
        VkSemaphore semaphore = VK_NULL_HANDLE;
        uint64_t value = 0;

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL wait(VkDevice device, const VkSemaphoreWaitInfo* info, uint64_t timeout) noexcept
        {
            auto& probe = *s_probe;
            ++probe.waits;
            probe.semaphoreCount = info->semaphoreCount;
            if (info->semaphoreCount == 1)
            {
                probe.semaphore = info->pSemaphores[0];
                probe.value = info->pValues[0];
            }
            return probe.m_wait.native(device, info, std::min(timeout, kTestWaitNs));
        }

        static VKAPI_ATTR VkResult VKAPI_CALL skipIdle(VkQueue) noexcept
        {
            // A failed wait makes resource creation report an error and retain the upload objects for device teardown.
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }

        static inline thread_local BoundedUploadWait* s_probe = nullptr;
        Patch<PFN_vkWaitSemaphores> m_wait;
        Patch<PFN_vkQueueWaitIdle> m_idle;
    };

    class MessageCollection
    {
      public:
        explicit MessageCollection(DeviceImpl& impl, bool abortOnSyncHazard = false) : m_impl(impl), m_abortOnSyncHazard(abortOnSyncHazard)
        {
            // The regular messenger aborts on validation errors. Collect those errors for the test to inspect.
            VkDebugUtilsMessengerCreateInfoEXT info = vulkan::messengerInfo();
            info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
            info.pfnUserCallback = forward;
            info.pUserData = this;
            REQUIRE(m_impl.vki.vkCreateDebugUtilsMessengerEXT(m_impl.instance, &info, nullptr, &m_messenger) == VK_SUCCESS);
            m_impl.messenger.destroy(m_impl.vki, m_impl.instance);
            m_scope.emplace(
                [](MessageSeverity severity, std::string_view message, void* user) {
                    if (severity != MessageSeverity::Info)
                    {
                        auto& log = *static_cast<MessageCollection*>(user);
                        std::lock_guard lock(log.m_mutex);
                        log.m_messages.emplace_back(message);
                    }
                },
                this
            );
        }

        ~MessageCollection()
        {
            if (m_messenger == VK_NULL_HANDLE)
            {
                m_scope.reset();
                return;
            }
            m_impl.vki.vkDestroyDebugUtilsMessengerEXT(m_impl.instance, m_messenger, nullptr);
            m_scope.reset();
            if (const Result<void> restored = m_impl.messenger.create(m_impl.vki, m_impl.instance); !restored)
            {
                base::emitFatal(restored.error().message);
                std::terminate();
            }
        }

        void destroyWithMessages(TestDevice& test)
        {
            m_destroyInstance = std::exchange(m_impl.vki.vkDestroyInstance, destroyInstance);
            s_destroying = this;
            test.destroy();
            s_destroying = nullptr;
        }

        std::vector<std::string> take()
        {
            std::lock_guard lock(m_mutex);
            return std::exchange(m_messages, {});
        }

      private:
        static VKAPI_ATTR void VKAPI_CALL destroyInstance(VkInstance instance, const VkAllocationCallbacks* allocator) noexcept
        {
            MessageCollection& log = *s_destroying;
            log.m_impl.vki.vkDestroyInstance = log.m_destroyInstance;
            // Keep collecting through vkDestroyDevice. The messenger chained at instance creation forwards
            // vkDestroyInstance diagnostics to the same message callback after this explicit messenger is gone.
            log.m_impl.vki.vkDestroyDebugUtilsMessengerEXT(instance, std::exchange(log.m_messenger, VK_NULL_HANDLE), nullptr);
            log.m_destroyInstance(instance, allocator);
        }

        static VKAPI_ATTR VkBool32 VKAPI_CALL forward(
            VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void* user
        ) noexcept
        {
            std::string message = std::format("{}: {}", data->pMessageIdName ? data->pMessageIdName : "", data->pMessage ? data->pMessage : "");
            for (const auto& object : std::span(data->pObjects, data->objectCount))
            {
                if (object.objectType == VK_OBJECT_TYPE_IMAGE)
                {
                    message += std::format(" [VkImage {:#x}]", object.objectHandle);
                }
            }
            base::emitMessage(severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? MessageSeverity::Error : MessageSeverity::Warning, message);
            const auto& log = *static_cast<MessageCollection*>(user);
            const std::string_view id = data->pMessageIdName ? data->pMessageIdName : "";
            // PreCallValidate can skip dispatch. The missing-acquire diagnostic can come from PreCallRecord,
            // where the submit can still reach the driver after the test's host wait.
            const bool abort = log.m_abortOnSyncHazard && (id.starts_with("SYNC-HAZARD-") || id == kMissingAcquireDiagnostic);
            return abort ? VK_TRUE : VK_FALSE;
        }

        static inline thread_local MessageCollection* s_destroying = nullptr;
        DeviceImpl& m_impl;
        bool m_abortOnSyncHazard;
        VkDebugUtilsMessengerEXT m_messenger = VK_NULL_HANDLE;
        PFN_vkDestroyInstance m_destroyInstance = nullptr;
        std::mutex m_mutex;
        std::vector<std::string> m_messages;
        // Optional, so the destructor can remove the callback between the two messenger steps.
        std::optional<test::MessageScope> m_scope;
    };

    class SwapchainDestroyProbe
    {
      public:
        SwapchainDestroyProbe(DeviceImpl& impl, VkSwapchainKHR swapchain, VkSurfaceKHR surface)
            : m_swapchain(swapchain), m_surface(surface), m_destroySwapchain(impl.vkd.vkDestroySwapchainKHR, destroySwapchain),
              m_destroySurface(impl.vki.vkDestroySurfaceKHR, destroySurface)
        {
            s_probe = this;
        }

        ~SwapchainDestroyProbe()
        {
            s_probe = nullptr;
        }

        void keepThroughDeviceDestruction()
        {
            // The callbacks still forward to the original entries. The dispatch tables die with the device.
            m_destroySwapchain.leaveInstalled();
            m_destroySurface.leaveInstalled();
        }

        size_t swapchainDestroys = 0;
        size_t surfaceDestroys = 0;

      private:
        static VKAPI_ATTR void VKAPI_CALL destroySwapchain(VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks* allocator) noexcept
        {
            auto& probe = *s_probe;
            probe.swapchainDestroys += swapchain == probe.m_swapchain;
            probe.m_destroySwapchain.native(device, swapchain, allocator);
        }

        static VKAPI_ATTR void VKAPI_CALL destroySurface(VkInstance instance, VkSurfaceKHR surface, const VkAllocationCallbacks* allocator) noexcept
        {
            auto& probe = *s_probe;
            probe.surfaceDestroys += probe.m_surface == VK_NULL_HANDLE || surface == probe.m_surface;
            probe.m_destroySurface.native(instance, surface, allocator);
        }

        static inline thread_local SwapchainDestroyProbe* s_probe = nullptr;
        VkSwapchainKHR m_swapchain;
        VkSurfaceKHR m_surface;
        Patch<PFN_vkDestroySwapchainKHR> m_destroySwapchain;
        Patch<PFN_vkDestroySurfaceKHR> m_destroySurface;
    };

    struct RetirementProbe
    {
        explicit RetirementProbe(DeviceImpl& impl)
            : frame(impl.frames.semaphore()), counter(impl.vkd.vkGetSemaphoreCounterValue, queryCounter), fence(impl.vkd.vkGetFenceStatus, queryFence),
              wait(impl.vkd.vkWaitSemaphores, waitSemaphores)
        {
            s_probe = this;
        }

        ~RetirementProbe()
        {
            s_probe = nullptr;
        }

        bool framePending = false;
        VkResult frameQueryResult = VK_SUCCESS;
        size_t frameQueries = 0;
        VkFence presentPending = VK_NULL_HANDLE;
        size_t semaphoreWaits = 0;

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL queryCounter(VkDevice device, VkSemaphore semaphore, uint64_t* value) noexcept
        {
            auto& probe = *s_probe;
            if (semaphore == probe.frame)
            {
                ++probe.frameQueries;
                if (probe.frameQueryResult != VK_SUCCESS)
                {
                    return probe.frameQueryResult;
                }
                if (probe.framePending)
                {
                    *value = 0;
                    return VK_SUCCESS;
                }
            }
            return probe.counter.native(device, semaphore, value);
        }

        static VKAPI_ATTR VkResult VKAPI_CALL queryFence(VkDevice device, VkFence fence) noexcept
        {
            auto& probe = *s_probe;
            return fence == probe.presentPending ? VK_NOT_READY : probe.fence.native(device, fence);
        }

        static VKAPI_ATTR VkResult VKAPI_CALL waitSemaphores(VkDevice device, const VkSemaphoreWaitInfo* info, uint64_t timeout) noexcept
        {
            auto& probe = *s_probe;
            ++probe.semaphoreWaits;
            return probe.wait.native(device, info, timeout);
        }

        static inline thread_local RetirementProbe* s_probe = nullptr;
        VkSemaphore frame;
        Patch<PFN_vkGetSemaphoreCounterValue> counter;
        Patch<PFN_vkGetFenceStatus> fence;
        Patch<PFN_vkWaitSemaphores> wait;
    };

    class PresentFenceProbe
    {
      public:
        PresentFenceProbe(DeviceImpl& impl, VkFence fence) : m_fence(fence), m_status(impl.vkd.vkGetFenceStatus, status), m_wait(impl.vkd.vkWaitForFences, wait)
        {
            s_probe = this;
        }

        ~PresentFenceProbe()
        {
            s_probe = nullptr;
        }

        bool pending = true;
        bool completeOnWait = false;
        uint64_t longestWait = 0;

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL status(VkDevice device, VkFence fence) noexcept
        {
            const auto& probe = *s_probe;
            return fence == probe.m_fence ? (probe.pending ? VK_NOT_READY : VK_SUCCESS) : probe.m_status.native(device, fence);
        }

        static VKAPI_ATTR VkResult VKAPI_CALL wait(VkDevice device, uint32_t count, const VkFence* fences, VkBool32 waitAll, uint64_t timeout) noexcept
        {
            auto& probe = *s_probe;
            if (count != 1 || fences[0] != probe.m_fence)
            {
                return probe.m_wait.native(device, count, fences, waitAll, timeout);
            }
            probe.longestWait = std::max(probe.longestWait, timeout);
            if (probe.completeOnWait && timeout != 0)
            {
                probe.pending = false;
            }
            if (!probe.pending)
            {
                return VK_SUCCESS;
            }
            std::this_thread::sleep_for(std::chrono::nanoseconds(std::min(timeout, kTestWaitNs)));
            return VK_TIMEOUT;
        }

        static inline thread_local PresentFenceProbe* s_probe = nullptr;
        VkFence m_fence;
        Patch<PFN_vkGetFenceStatus> m_status;
        Patch<PFN_vkWaitForFences> m_wait;
    };

    class StripAcquireStage
    {
      public:
        StripAcquireStage(DeviceImpl& impl, CommandList list, VkImage image) : m_image(image), m_patch(impl.vkd.vkCmdPipelineBarrier2, pipelineBarrier)
        {
            // A shadow command buffer in the same frame pool records just the first access to the image.
            VkCommandBufferAllocateInfo allocate{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            allocate.commandPool = CommandListImpl::of(list).native.pool;
            allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocate.commandBufferCount = 1;
            REQUIRE(impl.vkd.vkAllocateCommandBuffers(impl.device, &allocate, &commands) == VK_SUCCESS);
            VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            REQUIRE(impl.vkd.vkBeginCommandBuffer(commands, &begin) == VK_SUCCESS);
            s_patch = this;
        }

        ~StripAcquireStage()
        {
            s_patch = nullptr;
        }

        size_t stripped = 0;
        VkCommandBuffer commands = VK_NULL_HANDLE;

      private:
        static VKAPI_ATTR void VKAPI_CALL pipelineBarrier(VkCommandBuffer commands, const VkDependencyInfo* info) noexcept
        {
            auto& patch = *s_patch;
            patch.m_patch.native(commands, info);
            for (auto barrier : std::span(info->pImageMemoryBarriers, info->imageMemoryBarrierCount))
            {
                if (barrier.image == patch.m_image && barrier.oldLayout == VK_IMAGE_LAYOUT_UNDEFINED &&
                    (barrier.srcStageMask & VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT) != 0)
                {
                    barrier.srcStageMask &= ~VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
                    VkDependencyInfo dependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
                    dependency.imageMemoryBarrierCount = 1;
                    dependency.pImageMemoryBarriers = &barrier;
                    patch.m_patch.native(patch.commands, &dependency);
                    ++patch.stripped;
                }
            }
        }

        static inline thread_local StripAcquireStage* s_patch = nullptr;
        VkImage m_image;
        Patch<PFN_vkCmdPipelineBarrier2> m_patch;
    };

    class ImageBarrierProbe
    {
      public:
        ImageBarrierProbe(DeviceImpl& impl, VkImage image) : m_image(image), m_patch(impl.vkd.vkCmdPipelineBarrier2, pipelineBarrier)
        {
            s_probe = this;
        }

        ~ImageBarrierProbe()
        {
            s_probe = nullptr;
        }

        std::vector<VkPipelineStageFlags2> sourceStages;

      private:
        static VKAPI_ATTR void VKAPI_CALL pipelineBarrier(VkCommandBuffer commands, const VkDependencyInfo* info) noexcept
        {
            auto& probe = *s_probe;
            for (const auto& barrier : std::span(info->pImageMemoryBarriers, info->imageMemoryBarrierCount))
            {
                if (barrier.image == probe.m_image)
                {
                    probe.sourceStages.push_back(barrier.srcStageMask);
                }
            }
            probe.m_patch.native(commands, info);
        }

        static inline thread_local ImageBarrierProbe* s_probe = nullptr;
        VkImage m_image;
        Patch<PFN_vkCmdPipelineBarrier2> m_patch;
    };

    template<typename T> T* findStructure(void* chain, VkStructureType type) noexcept
    {
        for (auto* entry = static_cast<VkBaseOutStructure*>(chain); entry != nullptr; entry = entry->pNext)
        {
            if (entry->sType == type)
            {
                return reinterpret_cast<T*>(entry);
            }
        }
        return nullptr;
    }

    PfnCreatePlatformSurface& platformSurfaceEntry(DeviceImpl& impl)
    {
#if defined(__ANDROID__)
        return impl.vki.vkCreateAndroidSurfaceKHR;
#else
        return impl.vki.vkCreateWin32SurfaceKHR;
#endif
    }

    struct SurfaceProbe
    {
        explicit SurfaceProbe(DeviceImpl& impl)
            : device(DeviceImpl::wrap(&impl)), capabilities(impl.vki.vkGetPhysicalDeviceSurfaceCapabilities2KHR, queryCapabilities),
              support(impl.vki.vkGetPhysicalDeviceSurfaceSupportKHR, querySupport), formats(impl.vki.vkGetPhysicalDeviceSurfaceFormatsKHR, queryFormats),
              createPlatformSurface(platformSurfaceEntry(impl), createSurface), create(impl.vkd.vkCreateSwapchainKHR, createSwapchain),
              images(impl.vkd.vkGetSwapchainImagesKHR, queryImages)
        {
            s_probe = this;
        }

        ~SurfaceProbe()
        {
            s_probe = nullptr;
        }

        bool supportsQueue = true;
        bool supportsPresentId = true;
        bool supportsPresentWait = true;
        std::optional<VkFormat> onlyFormat; // the surface lists this format alone, in the sRGB color space
        std::optional<VkExtent2D> extent;
        std::optional<uint32_t> minImages;
        std::optional<uint32_t> maxImages;
        std::optional<std::pair<VkExtent2D, VkExtent2D>> scaledBounds;
        bool failCreate = false;
        VkResult createFailure = VK_ERROR_INITIALIZATION_FAILED; // failCreate's result
        bool inflateImageCapacity = false;
        uint32_t reportedMinImages = 0;
        uint32_t observedMinImages = 0;
        uint32_t actualImages = 0;
        size_t surfaceCreateCalls = 0;
        size_t createCalls = 0;
        uint64_t nativeCreateCallsAtSurfaceCreate = 0;
        uint64_t nativeCreateCallsAtImageQuery = 0;
        size_t capabilityQueries = 0;
        VkSwapchainKHR oldSwapchain = VK_NULL_HANDLE;
        VkSurfaceKHR deadSurface = VK_NULL_HANDLE;
        size_t deadSurfaceQueries = 0;
        VkExtent2D imageExtent = {};
        VkExtent2D minImageExtent = {};
        VkExtent2D maxImageExtent = {};
        VkFormat imageFormat = VK_FORMAT_UNDEFINED;
        VkColorSpaceKHR imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
        std::optional<VkPresentScalingFlagsKHR> scalingBehavior;
        std::optional<VkSurfaceTransformFlagBitsKHR> currentTransform;
        std::optional<VkSurfaceTransformFlagsKHR> supportedTransforms;
        std::optional<VkCompositeAlphaFlagsKHR> supportedCompositeAlpha;
        VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_FLAG_BITS_MAX_ENUM_KHR;
        VkSurfaceTransformFlagBitsKHR preTransform = VK_SURFACE_TRANSFORM_FLAG_BITS_MAX_ENUM_KHR;

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL
        queryCapabilities(VkPhysicalDevice physical, const VkPhysicalDeviceSurfaceInfo2KHR* info, VkSurfaceCapabilities2KHR* output) noexcept
        {
            auto& probe = *s_probe;
            ++probe.capabilityQueries;
            if (probe.surfaceCreateCalls == 0 && probe.deadSurface != VK_NULL_HANDLE && info->surface == probe.deadSurface)
            {
                // Refuse the stale binding at its first WSI query, before native creation could receive its oldSwapchain.
                ++probe.deadSurfaceQueries;
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            const VkResult result = probe.capabilities.native(physical, info, output);
            if (result != VK_SUCCESS)
            {
                return result;
            }
            if (!probe.supportsPresentId)
            {
                if (auto* id = findStructure<VkSurfaceCapabilitiesPresentId2KHR>(output->pNext, VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR))
                {
                    id->presentId2Supported = VK_FALSE;
                }
            }
            if (!probe.supportsPresentWait)
            {
                if (auto* wait = findStructure<VkSurfaceCapabilitiesPresentWait2KHR>(output->pNext, VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR))
                {
                    wait->presentWait2Supported = VK_FALSE;
                }
            }
            auto& caps = output->surfaceCapabilities;
            probe.minImageExtent = caps.minImageExtent;
            probe.maxImageExtent = caps.maxImageExtent;
            if (probe.currentTransform)
            {
                caps.currentTransform = *probe.currentTransform;
            }
            if (probe.supportedTransforms)
            {
                caps.supportedTransforms = *probe.supportedTransforms;
            }
            if (probe.supportedCompositeAlpha)
            {
                caps.supportedCompositeAlpha = *probe.supportedCompositeAlpha;
            }
            if (probe.minImages)
            {
                caps.minImageCount = std::max(caps.minImageCount, *probe.minImages);
            }
            if (probe.maxImages)
            {
                caps.maxImageCount = *probe.maxImages;
            }
            if (probe.extent)
            {
                caps.currentExtent = *probe.extent;
            }
            if (probe.scaledBounds)
            {
                if (auto* scaling =
                        findStructure<VkSurfacePresentScalingCapabilitiesKHR>(output->pNext, VK_STRUCTURE_TYPE_SURFACE_PRESENT_SCALING_CAPABILITIES_KHR))
                {
                    scaling->supportedPresentScaling |= VK_PRESENT_SCALING_STRETCH_BIT_KHR;
                    scaling->minScaledImageExtent = probe.scaledBounds->first;
                    scaling->maxScaledImageExtent = probe.scaledBounds->second;
                }
            }
            probe.reportedMinImages = caps.minImageCount;
            return result;
        }

        static VKAPI_ATTR VkResult VKAPI_CALL querySupport(VkPhysicalDevice physical, uint32_t family, VkSurfaceKHR surface, VkBool32* output) noexcept
        {
            if (!s_probe->supportsQueue)
            {
                *output = VK_FALSE;
                return VK_SUCCESS;
            }
            return s_probe->support.native(physical, family, surface, output);
        }

        static VKAPI_ATTR VkResult VKAPI_CALL
        queryFormats(VkPhysicalDevice physical, VkSurfaceKHR surface, uint32_t* count, VkSurfaceFormatKHR* output) noexcept
        {
            auto& probe = *s_probe;
            if (!probe.onlyFormat)
            {
                return probe.formats.native(physical, surface, count, output);
            }
            if (output != nullptr)
            {
                if (*count == 0)
                {
                    return VK_INCOMPLETE;
                }
                *output = { *probe.onlyFormat, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
            }
            *count = 1;
            return VK_SUCCESS;
        }

        static VKAPI_ATTR VkResult VKAPI_CALL
        createSurface(VkInstance instance, const PlatformSurfaceCreateInfo* info, const VkAllocationCallbacks* allocator, VkSurfaceKHR* output) noexcept
        {
            auto& probe = *s_probe;
            ++probe.surfaceCreateCalls;
            probe.nativeCreateCallsAtSurfaceCreate = probe.device.counters().nativeCreateCalls;
            return probe.createPlatformSurface.native(instance, info, allocator, output);
        }

        static VKAPI_ATTR VkResult VKAPI_CALL
        createSwapchain(VkDevice device, const VkSwapchainCreateInfoKHR* info, const VkAllocationCallbacks* allocator, VkSwapchainKHR* output) noexcept
        {
            auto& probe = *s_probe;
            ++probe.createCalls;
            probe.observedMinImages = info->minImageCount;
            probe.oldSwapchain = info->oldSwapchain;
            probe.imageExtent = info->imageExtent;
            probe.imageFormat = info->imageFormat;
            probe.imageColorSpace = info->imageColorSpace;
            probe.presentMode = info->presentMode;
            probe.preTransform = info->preTransform;
            probe.compositeAlpha = info->compositeAlpha;
            const auto* scaling =
                findStructure<VkSwapchainPresentScalingCreateInfoKHR>(info->pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_SCALING_CREATE_INFO_KHR);
            probe.scalingBehavior = scaling != nullptr ? std::optional{ scaling->scalingBehavior } : std::nullopt;
            if (probe.deadSurface != VK_NULL_HANDLE && (probe.surfaceCreateCalls == 0 || info->oldSwapchain != VK_NULL_HANDLE))
            {
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            return probe.failCreate ? probe.createFailure : probe.create.native(device, info, allocator, output);
        }

        static VKAPI_ATTR VkResult VKAPI_CALL queryImages(VkDevice device, VkSwapchainKHR swapchain, uint32_t* count, VkImage* output) noexcept
        {
            auto& probe = *s_probe;
            // Image views and acquire command buffers are created after the image queries.
            probe.nativeCreateCallsAtImageQuery = probe.device.counters().nativeCreateCalls;
            const VkResult result = probe.images.native(device, swapchain, count, output);
            if (result == VK_SUCCESS)
            {
                if (output != nullptr)
                {
                    probe.actualImages = *count;
                }
                else if (probe.inflateImageCapacity)
                {
                    ++*count;
                }
            }
            return result;
        }

        static inline thread_local SurfaceProbe* s_probe = nullptr;
        const Device device;
        Patch<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR> capabilities;
        Patch<PFN_vkGetPhysicalDeviceSurfaceSupportKHR> support;
        Patch<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR> formats;
        Patch<PfnCreatePlatformSurface> createPlatformSurface;
        Patch<PFN_vkCreateSwapchainKHR> create;
        Patch<PFN_vkGetSwapchainImagesKHR> images;
    };

    struct AcquireProbe
    {
        explicit AcquireProbe(DeviceImpl& impl)
            : m_impl(impl), acquire(impl.vkd.vkAcquireNextImageKHR, nextImage), wait(impl.vkd.vkWaitForPresent2KHR, waitForPresent)
        {
            s_probe = this;
        }

        ~AcquireProbe()
        {
            recordHostWait();
            for (VkFence fence : m_hostWaitFences)
            {
                if (fence != VK_NULL_HANDLE)
                {
                    m_impl.vkd.vkDestroyFence(m_impl.device, fence, nullptr);
                }
            }
            s_probe = nullptr;
        }

        void waitOnNextAcquire()
        {
            if (m_hostWaitFences[0] == VK_NULL_HANDLE)
            {
                constexpr std::array labels{ "test.swapchain.acquireHostWait", "test.swapchain.unsignaledFence" };
                const VkFenceCreateInfo info{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
                for (size_t i = 0; i < m_hostWaitFences.size(); ++i)
                {
                    REQUIRE(m_impl.vkd.vkCreateFence(m_impl.device, &info, nullptr, &m_hostWaitFences[i]) == VK_SUCCESS);
                    vulkan::setName(m_impl.vki, m_impl.device, VK_OBJECT_TYPE_FENCE, reinterpret_cast<uint64_t>(m_hostWaitFences[i]), labels[i]);
                }
            }
            if (m_hostWaitPending)
            {
                recordHostWait();
                REQUIRE(m_impl.vkd.vkResetFences(m_impl.device, 1, m_hostWaitFences.data()) == VK_SUCCESS);
            }
            m_waitOnNextAcquire = true;
        }

        std::optional<VkResult> acquireResult;
        bool reportSuboptimal = false; // A native acquire's success becomes VK_SUBOPTIMAL_KHR.
        std::optional<VkResult> waitResult;
        VkSwapchainKHR waitResultSwapchain = VK_NULL_HANDLE;
        std::chrono::milliseconds waitDelay = 0ms;
        size_t acquireCalls = 0;
        size_t waitCalls = 0;
        uint64_t acquireTimeout = 0;
        uint64_t waitTimeout = 0;
        uint64_t waitedId = 0;
        VkSemaphore acquireSemaphore = VK_NULL_HANDLE;

      private:
        void recordHostWait() noexcept
        {
            if (std::exchange(m_hostWaitPending, false))
            {
                // Make completion visible to the layer before resetting or destroying the acquire fence.
                vulkan::requireSuccess(
                    m_impl.vkd.vkWaitForFences(m_impl.device, 1, m_hostWaitFences.data(), VK_TRUE, UINT64_MAX), "vkWaitForFences for test acquire cleanup"
                );
            }
        }

        static VKAPI_ATTR VkResult VKAPI_CALL
        nextImage(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index) noexcept
        {
            auto& probe = *s_probe;
            ++probe.acquireCalls;
            probe.acquireTimeout = timeout;
            probe.acquireSemaphore = semaphore;
            if (!probe.acquireResult)
            {
                const bool hostWait = std::exchange(probe.m_waitOnNextAcquire, false);
                const VkResult result = probe.acquire.native(device, swapchain, timeout, semaphore, hostWait ? probe.m_hostWaitFences[0] : fence, index);
                if (hostWait && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR))
                {
                    probe.m_hostWaitPending = true;
                    // The acquire fence is the only fence that can signal. SyncVal 1.4.363 does not record which
                    // fence completed in a multi-fence wait-any, so the negative submit still tests its queue dependency.
                    vulkan::requireSuccess(
                        probe.m_impl.vkd.vkWaitForFences(device, 2, probe.m_hostWaitFences.data(), VK_FALSE, UINT64_MAX), "vkWaitForFences for test acquire"
                    );
                }
                return probe.reportSuboptimal && result == VK_SUCCESS ? VK_SUBOPTIMAL_KHR : result;
            }
            if (*probe.acquireResult == VK_TIMEOUT)
            {
                std::this_thread::sleep_for(std::chrono::nanoseconds(timeout));
            }
            return *probe.acquireResult;
        }

        static VKAPI_ATTR VkResult VKAPI_CALL waitForPresent(VkDevice device, VkSwapchainKHR swapchain, const VkPresentWait2InfoKHR* info) noexcept
        {
            auto& probe = *s_probe;
            ++probe.waitCalls;
            probe.waitTimeout = info->timeout;
            probe.waitedId = info->presentId;
            if (probe.waitResult && (probe.waitResultSwapchain == VK_NULL_HANDLE || swapchain == probe.waitResultSwapchain))
            {
                return *probe.waitResult;
            }
            if (probe.waitDelay == 0ms)
            {
                return probe.wait.native(device, swapchain, info);
            }
            std::this_thread::sleep_for(probe.waitDelay);
            return VK_SUCCESS;
        }

        static inline thread_local AcquireProbe* s_probe = nullptr;
        DeviceImpl& m_impl;
        std::array<VkFence, 2> m_hostWaitFences{};
        bool m_waitOnNextAcquire = false;
        bool m_hostWaitPending = false;
        Patch<PFN_vkAcquireNextImageKHR> acquire;
        Patch<PFN_vkWaitForPresent2KHR> wait;
    };

    struct PresentCall
    {
        VkSwapchainKHR swapchain = VK_NULL_HANDLE;
        VkSemaphore semaphore = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        uint64_t id = 0;
        VkQueue queue = VK_NULL_HANDLE;
    };

    struct PresentProbe
    {
        explicit PresentProbe(DeviceImpl& impl)
            : waitIdle(impl.vkd.vkQueueWaitIdle), submit(impl.vkd.vkQueueSubmit2, submitWork), present(impl.vkd.vkQueuePresentKHR, presentImage)
        {
            s_probe = this;
        }

        ~PresentProbe()
        {
            s_probe = nullptr;
        }

        std::vector<SubmitCall> submits;
        std::vector<PresentCall> presents;
        size_t nativeSubmits = 0;
        size_t nativePresents = 0;
        std::optional<VkResult> rejectResult;
        bool reportSuboptimal = false; // A native present's success becomes VK_SUBOPTIMAL_KHR.
        VkSemaphore deferHandoffForAcquire = VK_NULL_HANDLE;
        VkCommandBuffer unorderedGraphics = VK_NULL_HANDLE;
        std::optional<VkResult> unorderedSubmit;

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL submitWork(VkQueue queue, uint32_t count, const VkSubmitInfo2* infos, VkFence fence) noexcept
        {
            auto& probe = *s_probe;
            ++probe.nativeSubmits;
            for (const auto& info : std::span(infos, count))
            {
                const std::span waits(info.pWaitSemaphoreInfos, info.waitSemaphoreInfoCount);
                const std::span signals(info.pSignalSemaphoreInfos, info.signalSemaphoreInfoCount);
                const std::span buffers(info.pCommandBufferInfos, info.commandBufferInfoCount);
                probe.submits.push_back({ queue, { buffers.begin(), buffers.end() }, { waits.begin(), waits.end() }, { signals.begin(), signals.end() } });
            }
            if (probe.unorderedGraphics != VK_NULL_HANDLE)
            {
                VkCommandBufferSubmitInfo buffer{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO };
                buffer.commandBuffer = std::exchange(probe.unorderedGraphics, VK_NULL_HANDLE);
                VkSubmitInfo2 trial{ VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
                trial.commandBufferInfoCount = 1;
                trial.pCommandBufferInfos = &buffer;
                const VkResult attempted = probe.submit.native(queue, 1, &trial, VK_NULL_HANDLE);
                probe.unorderedSubmit = attempted;
                if (attempted == VK_SUCCESS)
                {
                    // The shadow buffer performed the first layout transition. Let it finish before the real clear list.
                    if (const VkResult idle = probe.waitIdle(queue); idle != VK_SUCCESS)
                    {
                        return idle;
                    }
                }
                else if (attempted != VK_ERROR_VALIDATION_FAILED_EXT)
                {
                    return attempted;
                }
            }
            else if (probe.m_deferredHandoff)
            {
                const SubmitCall& handoff = probe.submits[*std::exchange(probe.m_deferredHandoff, std::nullopt)];
                std::vector<VkSubmitInfo2> unprotected(infos, infos + count);
                VkSubmitInfo2& first = unprotected.front();
                const auto callerWaits = std::span(first.pWaitSemaphoreInfos, first.waitSemaphoreInfoCount);
                std::vector<VkSemaphoreSubmitInfo> waits(callerWaits.begin(), callerWaits.end());
                std::erase_if(waits, [&](const auto& wait) { return wait.semaphore == handoff.signals[0].semaphore; });
                first.waitSemaphoreInfoCount = static_cast<uint32_t>(waits.size());
                first.pWaitSemaphoreInfos = waits.data();
                // Keep the caller's signals so an accepted submit joins the frame and completes its fence as usual.
                const VkResult attempted = probe.submit.native(queue, count, unprotected.data(), fence);
                probe.unorderedSubmit = attempted;
                if (attempted != VK_SUCCESS && attempted != VK_ERROR_VALIDATION_FAILED_EXT)
                {
                    return attempted;
                }

                // Restore the deferred acquire wait and timeline signal before returning or retrying the submit.
                // This seam runs on a repeat acquire, whose prerecorded buffer is execution-only.
                VkSubmitInfo2 restore{ VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
                restore.waitSemaphoreInfoCount = static_cast<uint32_t>(handoff.waits.size());
                restore.pWaitSemaphoreInfos = handoff.waits.data();
                restore.commandBufferInfoCount = static_cast<uint32_t>(handoff.commandBuffers.size());
                restore.pCommandBufferInfos = handoff.commandBuffers.data();
                restore.signalSemaphoreInfoCount = static_cast<uint32_t>(handoff.signals.size());
                restore.pSignalSemaphoreInfos = handoff.signals.data();
                const VkResult restored = probe.submit.native(handoff.queue, 1, &restore, VK_NULL_HANDLE);
                if (restored != VK_SUCCESS || attempted == VK_SUCCESS)
                {
                    return restored;
                }
                // PreCallValidate skipped the trial. Replay the original batch with its handoff wait.
            }
            else if (
                probe.deferHandoffForAcquire != VK_NULL_HANDLE && count == 1 && infos[0].waitSemaphoreInfoCount == 1 &&
                infos[0].pWaitSemaphoreInfos[0].semaphore == probe.deferHandoffForAcquire && infos[0].signalSemaphoreInfoCount == 1
            )
            {
                probe.m_deferredHandoff = probe.submits.size() - 1;
                probe.deferHandoffForAcquire = VK_NULL_HANDLE;
                return VK_SUCCESS;
            }
            return probe.submit.native(queue, count, infos, fence);
        }

        static VKAPI_ATTR VkResult VKAPI_CALL presentImage(VkQueue queue, const VkPresentInfoKHR* info) noexcept
        {
            auto& probe = *s_probe;
            const auto* id = findStructure<VkPresentId2KHR>(info->pNext, VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR);
            const auto* fence = findStructure<VkSwapchainPresentFenceInfoKHR>(info->pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR);
            const PresentCall call{ info->pSwapchains[0],
                                    info->pWaitSemaphores[0],
                                    fence != nullptr ? fence->pFences[0] : VK_NULL_HANDLE,
                                    id != nullptr ? id->pPresentIds[0] : 0,
                                    queue };
            probe.presents.push_back(call);
            if (!probe.rejectResult)
            {
                ++probe.nativePresents;
                const VkResult presented = probe.present.native(queue, info);
                return presented == VK_SUCCESS && probe.reportSuboptimal ? VK_SUBOPTIMAL_KHR : presented;
            }
            return submitRejectedPresent(probe.submit.native, queue, call.semaphore, call.fence, *probe.rejectResult);
        }

        static inline thread_local PresentProbe* s_probe = nullptr;
        std::optional<size_t> m_deferredHandoff;
        const PFN_vkQueueWaitIdle waitIdle;
        Patch<PFN_vkQueueSubmit2> submit;
        Patch<PFN_vkQueuePresentKHR> present;
    };

    SwapchainDesc describe(uint32_t latency = 2, uint32_t surface = 0)
    {
        return { .nativeSurface = test::surface(surface), .format = kSdrFormat, .maxLatency = latency, .label = "test.vulkan.swapchain" };
    }

    Swapchain makeSwapchain(Device device, const SwapchainDesc& desc)
    {
        const Result<Swapchain> created = device.createSwapchain(desc);
        INFO((created ? "ok" : created.error().message));
        REQUIRE(created.has_value());
        return *created;
    }

    void checkUnsupported(Device device, const SwapchainDesc& desc, std::string_view piece)
    {
        const Result<Swapchain> result = device.createSwapchain(desc);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().category == ErrorCategory::Unsupported);
        CHECK(result.error().message.find(piece) != std::string_view::npos);
    }

    void recordClear(CommandList list, Texture image, Stage presentSource, Layout initialLayout)
    {
        const TextureBarrier begin{ .texture = image,
                                    .dstStage = Stage::ColorAttachment,
                                    .dstAccess = Access::ColorAttachmentWrite,
                                    .oldLayout = initialLayout,
                                    .newLayout = Layout::ColorAttachment };
        list.barrier({}, {}, { &begin, 1 });
        const ColorAttachment color{ .texture = image, .load = LoadOp::Clear, .clear = { 0.25f, 0.5f, 0.75f, 1.0f } };
        list.beginRenderPass({ .colors = { &color, 1 }, .area = { 0, 0, 1, 1 } });
        list.endRenderPass();
        const TextureBarrier end{ .texture = image,
                                  .srcStage = presentSource,
                                  .srcAccess = Access::ColorAttachmentWrite,
                                  .oldLayout = Layout::ColorAttachment,
                                  .newLayout = Layout::Present };
        list.barrier({}, {}, { &end, 1 });
        list.end();
    }

    void submitClear(
        Device device,
        Texture image,
        Stage presentSource = Stage::ColorAttachment,
        Layout initialLayout = Layout::Undefined,
        std::span<const FenceValue> wait = {}
    )
    {
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.swapchain.clear");
        recordClear(list, image, presentSource, initialLayout);
        device.queue(QueueType::Graphics).submit({ &list, 1 }, wait);
    }

    void presentInFrame(Device device, Swapchain swapchain, bool clearImage = true)
    {
        const Texture image = swapchain.acquire();
        REQUIRE(image.bits != 0);
        if (clearImage)
        {
            submitClear(device, image);
        }
        device.queue(QueueType::Graphics).present(swapchain);
    }

    void presentFrame(Device device, Swapchain swapchain, bool clearImage = true)
    {
        const Frame frame(device);
        presentInFrame(device, swapchain, clearImage);
    }

    void checkAcquireBarriers(Device device, Swapchain swapchain, PresentProbe& probe, bool clearImage)
    {
        const SwapchainImpl& state = SwapchainImpl::of(swapchain);
        const VkCommandBuffer executionBarrier = DeviceImpl::of(device).presentation.acquireBarrier;
        std::vector<bool> seen(state.current.images.size());
        bool sawFirst = false;
        bool sawRepeat = false;
        // The presentation engine chooses the order and can hold an image back while the display or compositor uses it.
        for (size_t frame = 0; frame < 16 * seen.size() && (!sawFirst || !sawRepeat); ++frame)
        {
            const size_t firstSubmit = probe.submits.size();
            presentFrame(device, swapchain, clearImage);
            const uint32_t index = state.imageIndex;
            CAPTURE(frame, index);
            REQUIRE(index < seen.size());
            const bool firstAcquire = !seen[index];
            REQUIRE(probe.submits.size() == firstSubmit + (clearImage ? 3u : 2u));
            const SubmitCall& consumed = probe.submits[firstSubmit];
            REQUIRE(consumed.commandBuffers.size() == 1 + static_cast<size_t>(clearImage));
            REQUIRE(consumed.waits.size() == 1);
            CHECK(consumed.waits[0].stageMask == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
            CHECK(consumed.commandBuffers[0].commandBuffer == (firstAcquire ? state.current.acquireBuffers[index] : executionBarrier));
            if (firstAcquire)
            {
                seen[index] = true;
                sawFirst = true;
            }
            else
            {
                sawRepeat = true;
            }
        }
        CHECK(sawFirst);
        CHECK(sawRepeat);
    }

    void checkNullAcquire(Device device, Swapchain swapchain)
    {
        const Frame frame(device);
        CHECK(swapchain.acquire().bits == 0);
    }

#if defined(_WIN32)
    struct WindowSize
    {
        explicit WindowSize(void* surface) : window(static_cast<HWND>(surface))
        {
            REQUIRE(GetWindowRect(window, &original) != FALSE);
        }

        ~WindowSize()
        {
            SetWindowPos(window, nullptr, 0, 0, original.right - original.left, original.bottom - original.top, flags);
        }

        void grow() const
        {
            REQUIRE(SetWindowPos(window, nullptr, 0, 0, original.right - original.left + 32, original.bottom - original.top + 32, flags) != FALSE);
        }

        Extent2D clientExtent() const
        {
            RECT client = {};
            REQUIRE(GetClientRect(window, &client) != FALSE);
            return { static_cast<uint32_t>(client.right - client.left), static_cast<uint32_t>(client.bottom - client.top) };
        }

        static constexpr UINT flags = SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER;
        HWND window;
        RECT original = {};
    };

    struct OwnedWindow
    {
        OwnedWindow()
        {
            RECT frame{ 0, 0, static_cast<LONG>(kSurfaceExtent.width), static_cast<LONG>(kSurfaceExtent.height) };
            REQUIRE(AdjustWindowRectEx(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0) != FALSE);

            WNDCLASSEXW windowClass = {};
            windowClass.cbSize = static_cast<UINT>(sizeof(windowClass));
            windowClass.lpfnWndProc = DefWindowProcW;
            windowClass.hInstance = m_instance;
            windowClass.lpszClassName = kClassName;
            REQUIRE(RegisterClassExW(&windowClass) != 0);
            handle = CreateWindowExW(
                0,
                kClassName,
                L"RojoRHI test surface",
                WS_OVERLAPPEDWINDOW,
                CW_USEDEFAULT,
                CW_USEDEFAULT,
                frame.right - frame.left,
                frame.bottom - frame.top,
                nullptr,
                nullptr,
                m_instance,
                nullptr
            );
            if (handle == nullptr)
            {
                const DWORD error = GetLastError();
                UnregisterClassW(kClassName, m_instance);
                FAIL("CreateWindowExW for the Vulkan teardown test failed with error " << error);
            }
        }

        ~OwnedWindow()
        {
            if (handle != nullptr)
            {
                DestroyWindow(handle);
            }
            UnregisterClassW(kClassName, m_instance);
        }

        OwnedWindow(const OwnedWindow&) = delete;
        OwnedWindow& operator=(const OwnedWindow&) = delete;

        void destroy()
        {
            REQUIRE(DestroyWindow(handle) != FALSE);
            handle = nullptr;
        }

        HWND handle = nullptr;

      private:
        static constexpr const wchar_t* kClassName = L"RojoRHIVulkanTeardownTestSurface";
        const HINSTANCE m_instance = GetModuleHandleW(nullptr);
    };
#else
    // A window's size is its buffers' geometry, which the surface reports as its current extent.
    struct WindowSize
    {
        explicit WindowSize(void* surface) : window(static_cast<ANativeWindow*>(surface))
        {
        }

        ~WindowSize()
        {
            ANativeWindow_setBuffersGeometry(window, kSurfaceExtent.width, kSurfaceExtent.height, 0);
        }

        void grow() const
        {
            REQUIRE(ANativeWindow_setBuffersGeometry(window, kSurfaceExtent.width + 32, kSurfaceExtent.height + 32, 0) == 0);
        }

        // Of a grown window.
        Extent2D clientExtent() const
        {
            return { kSurfaceExtent.width + 32, kSurfaceExtent.height + 32 };
        }

        ANativeWindow* window;
    };

    // A window of the case's own. destroy takes its consumer away, which loses a surface on it.
    struct OwnedWindow
    {
        void destroy()
        {
            reader.loseConsumer();
            handle = nullptr;
        }

        test::ReaderWindow reader;
        ANativeWindow* handle = reader.window();
    };
#endif
} // namespace

TEST_CASE("Vulkan refuses presentation without VK_KHR_surface", "[vulkan]")
{
    OwnedWindow window;
    TestDevice test(Presentation::Optional);
    const Patch missing(test.impl.surfaceExtensions.surface, false);
    checkUnsupported(test.device, { .nativeSurface = window.handle }, VK_KHR_SURFACE_EXTENSION_NAME);
}

TEST_CASE("Vulkan refuses presentation without its platform's surface extension", "[vulkan]")
{
    OwnedWindow window;
    TestDevice test(Presentation::Optional);
    const Patch missing(test.impl.surfaceExtensions.platformSurface, false);
    checkUnsupported(test.device, { .nativeSurface = window.handle }, ROJORHI_VULKAN_PLATFORM_SURFACE_EXTENSION);
}

TEST_CASE("Vulkan refuses presentation without VK_KHR_swapchain", "[vulkan]")
{
    OwnedWindow window;
    TestDevice test(Presentation::Optional);
    const Patch missing(test.impl.swapchainExtensions.swapchain, false);
    checkUnsupported(test.device, { .nativeSurface = window.handle }, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
}

TEST_CASE("Vulkan refuses presentation without VK_KHR_present_id2", "[vulkan]")
{
    OwnedWindow window;
    TestDevice test(Presentation::Optional);
    const Patch missing(test.impl.swapchainExtensions.presentId2, false);
    checkUnsupported(test.device, { .nativeSurface = window.handle }, VK_KHR_PRESENT_ID_2_EXTENSION_NAME);
}

TEST_CASE("Vulkan refuses presentation without VK_KHR_present_wait2", "[vulkan]")
{
    OwnedWindow window;
    TestDevice test(Presentation::Optional);
    const Patch missing(test.impl.swapchainExtensions.presentWait2, false);
    checkUnsupported(test.device, { .nativeSurface = window.handle }, VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME);
}

TEST_CASE("Vulkan refuses presentation without VK_KHR_swapchain_maintenance1", "[vulkan]")
{
    OwnedWindow window;
    TestDevice test(Presentation::Optional);
    const Patch missing(test.impl.swapchainExtensions.swapchainMaintenance1, false);
    checkUnsupported(test.device, { .nativeSurface = window.handle }, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
}

TEST_CASE("Vulkan refuses presentation on a graphics family with one queue", "[vulkan]")
{
    std::optional<vulkan::ForceGraphicsQueueCount> count;
    std::optional<vulkan::ForceSharedQueues> shared;
    SECTION("the graphics family reports one queue")
    {
        count.emplace(1);
    }
    SECTION("shared queues are forced")
    {
        // Under ROJORHI_TEST_SHARED_QUEUES=1 the process-wide seam already supplies this configuration.
        if (!vulkan::sharedQueuesForced())
        {
            shared.emplace();
        }
    }

    OwnedWindow window;
    TestDevice test(Presentation::Optional);
    if (!presentationExtensionsEnabled(test.impl))
    {
        SKIP("the single-queue refusal requires the Vulkan presentation extensions");
    }
    SurfaceProbe surface(test.impl);
    const Result<Swapchain> created = test.device.createSwapchain({ .nativeSurface = window.handle, .format = kSdrFormat });
    CHECK(surface.surfaceCreateCalls == 0);
    CHECK(surface.createCalls == 0);
    REQUIRE_FALSE(created.has_value());
    CHECK(created.error().category == ErrorCategory::Unsupported);
    CHECK(created.error().message == kSingleQueueRefusal);
    CHECK(test.impl.presentation.swapchains.empty());
    CHECK(test.impl.presentation.windowsInSetup.empty());
}

TEST_CASE("Vulkan counts no native creates when a one-queue graphics family refuses presentation", "[vulkan]")
{
    const vulkan::ForceGraphicsQueueCount count(1);
    OwnedWindow window;
    TestDevice test(Presentation::Optional);
    if (!presentationExtensionsEnabled(test.impl))
    {
        SKIP("the single-queue refusal requires the Vulkan presentation extensions");
    }
    SurfaceProbe surface(test.impl);
    const uint64_t before = test.device.counters().nativeCreateCalls;
    checkUnsupported(test.device, { .nativeSurface = window.handle }, kSingleQueueRefusal);
    CHECK(surface.surfaceCreateCalls == 0);
    CHECK(surface.createCalls == 0);
    CHECK(test.device.counters().nativeCreateCalls - before == 0);
}

TEST_CASE("Vulkan counts the successful surface and swapchain creates for a fresh window", "[vulkan]")
{
    OwnedWindow window;
    TestDevice test;
    SurfaceProbe surface(test.impl);
    const uint64_t before = test.device.counters().nativeCreateCalls;
    const Swapchain swapchain = makeSwapchain(test.device, { .nativeSurface = window.handle, .format = kSdrFormat });
    REQUIRE(surface.surfaceCreateCalls == 1);
    REQUIRE(surface.createCalls == 1);
    CHECK(surface.nativeCreateCallsAtSurfaceCreate - before == 0);
    CHECK(surface.nativeCreateCallsAtImageQuery - before == surface.surfaceCreateCalls + surface.createCalls);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan refuses a surface without present ID 2 support", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    surface.supportsPresentId = false;
    checkUnsupported(test.device, describe(), "presentId2Supported");
}

TEST_CASE("Vulkan refuses a surface without present wait 2 support", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    surface.supportsPresentWait = false;
    checkUnsupported(test.device, describe(), "presentWait2Supported");
}

TEST_CASE("Vulkan refuses a graphics queue family that cannot present", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    surface.supportsQueue = false;
    checkUnsupported(test.device, describe(), "graphics queue family");
}

TEST_CASE("Vulkan creates swapchains with the requested present mode and color space", "[vulkan]")
{
    constexpr struct
    {
        PresentMode mode;
        VkPresentModeKHR nativeMode;
        std::string_view name;
    } modes[] = {
        { PresentMode::Fifo, VK_PRESENT_MODE_FIFO_KHR, "Fifo" },
        { PresentMode::Mailbox, VK_PRESENT_MODE_MAILBOX_KHR, "Mailbox" },
        { PresentMode::Immediate, VK_PRESENT_MODE_IMMEDIATE_KHR, "Immediate" },
    };
    constexpr struct
    {
        ColorSpace space;
        Format format;
        VkFormat nativeFormat;
        VkColorSpaceKHR nativeSpace;
        std::string_view name;
    } spaces[] = {
        { ColorSpace::SRGB, kSdrFormat, kSdrNativeFormat, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, "SRGB" },
        { ColorSpace::ExtendedLinear, Format::RGBA16Float, VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT, "ExtendedLinear" },
        { ColorSpace::HDR10, Format::RGB10A2Unorm, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT, "HDR10" },
    };
    TestDevice test;
    SwapchainDesc desc = describe();
    const Swapchain baseline = makeSwapchain(test.device, desc);
    const VkSurfaceKHR native = SwapchainImpl::of(baseline).surface;
    const auto offeredFormats = vulkan::enumerate<VkSurfaceFormatKHR>("vkGetPhysicalDeviceSurfaceFormatsKHR", [&](uint32_t* count, VkSurfaceFormatKHR* data) {
        return test.impl.vki.vkGetPhysicalDeviceSurfaceFormatsKHR(test.impl.physical, native, count, data);
    });
    const auto offeredModes = vulkan::enumerate<VkPresentModeKHR>("vkGetPhysicalDeviceSurfacePresentModesKHR", [&](uint32_t* count, VkPresentModeKHR* data) {
        return test.impl.vki.vkGetPhysicalDeviceSurfacePresentModesKHR(test.impl.physical, native, count, data);
    });
    REQUIRE(offeredFormats.has_value());
    REQUIRE(offeredModes.has_value());
    test.device.destroy(baseline);

    SurfaceProbe surface(test.impl);
    for (const auto& space : spaces)
    {
        // Chapter 11: Vulkan on Android takes SRGB alone, whatever the surface lists.
        const bool offersSpace = (kPresentsHdr || space.space == ColorSpace::SRGB) && std::ranges::any_of(*offeredFormats, [&](const VkSurfaceFormatKHR& pair) {
                                     return pair.format == space.nativeFormat && pair.colorSpace == space.nativeSpace;
                                 });
        desc.colorSpace = space.space;
        desc.format = space.format;
        for (const auto& mode : modes)
        {
            CAPTURE(space.name, mode.name);
            desc.mode = mode.mode;
            const bool offersMode = std::ranges::find(*offeredModes, mode.nativeMode) != offeredModes->end();
            const size_t creates = surface.createCalls;
            if (!offersSpace || !offersMode)
            {
                checkUnsupported(test.device, desc, offersSpace ? mode.name : space.name);
                CHECK(surface.createCalls == creates);
                continue;
            }
            const Swapchain swapchain = makeSwapchain(test.device, desc);
            CHECK(surface.createCalls == creates + 1);
            CHECK(surface.presentMode == mode.nativeMode);
            CHECK(surface.imageFormat == space.nativeFormat);
            CHECK(surface.imageColorSpace == space.nativeSpace);
            test.device.destroy(swapchain);
        }
    }
}

TEST_CASE("Vulkan takes only the SRGB format that the surface lists", "[vulkan]")
{
    struct SdrFormat
    {
        Format format;
        VkFormat native;
        std::string_view name;
    };
    constexpr SdrFormat bgra{ Format::BGRA8Unorm, VK_FORMAT_B8G8R8A8_UNORM, "BGRA8Unorm" };
    constexpr SdrFormat rgba{ Format::RGBA8Unorm, VK_FORMAT_R8G8B8A8_UNORM, "RGBA8Unorm" };
    TestDevice test;
    SwapchainDesc desc = describe();
    const Swapchain baseline = makeSwapchain(test.device, desc);
    const VkSurfaceKHR native = SwapchainImpl::of(baseline).surface;
    const auto offeredFormats = vulkan::enumerate<VkSurfaceFormatKHR>("vkGetPhysicalDeviceSurfaceFormatsKHR", [&](uint32_t* count, VkSurfaceFormatKHR* data) {
        return test.impl.vki.vkGetPhysicalDeviceSurfaceFormatsKHR(test.impl.physical, native, count, data);
    });
    REQUIRE(offeredFormats.has_value());
    test.device.destroy(baseline);

    SurfaceProbe surface(test.impl);
    for (const auto& [listed, unlisted] : { std::pair{ bgra, rgba }, std::pair{ rgba, bgra } })
    {
        CAPTURE(listed.name);
        surface.onlyFormat = listed.native;
        const size_t creates = surface.createCalls;
        desc.format = unlisted.format;
        const Result<Swapchain> refused = test.device.createSwapchain(desc);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().category == ErrorCategory::Unsupported);
        CHECK(refused.error().message.contains(std::format("{}/SRGB", unlisted.name)));
        CHECK_FALSE(refused.error().message.contains(listed.name));
        CHECK(surface.createCalls == creates);

        // The driver gets a format only where its surface lists it. Otherwise the create call fails in front of it.
        const bool offered = std::ranges::any_of(*offeredFormats, [&](const VkSurfaceFormatKHR& pair) {
            return pair.format == listed.native && pair.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        });
        surface.failCreate = !offered;
        desc.format = listed.format;
        const Result<Swapchain> accepted = test.device.createSwapchain(desc);
        CHECK(surface.createCalls == creates + 1);
        CHECK(surface.imageFormat == listed.native);
        CHECK(surface.imageColorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
        if (offered)
        {
            INFO((accepted ? "ok" : accepted.error().message));
            REQUIRE(accepted.has_value());
            test.device.destroy(*accepted);
        }
        else
        {
            REQUIRE_FALSE(accepted.has_value());
            CHECK(accepted.error().message.contains("vkCreateSwapchainKHR"));
        }
    }

    // A refusal and a failed creation leave the device and the window usable.
    surface.onlyFormat.reset();
    surface.failCreate = false;
    desc.format = kSdrFormat;
    test.device.destroy(makeSwapchain(test.device, desc));
}

TEST_CASE("Vulkan raises the requested image count to the surface minimum", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    surface.minImages = 3;
    SwapchainDesc desc = describe();
    desc.imageCount = 2;
    (void)makeSwapchain(test.device, desc);
    CHECK(surface.createCalls == 1);
    REQUIRE(surface.reportedMinImages > desc.imageCount);
    CHECK(surface.observedMinImages == surface.reportedMinImages);
}

TEST_CASE("Vulkan refuses an image count above the surface maximum", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    surface.maxImages = 2;
    checkUnsupported(test.device, describe(), "maxImageCount");
    CHECK(surface.createCalls == 0);
}

TEST_CASE("Vulkan refuses a swapchain whose window exceeds the image limit", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    SwapchainDestroyProbe destroyed(test.impl, VK_NULL_HANDLE, VK_NULL_HANDLE);
    const Patch framebufferWidth(test.impl.floor.properties.core.properties.limits.maxFramebufferWidth, kSurfaceExtent.width);
    surface.extent = VkExtent2D{ kSurfaceExtent.width + 1, kSurfaceExtent.height };
    const SwapchainDesc desc = describe();
    const Result<Swapchain> created = test.device.createSwapchain(desc);
    REQUIRE_FALSE(created.has_value());
    CHECK(created.error().category == ErrorCategory::Unsupported);
    CHECK(created.error().message.contains(kSdrFormatName));
    CHECK(created.error().message.contains("257x256"));
    CHECK(created.error().message.contains("format maxExtent and framebuffer limits"));
    CHECK(surface.createCalls == 0);
    CHECK(destroyed.surfaceDestroys == 1);
    CHECK(test.impl.presentation.swapchains.empty());
    CHECK(test.impl.presentation.windowsInSetup.empty());

    surface.extent.reset();
    const Swapchain swapchain = makeSwapchain(test.device, desc);
    CHECK(surface.createCalls == 1);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan sizes swapchain records from the returned image count", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    surface.minImages = 3;
    surface.inflateImageCapacity = true;
    SwapchainDesc desc = describe();
    desc.imageCount = 2;
    Swapchain swapchain = makeSwapchain(test.device, desc);
    REQUIRE(surface.actualImages > desc.imageCount);
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);
    CHECK(state.current.images.size() == surface.actualImages);
    CHECK(state.core.images.size() == surface.actualImages);
}

TEST_CASE("Vulkan defers images until a resize supplies a surface extent", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    AcquireProbe acquire(test.impl);
    SECTION("the reported extent is zero")
    {
        surface.extent = VkExtent2D{ 0, 0 };
    }
    SECTION("the surface has no extent of its own")
    {
        surface.extent = VkExtent2D{ UINT32_MAX, UINT32_MAX };
    }
    Swapchain swapchain = makeSwapchain(test.device, describe());
    checkNullAcquire(test.device, swapchain);
    CHECK(surface.createCalls == 0);
    CHECK(acquire.acquireCalls == 0);
    if (surface.extent->width == 0)
    {
        surface.extent.reset();
    }
    swapchain.resize(kSurfaceExtent);
    presentFrame(test.device, swapchain);
    CHECK(surface.createCalls == 1);
}

TEST_CASE("Vulkan resizes beyond the image format's maximum extent to no images and recovers", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    Swapchain swapchain = makeSwapchain(test.device, describe());
    SwapchainImpl& state = SwapchainImpl::of(swapchain);
    const Extent2D original = state.core.extent;
    const Patch formatWidth(state.maxImageExtent.width, original.width);
    const uint32_t maxWidth = state.maxImageExtent.width;
    REQUIRE(maxWidth >= original.width);
    REQUIRE(maxWidth < UINT32_MAX);
    REQUIRE(maxWidth + 1 <= test.device.capabilities().limits.maxTextureDimension2D);
    presentFrame(test.device, swapchain);
    const VkSwapchainKHR oldHandle = state.current.handle;
    AcquireProbe acquire(test.impl);
    acquire.waitResultSwapchain = oldHandle;
    acquire.waitResult = VK_SUCCESS;

    swapchain.resize({ maxWidth + 1, original.height });
    CHECK(state.current.handle == oldHandle);
    CHECK(state.core.images.empty());
    CHECK(surface.createCalls == 1);
    checkNullAcquire(test.device, swapchain);

    swapchain.resize(original);
    CHECK(surface.createCalls == 2);
    CHECK(surface.oldSwapchain == oldHandle);
    presentFrame(test.device, swapchain);
    CHECK(state.core.extent.width == original.width);
    CHECK(state.core.extent.height == original.height);
}

TEST_CASE("Vulkan resizes past the texture limit with no native call and keeps its generation", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    Swapchain swapchain = makeSwapchain(test.device, describe());
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);
    const Extent2D original = state.core.extent;
    const uint32_t limit = test.device.capabilities().limits.maxTextureDimension2D;
    REQUIRE(limit < UINT32_MAX);
    presentFrame(test.device, swapchain);
    const VkSwapchainKHR oldHandle = state.current.handle;
    AcquireProbe acquire(test.impl);
    acquire.waitResultSwapchain = oldHandle;
    acquire.waitResult = VK_SUCCESS;

    const size_t creates = surface.createCalls;
    const size_t acquires = acquire.acquireCalls;
    const uint64_t hostCallsBeforeResize = test.device.counters().nativeHostCalls;
    swapchain.resize({ limit + 1, original.height });
    CHECK(state.current.handle == oldHandle);
    CHECK(surface.createCalls == creates);
    CHECK(test.device.counters().nativeHostCalls == hostCallsBeforeResize);
    {
        const Frame frame(test.device);
        const uint64_t hostCallsBeforeAcquire = test.device.counters().nativeHostCalls;
        CHECK(swapchain.acquire().bits == 0);
        CHECK(acquire.acquireCalls == acquires);
        CHECK(test.device.counters().nativeHostCalls == hostCallsBeforeAcquire);
    }

    swapchain.resize(original);
    presentFrame(test.device, swapchain);
    CHECK(surface.createCalls == creates + 1);
    CHECK(surface.oldSwapchain == oldHandle);
}

TEST_CASE("Vulkan resizes to an extent other than the window's with stretch scaling", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    Swapchain swapchain = makeSwapchain(test.device, describe());
    const Extent2D window{ surface.imageExtent.width, surface.imageExtent.height };
    const Extent2D requested{ window.width * 3 / 4, window.height * 3 / 4 };
    if (test::resizeExtentMayBeRefused(test.device, swapchain, requested))
    {
        test.device.destroy(swapchain);
        SKIP("the surface does not support a swapchain at three quarters of the window extent");
    }

    swapchain.resize(requested);
    REQUIRE(surface.createCalls == 2);
    CHECK(surface.imageExtent.width == requested.width);
    CHECK(surface.imageExtent.height == requested.height);
    CHECK(surface.scalingBehavior == VK_PRESENT_SCALING_STRETCH_BIT_KHR);

    swapchain.resize(window);
    REQUIRE(surface.createCalls == 3);
    CHECK(surface.imageExtent.width == window.width);
    CHECK(surface.imageExtent.height == window.height);
    CHECK_FALSE(surface.scalingBehavior.has_value());
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan resizes even when a retired swapchain's frame query fails", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    Swapchain swapchain = makeSwapchain(test.device, describe());
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);
    const VkSwapchainKHR original = state.current.handle;
    const Extent2D larger = state.core.extent;
    const Extent2D smaller{ larger.width * 3 / 4, larger.height * 3 / 4 };
    if (test::resizeExtentMayBeRefused(test.device, swapchain, smaller) || test::resizeExtentMayBeRefused(test.device, swapchain, larger))
    {
        test.device.destroy(swapchain);
        SKIP("the surface does not support both resize extents");
    }

    presentFrame(test.device, swapchain);
    swapchain.resize(smaller);
    REQUIRE(surface.createCalls == 2);
    REQUIRE(state.previous.size() == 1);
    REQUIRE(state.previous.front().handle == original);
    REQUIRE(state.previous.front().retiredFrame != 0);
    const VkSwapchainKHR beforeFailure = state.current.handle;
    {
        RetirementProbe retirement(test.impl);
        retirement.frameQueryResult = VK_ERROR_OUT_OF_HOST_MEMORY;
        swapchain.resize(larger);
        CHECK(retirement.frameQueries == 1);
        CHECK(std::ranges::find(state.previous, original, &vulkan::SwapchainGeneration::handle) != state.previous.end());
        CHECK(std::ranges::find(state.previous, beforeFailure, &vulkan::SwapchainGeneration::handle) != state.previous.end());
    }
    {
        const Frame frame(test.device);
        REQUIRE(swapchain.acquire().bits != 0);
        CHECK(state.core.extent.width == larger.width);
        CHECK(state.core.extent.height == larger.height);
        CHECK(surface.imageExtent.width == state.core.extent.width);
        CHECK(surface.imageExtent.height == state.core.extent.height);
        CHECK(surface.oldSwapchain == beforeFailure);
        test.device.queue(QueueType::Graphics).present(swapchain);
    }
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan leaves no images after a failed native resize until a later resize", "[vulkan]")
{
    TestDevice test;
    Swapchain swapchain = makeSwapchain(test.device, describe());
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);
    const Extent2D extent = state.core.extent;
    const VkSwapchainKHR original = state.current.handle;
    SurfaceProbe surface(test.impl);
    surface.failCreate = true;
    swapchain.resize(extent);
    CHECK(surface.createCalls == 1);
    CHECK(surface.oldSwapchain == original);
    CHECK(state.current.handle == VK_NULL_HANDLE);
    CHECK(state.core.images.empty());
    CHECK_FALSE(state.pendingResize);
    checkNullAcquire(test.device, swapchain);
    CHECK(surface.createCalls == 1);

    surface.failCreate = false;
    swapchain.resize(extent);
    CHECK(surface.createCalls == 2);
    CHECK(surface.oldSwapchain == VK_NULL_HANDLE);
    presentFrame(test.device, swapchain);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan checks each concrete scaled extent bound independently", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    Swapchain swapchain = makeSwapchain(test.device, describe());
    const VkExtent2D current = surface.imageExtent;
    const VkExtent2D unspecified{ UINT32_MAX, UINT32_MAX };
    Extent2D requested{ current.width, current.height };
    SECTION("an unspecified minimum leaves the maximum in force")
    {
        const VkExtent2D upper = surface.maxImageExtent;
        REQUIRE(upper.width < SwapchainImpl::of(swapchain).maxImageExtent.width);
        surface.scaledBounds = std::pair{ unspecified, upper };
        requested.width = upper.width + 1;
    }
    SECTION("an unspecified maximum leaves the minimum in force")
    {
        // The bounds below are the probe's own: a surface whose minimum is one pixel, as on Android, takes two.
        VkExtent2D lower = surface.minImageExtent;
        lower.width = std::max(lower.width, 2u);
        surface.scaledBounds = std::pair{ lower, unspecified };
        requested.width = lower.width - 1;
    }
    REQUIRE(requested.width != current.width);
    // Without the bound check the different extent would use the scaling chain. Intercept that invalid create.
    surface.failCreate = true;
    CHECK(test::resizeExtentMayBeRefused(test.device, swapchain, requested));
    swapchain.resize(requested);
    CHECK(surface.createCalls == 1);
    checkNullAcquire(test.device, swapchain);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan defers a resize whose old present outlasts the latency wait", "[vulkan]")
{
    const SwapchainDesc desc = describe(1, 7);
    const WindowSize window(desc.nativeSurface);
    TestDevice test;
    SurfaceProbe surface(test.impl);
    PresentProbe present(test.impl);
    Swapchain swapchain = makeSwapchain(test.device, desc);
    presentFrame(test.device, swapchain);
    SwapchainImpl& state = SwapchainImpl::of(swapchain);
    const Extent2D windowExtent = state.core.extent;
    const VkSwapchainKHR oldSwapchain = state.current.handle;
    const uint64_t oldPresentId = state.current.lastPresentId;
    REQUIRE(oldPresentId != 0);
    REQUIRE(present.nativePresents == 1);

    AcquireProbe acquire(test.impl);
    acquire.waitResult = VK_TIMEOUT;
    acquire.waitResultSwapchain = oldSwapchain;
    const auto checkDeferredResize = [&](Extent2D extent) {
        const size_t waits = acquire.waitCalls;
        swapchain.resize(extent);
        CHECK(acquire.waitCalls == waits + 1);
        CHECK(acquire.waitedId == oldPresentId);
        CHECK(surface.createCalls == 1);
        CHECK(state.current.handle == oldSwapchain);
        CHECK(state.core.extent.width == extent.width);
        CHECK(state.core.extent.height == extent.height);

        {
            const Frame frame(test.device);
            REQUIRE(swapchain.acquire().bits == 0);
        }
        CHECK(acquire.waitCalls == waits + 2);
        CHECK(acquire.waitedId == oldPresentId);
        CHECK(acquire.acquireCalls == 0);
        CHECK(surface.createCalls == 1);
        CHECK(present.nativePresents == 1);
        CHECK(state.current.handle == oldSwapchain);
    };

    Extent2D requested = windowExtent;
    SECTION("the next acquire recreates at the window extent")
    {
        checkDeferredResize(requested);
    }
    SECTION("a second resize replaces the deferred extent")
    {
        checkDeferredResize(requested);
        window.grow();
        requested = window.clientExtent();
        REQUIRE(requested.width > windowExtent.width);
        checkDeferredResize(requested);
    }
    SECTION("acquire refuses an extent beyond the format limit and a later resize recovers")
    {
        const Patch formatWidth(state.maxImageExtent.width, windowExtent.width);
        const uint32_t maxWidth = state.maxImageExtent.width;
        REQUIRE(maxWidth >= windowExtent.width);
        REQUIRE(maxWidth < UINT32_MAX);
        REQUIRE(maxWidth + 1 <= test.device.capabilities().limits.maxTextureDimension2D);
        checkDeferredResize({ maxWidth + 1, windowExtent.height });
        acquire.waitResult.reset();
        {
            const Frame frame(test.device);
            REQUIRE(swapchain.acquire().bits == 0);
        }
        CHECK(surface.createCalls == 1);
        CHECK(acquire.acquireCalls == 0);
        CHECK(present.nativePresents == 1);
        CHECK(state.current.handle == oldSwapchain);
        CHECK(state.core.images.empty());
        swapchain.resize(requested);
    }

    acquire.waitResult.reset();
    {
        const Frame frame(test.device);
        const Texture image = swapchain.acquire();
        REQUIRE(image.bits != 0);
        CHECK(surface.createCalls == 2);
        CHECK(surface.oldSwapchain == oldSwapchain);
        CHECK(surface.imageExtent.width == requested.width);
        CHECK(surface.imageExtent.height == requested.height);
        const core::TextureRecord* record = test.impl.core.pool<Texture>().checked(image, false);
        REQUIRE(record != nullptr);
        CHECK(record->extent.width == requested.width);
        CHECK(record->extent.height == requested.height);
        submitClear(test.device, image);
        test.device.queue(QueueType::Graphics).present(swapchain);
    }
    CHECK(present.nativePresents == 2);
    CHECK(state.current.lastPresentId > oldPresentId);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan shares one second between the present wait and native acquire", "[vulkan]")
{
    TestDevice test;
    Swapchain swapchain = makeSwapchain(test.device, describe(1));
    presentFrame(test.device, swapchain);
    AcquireProbe acquire(test.impl);
    acquire.waitDelay = 800ms;
    acquire.acquireResult = VK_TIMEOUT;
    const Frame frame(test.device);
    const auto start = std::chrono::steady_clock::now();
    CHECK(swapchain.acquire().bits == 0);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(acquire.waitCalls == 1);
    CHECK(acquire.waitedId == 1);
    CHECK(acquire.waitTimeout <= 1'000'000'000);
    CHECK(acquire.acquireCalls == 1);
    CHECK(acquire.acquireTimeout <= 200'000'000);
    CHECK(elapsed >= 800ms);
    CHECK(elapsed < 1200ms);
}

TEST_CASE("Vulkan acquires an image after a suboptimal present wait", "[vulkan]")
{
    TestDevice test;
    Swapchain swapchain = makeSwapchain(test.device, describe(1));
    presentFrame(test.device, swapchain);
    AcquireProbe acquire(test.impl);
    acquire.waitResult = VK_SUBOPTIMAL_KHR;
    presentFrame(test.device, swapchain);
    CHECK(acquire.waitCalls == 1);
    CHECK(acquire.waitedId == 1);
    CHECK(acquire.acquireCalls == 1);
}

TEST_CASE("Vulkan acquire remains out of date until resize", "[vulkan]")
{
    TestDevice test;
    Swapchain swapchain = makeSwapchain(test.device, describe());
    AcquireProbe acquire(test.impl);
    acquire.acquireResult = VK_ERROR_OUT_OF_DATE_KHR;
    checkNullAcquire(test.device, swapchain);
    acquire.acquireResult.reset();
    checkNullAcquire(test.device, swapchain);
    CHECK(acquire.acquireCalls == 1);
    swapchain.resize(kSurfaceExtent);
    presentFrame(test.device, swapchain);
    CHECK(acquire.acquireCalls == 2);
}

TEST_CASE("Vulkan acquire stays null on a lost surface until the caller destroys the swapchain and creates another", "[vulkan]")
{
    TestDevice test;
    Swapchain swapchain = makeSwapchain(test.device, describe());
    AcquireProbe acquire(test.impl);
    SurfaceProbe surface(test.impl);
    acquire.acquireResult = VK_ERROR_SURFACE_LOST_KHR;
    checkNullAcquire(test.device, swapchain);
    acquire.acquireResult.reset();
    swapchain.resize(kSurfaceExtent);
    checkNullAcquire(test.device, swapchain);
    CHECK(surface.createCalls == 0);
    CHECK(acquire.acquireCalls == 1);
    test.device.destroy(swapchain);
    Swapchain replacement = makeSwapchain(test.device, describe(2, 1));
    presentFrame(test.device, replacement);
    CHECK(surface.createCalls == 1);
    CHECK(acquire.acquireCalls == 2);
}

TEST_CASE("Vulkan refuses to replace a lost surface's swapchain until its work completes", "[vulkan]")
{
    TestDevice test;
    const SwapchainDesc desc = describe();
    Swapchain swapchain = makeSwapchain(test.device, desc);
    SurfaceProbe surface(test.impl);
    PresentProbe present(test.impl);
    {
        const Frame frame(test.device);
        const Texture image = swapchain.acquire();
        REQUIRE(image.bits != 0);
        submitClear(test.device, image);
        present.rejectResult = VK_ERROR_SURFACE_LOST_KHR;
        test.device.queue(QueueType::Graphics).present(swapchain);

        // The frame's completion signal has yet to be submitted, so retirement is pending even if the present fence has passed.
        test.device.destroy(swapchain);
        const Result<Swapchain> refused = test.device.createSwapchain(desc);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().category == ErrorCategory::Unsupported);
        CHECK(refused.error().message == "Vulkan swapchain creation: the window's last swapchain lost its surface and its work has not completed");
        CHECK(surface.surfaceCreateCalls == 0);
        CHECK(surface.createCalls == 0);
    }

    REQUIRE(present.presents.size() == 1);
    const VkFence lostPresent = present.presents.back().fence;
    REQUIRE(vulkan::waitSemaphore(test.impl, test.impl.frames.semaphore(), test.impl.core.frameNumber(), UINT64_MAX, "the test"));
    REQUIRE(test.impl.vkd.vkWaitForFences(test.impl.device, 1, &lostPresent, VK_TRUE, UINT64_MAX) == VK_SUCCESS);

    present.rejectResult.reset();
    Swapchain replacement = makeSwapchain(test.device, desc);
    CHECK(surface.surfaceCreateCalls == 1);
    CHECK(surface.createCalls == 1);
    CHECK(surface.oldSwapchain == VK_NULL_HANDLE);
    presentFrame(test.device, replacement);
    CHECK(SwapchainImpl::of(replacement).current.lastPresentId == 1);
}

TEST_CASE("Vulkan latches surface loss from a present wait during recreation", "[vulkan]")
{
    TestDevice test;
    Swapchain swapchain = makeSwapchain(test.device, describe());
    presentFrame(test.device, swapchain);
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);
    const Extent2D extent = state.core.extent;
    const VkSwapchainKHR oldHandle = state.current.handle;
    REQUIRE(state.current.lastPresentId != 0);
    SurfaceProbe surface(test.impl);
    AcquireProbe acquire(test.impl);
    acquire.waitResultSwapchain = oldHandle;
    acquire.waitResult = VK_ERROR_SURFACE_LOST_KHR;
    SECTION("resize observes the lost surface")
    {
        swapchain.resize(extent);
        CHECK(acquire.waitCalls == 1);
    }
    SECTION("the acquire completing a deferred resize observes the lost surface")
    {
        acquire.waitResult = VK_TIMEOUT;
        swapchain.resize(extent);
        REQUIRE(state.pendingResize);
        acquire.waitResult = VK_ERROR_SURFACE_LOST_KHR;
        checkNullAcquire(test.device, swapchain);
        CHECK(acquire.waitCalls == 2);
    }
    CHECK(state.status == vulkan::SwapchainStatus::SurfaceLost);
    CHECK_FALSE(state.pendingResize);
    CHECK(state.current.handle == oldHandle);
    CHECK(surface.capabilityQueries == 0);
    CHECK(surface.createCalls == 0);
    acquire.waitResult.reset();
    const size_t waits = acquire.waitCalls;
    swapchain.resize(extent);
    checkNullAcquire(test.device, swapchain);
    CHECK(acquire.waitCalls == waits);
    CHECK(acquire.acquireCalls == 0);
    CHECK(surface.capabilityQueries == 0);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan blocks acquire after an out of date present until resize", "[vulkan]")
{
    TestDevice test;
    Swapchain swapchain = makeSwapchain(test.device, describe());
    PresentProbe present(test.impl);
    AcquireProbe acquire(test.impl);
    present.rejectResult = VK_ERROR_OUT_OF_DATE_KHR;
    presentFrame(test.device, swapchain);
    CHECK(present.presents.size() == 1);
    CHECK(present.nativePresents == 0);
    checkNullAcquire(test.device, swapchain);
    CHECK(acquire.acquireCalls == 1);
    swapchain.resize(kSurfaceExtent);
    present.rejectResult.reset();
    presentFrame(test.device, swapchain);
    CHECK(present.nativePresents == 1);
    CHECK(acquire.acquireCalls == 2);
}

TEST_CASE("Vulkan present IDs rise across swapchain recreation", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    PresentProbe present(test.impl);
    AcquireProbe acquire(test.impl);
    Swapchain swapchain = makeSwapchain(test.device, describe(1));
    presentFrame(test.device, swapchain);
    presentFrame(test.device, swapchain);
    CHECK(acquire.waitCalls == 1);
    CHECK(acquire.waitedId == 1);
    acquire.waitResultSwapchain = SwapchainImpl::of(swapchain).current.handle;
    acquire.waitResult = VK_SUCCESS;
    swapchain.resize(kSurfaceExtent);
    acquire.waitResult.reset();
    CHECK(acquire.waitCalls == 2);
    CHECK(acquire.waitedId == 2);
    CHECK(acquire.waitTimeout == 1'000'000'000);
    presentFrame(test.device, swapchain);
    CHECK(acquire.waitCalls == 2);
    presentFrame(test.device, swapchain);
    CHECK(acquire.waitCalls == 3);
    CHECK(acquire.waitedId == 3);
    REQUIRE(present.presents.size() == 4);
    CHECK(surface.oldSwapchain == present.presents[0].swapchain);
    CHECK(present.presents[0].swapchain != present.presents[2].swapchain);
    for (size_t i = 0; i < present.presents.size(); ++i)
    {
        CHECK(present.presents[i].id == i + 1);
    }
}

TEST_CASE("Vulkan signals and presents on graphics, with a separate spare queue", "[vulkan]")
{
    TestDevice test;
    const Swapchain swapchain = makeSwapchain(test.device, describe());
    const QueueImpl& graphics = QueueImpl::of(test.device.queue(QueueType::Graphics));
    constexpr uint32_t spareIndex = 1;
    REQUIRE(test.impl.queueChoice.count(graphics.slot.family) > spareIndex);
    VkQueue spare = VK_NULL_HANDLE;
    test.impl.vkd.vkGetDeviceQueue(test.impl.device, graphics.slot.family, spareIndex, &spare);
    CHECK(test.impl.presentation.spareQueue == spare);
    CHECK(graphics.native != spare);
    CHECK(graphics.submitLock == nullptr);

    PresentProbe trace(test.impl);
    presentFrame(test.device, swapchain, false);
    REQUIRE(trace.presents.size() == 1);
    const PresentCall& shown = trace.presents.front();
    CHECK(shown.queue == graphics.native);
    REQUIRE(trace.submits.size() == 2);
    const SubmitCall& signal = trace.submits.front();
    CHECK(signal.queue == graphics.native);
    REQUIRE_FALSE(signal.signals.empty());
    CHECK(signal.signals.front().semaphore == shown.semaphore);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan frame retirement on the graphics path follows the frame's spare work", "[vulkan]")
{
    QueueType type = QueueType::Compute;
    SECTION("Compute work on the spare")
    {
    }
    SECTION("Copy work on the spare")
    {
        type = QueueType::Copy;
    }

    const vulkan::ForceGraphicsQueueCount count(2);
    TestDevice test(Presentation::Optional);
    const VkQueue spare = test.impl.presentation.spareQueue;
    if (spare == VK_NULL_HANDLE)
    {
        SKIP("the device has no spare graphics queue");
    }
    Queue graphics = test.device.queue(QueueType::Graphics);
    Queue worker = test.device.queue(type);
    const VkQueue nativeGraphics = QueueImpl::of(graphics).native;
    REQUIRE(nativeGraphics != spare);
    REQUIRE(QueueImpl::of(worker).native == spare);
    REQUIRE(test.impl.upload.native == spare);

    constexpr std::array bytes{ std::byte{ 0x12 }, std::byte{ 0x34 }, std::byte{ 0x56 }, std::byte{ 0x78 } };
    const Result<Buffer> middle = test.device.createBuffer({ .size = bytes.size(), .label = "test.spareFrame.middle" });
    const Result<Buffer> readback = test.device.createBuffer({ .size = bytes.size(), .memory = Memory::Readback, .label = "test.spareFrame.readback" });
    const Result<Fence> workerDone = test.device.createFence(0, "test.spareFrame.workerDone");
    REQUIRE(middle.has_value());
    REQUIRE(readback.has_value());
    REQUIRE(workerDone.has_value());
    const FenceValue done{ *workerDone, 1 };

    PresentProbe trace(test.impl);
    {
        const Frame frame(test.device);
        BoundedUploadWait wait(test.impl);
        const Result<Buffer> uploaded = test.device.createBuffer({ .size = bytes.size(), .label = "test.spareFrame.uploaded" }, bytes);
        REQUIRE(uploaded.has_value());
        REQUIRE(wait.waits == 1);
        REQUIRE(trace.submits.size() == 1);
        const SubmitCall& upload = trace.submits.front();
        CHECK(upload.queue == spare);
        REQUIRE(upload.signals.size() == 1);
        REQUIRE(wait.semaphoreCount == 1);
        CHECK(wait.semaphore == upload.signals[0].semaphore);
        CHECK(wait.value == upload.signals[0].value);
        uint64_t uploadCompleted = 0;
        REQUIRE(test.impl.vkd.vkGetSemaphoreCounterValue(test.impl.device, upload.signals[0].semaphore, &uploadCompleted) == VK_SUCCESS);
        CHECK(uploadCompleted >= upload.signals[0].value);

        CommandList onSpare = test.device.acquireCommandList(type, "test.spareFrame.spare");
        onSpare.copyBuffer(*uploaded, 0, *middle, 0, bytes.size());
        onSpare.end();
        worker.submit({ &onSpare, 1 }, {}, { &done, 1 });
        CommandList onGraphics = test.device.acquireCommandList(QueueType::Graphics, "test.spareFrame.graphics");
        onGraphics.copyBuffer(*middle, 0, *readback, 0, bytes.size());
        onGraphics.end();
        graphics.submit({ &onGraphics, 1 }, { &done, 1 });
        test.device.destroy(*uploaded);
    }

    // The spare work may finish before a host poll, even if the graphics wait were missing.
    REQUIRE(trace.submits.size() == 4);
    const SubmitCall& spareWork = trace.submits[1];
    const SubmitCall& graphicsWork = trace.submits[2];
    const SubmitCall& frameSignal = trace.submits[3];
    CHECK(spareWork.queue == spare);
    REQUIRE(spareWork.signals.size() == 1);
    const auto& spareSignal = spareWork.signals[0];
    CHECK(spareSignal.value == done.value);
    CHECK(spareSignal.stageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    CHECK(graphicsWork.queue == nativeGraphics);
    REQUIRE(graphicsWork.waits.size() == 1);
    CHECK(graphicsWork.waits[0].semaphore == spareSignal.semaphore);
    CHECK(graphicsWork.waits[0].value == spareSignal.value);
    CHECK(graphicsWork.waits[0].stageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);

    const VkSemaphore frameSemaphore = test.impl.frames.semaphore();
    const uint64_t frameNumber = test.impl.core.frameNumber();
    CHECK(frameSignal.queue == nativeGraphics);
    REQUIRE(frameSignal.signals.size() == 1);
    CHECK(frameSignal.signals[0].semaphore == frameSemaphore);
    CHECK(frameSignal.signals[0].value == frameNumber);
    CHECK(frameSignal.signals[0].stageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    REQUIRE(vulkan::waitSemaphore(test.impl, frameSemaphore, frameNumber, kTestWaitNs, "the test"));
    CHECK(test.device.completedValue(*workerDone) >= done.value);
    CHECK(std::memcmp(test.device.cpuPointer(*readback), bytes.data(), bytes.size()) == 0);
    test.device.destroy(*workerDone);
    test.device.destroy(*readback);
    test.device.destroy(*middle);
}

TEST_CASE("Vulkan graphics submission consumes the acquire semaphore and present carries a fence", "[vulkan]")
{
    TestDevice test;
    Swapchain first = makeSwapchain(test.device, describe());
    Swapchain second = makeSwapchain(test.device, describe(2, 1));
    AcquireProbe acquire(test.impl);
    PresentProbe present(test.impl);
    {
        const Frame frame(test.device);
        const Texture a = first.acquire();
        REQUIRE(a.bits != 0);
        const VkSemaphore acquireA = acquire.acquireSemaphore;
        submitClear(test.device, a);
        const Texture b = second.acquire();
        REQUIRE(b.bits != 0);
        const VkSemaphore acquireB = acquire.acquireSemaphore;
        Queue graphics = test.device.queue(QueueType::Graphics);
        const QueueImpl& nativeGraphics = QueueImpl::of(graphics);
        const uint64_t submitCalls = test.device.counters().nativeSubmitCalls;
        graphics.present(first);
        CHECK(test.device.counters().nativeSubmitCalls == submitCalls + 2);
        submitClear(test.device, b);
        const uint64_t progressBeforePresent = nativeGraphics.progress.value.load();
        graphics.present(second);
        CHECK(nativeGraphics.progress.value.load() == progressBeforePresent);

        REQUIRE(present.submits.size() == 4);
        REQUIRE(present.presents.size() == 2);
        REQUIRE(present.submits[0].commandBuffers.size() == 2);
        const SwapchainImpl& stateA = SwapchainImpl::of(first);
        CHECK(present.submits[0].commandBuffers[0].commandBuffer == stateA.current.acquireBuffers[stateA.imageIndex]);
        REQUIRE(present.submits[0].waits.size() == 1);
        CHECK(present.submits[0].waits[0].semaphore == acquireA);
        CHECK(present.submits[0].waits[0].stageMask == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
        REQUIRE(present.submits[0].signals.size() == 1);
        CHECK(present.submits[0].signals[0].semaphore == nativeGraphics.progress.semaphore);
        REQUIRE(present.submits[1].waits.size() == 1);
        CHECK(present.submits[1].waits[0].semaphore == acquireB);
        CHECK(present.submits[1].waits[0].stageMask == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
        REQUIRE(present.submits[1].commandBuffers.size() == 1);
        const SwapchainImpl& stateB = SwapchainImpl::of(second);
        CHECK(present.submits[1].commandBuffers[0].commandBuffer == stateB.current.acquireBuffers[stateB.imageIndex]);
        CHECK(present.submits[2].commandBuffers.size() == 1);
        CHECK(present.submits[2].waits.empty());
        CHECK(present.submits[2].signals.empty());
        for (size_t i = 0; i < present.presents.size(); ++i)
        {
            const SubmitCall& submitted = present.submits[2 * i + 1];
            const PresentCall& shown = present.presents[i];
            CHECK(submitted.commandBuffers.size() == (i == 0 ? 1u : 0u));
            REQUIRE(submitted.signals.size() == (i == 0 ? 2u : 1u));
            CHECK(submitted.signals[0].semaphore == shown.semaphore);
            CHECK(shown.fence != VK_NULL_HANDLE);
        }
        CHECK(present.submits[1].signals[1].semaphore == nativeGraphics.progress.semaphore);
        CHECK(present.submits[1].signals[1].value == present.submits[0].signals[0].value + 1);
        CHECK(test.impl.presentation.graphicsAcquireConsumed == present.submits[1].signals[1].value);
        CHECK(progressBeforePresent == present.submits[1].signals[1].value);
    }
}

TEST_CASE("Vulkan refuses an SDR format the surface lacks and names the capability to state", "[vulkan]")
{
    TestDevice test;
    SwapchainDesc desc = describe();
    desc.format = desc.format == Format::BGRA8Unorm ? Format::RGBA8Unorm : Format::BGRA8Unorm;
    const Result<Swapchain> created = test.device.createSwapchain(desc);
    if (created)
    {
        test.device.destroy(*created);
        SKIP("the surface takes both SDR formats");
    }
    INFO(created.error().message);
    CHECK(created.error().category == ErrorCategory::Unsupported);
    CHECK(created.error().message.contains("Capabilities::sdrSwapchainFormat"));
}

TEST_CASE("Vulkan submit timing leaves graphics wait and signal semaphores unchanged", "[vulkan]")
{
#if !defined(_WIN32)
    SKIP("setSubmitTiming needs the calibrated performance counter of Windows");
#endif
    TestDevice test;
    if (!test.device.capabilities().scopeTimings)
    {
        SKIP("the device reports no scope timings, and setSubmitTiming needs calibrated timestamps");
    }
    Swapchain swapchain = makeSwapchain(test.device, describe());
    const Result<Fence> ready = test.device.createFence(1, "test.submitTiming.ready");
    const Result<Fence> done = test.device.createFence(0, "test.submitTiming.done");
    REQUIRE(ready.has_value());
    REQUIRE(done.has_value());
    const auto readySemaphore = static_cast<VkSemaphore>(test.impl.core.pool<Fence>().native(*ready));
    const auto doneSemaphore = static_cast<VkSemaphore>(test.impl.core.pool<Fence>().native(*done));
    const FenceValue wait{ *ready, 1 };
    Queue graphics = test.device.queue(QueueType::Graphics);
    const QueueImpl& native = QueueImpl::of(graphics);
    AcquireProbe acquire(test.impl);
    PresentProbe present(test.impl);
    uint64_t doneValue = 0;
    for (const bool attached : { false, true })
    {
        if (attached)
        {
            vulkan::setSubmitTiming(graphics, [](void*, const vulkan::SubmitTime&) {}, nullptr);
        }
        const Frame frame(test.device);
        for (const bool consumesAcquire : { false, true })
        {
            CAPTURE(attached, consumesAcquire);
            Texture image{};
            if (consumesAcquire)
            {
                image = swapchain.acquire();
                REQUIRE(image.bits != 0);
            }
            CommandList list = test.device.acquireCommandList(QueueType::Graphics, "test.submitTiming.list");
            if (consumesAcquire)
            {
                recordClear(list, image, Stage::ColorAttachment, Layout::Undefined);
            }
            else
            {
                list.end();
            }
            const size_t callsBefore = present.nativeSubmits;
            const size_t batchesBefore = present.submits.size();
            const uint64_t progressBefore = native.progress.value.load();
            const FenceValue signal{ *done, ++doneValue };
            graphics.submit({ &list, 1 }, { &wait, 1 }, { &signal, 1 });
            const size_t callsAfter = present.nativeSubmits;
            const size_t batchesAfter = present.submits.size();
            const uint64_t progressAfter = native.progress.value.load();
            if (consumesAcquire)
            {
                graphics.present(swapchain);
            }

            CHECK(callsAfter == callsBefore + 1);
            REQUIRE(batchesAfter == batchesBefore + 1);
            const SubmitCall& batch = present.submits[batchesBefore];
            const size_t semaphoreCount = consumesAcquire ? 2 : 1;
            CHECK(batch.queue == native.native);
            REQUIRE(batch.waits.size() == semaphoreCount);
            REQUIRE(batch.signals.size() == semaphoreCount);
            CHECK(batch.waits[0].semaphore == readySemaphore);
            CHECK(batch.waits[0].value == wait.value);
            CHECK(batch.waits[0].stageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
            CHECK(batch.signals[0].semaphore == doneSemaphore);
            CHECK(batch.signals[0].value == signal.value);
            CHECK(batch.signals[0].stageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
            CHECK(progressAfter == progressBefore + (consumesAcquire ? 1u : 0u));
            if (consumesAcquire)
            {
                CHECK(batch.waits[1].semaphore == acquire.acquireSemaphore);
                CHECK(batch.waits[1].value == 0);
                CHECK(batch.waits[1].stageMask == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
                CHECK(batch.signals[1].semaphore == native.progress.semaphore);
                CHECK(batch.signals[1].value == progressAfter);
                CHECK(batch.signals[1].stageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
            }
        }
    }
    vulkan::setSubmitTiming(graphics, nullptr, nullptr);
    test.device.destroy(*ready);
    test.device.destroy(*done);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan counts a graphics acquire drain once when the caller's fence wait is dropped", "[vulkan]")
{
    TestDevice test;
    Swapchain swapchain = makeSwapchain(test.device, describe());
    Queue graphics = test.device.queue(QueueType::Graphics);
    const Result<Fence> fence = test.device.createFence(0, "test.swapchain.zeroWait");
    REQUIRE(fence.has_value());
    const std::array wait{ FenceValue{ *fence, 0 } };
    AcquireProbe acquire(test.impl);
    PresentProbe present(test.impl);
    {
        const Frame frame(test.device);
        REQUIRE(swapchain.acquire().bits != 0);
        const uint64_t before = test.device.counters().nativeSubmitCalls;
        graphics.submit({}, wait);
        REQUIRE(present.nativeSubmits == 1);
        REQUIRE(present.submits.size() == 1);
        REQUIRE(present.submits[0].waits.size() == 1);
        CHECK(present.submits[0].waits[0].semaphore == acquire.acquireSemaphore);
        CHECK(test.device.counters().nativeSubmitCalls - before == present.nativeSubmits);

        graphics.submit({}, wait);
        CHECK(present.nativeSubmits == 1);
        CHECK(test.device.counters().nativeSubmitCalls - before == present.nativeSubmits);
        graphics.present(swapchain);
    }
    test.device.destroy(*fence);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan orders a later batch's swapchain rendering after an acquire consumed by an earlier batch", "[vulkan]")
{
    requireUnsharedPresentationQueues();
    // createDevice uses this same selection to enable synchronization validation on the Khronos layer.
    if (!vulkan::debugSelection().syncValidation)
    {
        SKIP("the acquire dependency case requires --rojorhi_vulkan_debug=sync");
    }
    bool stripStage = false;
    SECTION("both submissions use the acquire dependency")
    {
    }
    SECTION("the later submission omits the acquire source stage on B")
    {
        stripStage = true;
    }

    TestDevice test;
    REQUIRE(test.impl.validationLayer);
    if (stripStage)
    {
        requireLayerWithoutWaitAnyTracking(test.impl);
    }
    MessageCollection messages(test.impl, stripStage);
    Swapchain first = makeSwapchain(test.device, describe());
    Swapchain second = makeSwapchain(test.device, describe(2, 1));
    const SwapchainImpl& stateA = SwapchainImpl::of(first);
    const SwapchainImpl& stateB = SwapchainImpl::of(second);
    std::vector<bool> seenA(stateA.current.images.size());
    std::vector<bool> seenB(stateB.current.images.size());
    AcquireProbe acquire(test.impl);
    PresentProbe present(test.impl);
    Queue graphics = test.device.queue(QueueType::Graphics);
    bool reacquired = false;
    // Give B a previous present for synchronization validation to track. If either image is new, the frame
    // covers a new index. After at most the sum of both image counts, both acquisitions must be repeats.
    for (size_t i = 0; i <= seenA.size() + seenB.size() && !reacquired; ++i)
    {
        {
            const Frame frame(test.device);
            const Texture a = first.acquire();
            REQUIRE(a.bits != 0);
            const VkSemaphore acquireA = acquire.acquireSemaphore;
            if (stripStage)
            {
                acquire.waitOnNextAcquire();
            }
            const Texture b = second.acquire();
            REQUIRE(b.bits != 0);
            const VkSemaphore acquireB = acquire.acquireSemaphore;
            const bool newA = !seenA[stateA.imageIndex];
            const bool newB = !seenB[stateB.imageIndex];
            reacquired = !newA && !newB;
            seenA[stateA.imageIndex] = true;
            seenB[stateB.imageIndex] = true;

            const size_t batch = present.submits.size();
            submitClear(test.device, a);
            REQUIRE(present.submits.size() == batch + 1);
            const SubmitCall& consumed = present.submits[batch];
            REQUIRE(consumed.waits.size() == 2);
            CHECK(consumed.waits[0].semaphore == acquireA);
            CHECK(consumed.waits[1].semaphore == acquireB);
            for (const auto& wait : consumed.waits)
            {
                CHECK(wait.stageMask == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
            }
            REQUIRE(consumed.commandBuffers.size() == (newA && newB ? 3u : 2u));
            if (newA)
            {
                CHECK(consumed.commandBuffers[0].commandBuffer == stateA.current.acquireBuffers[stateA.imageIndex]);
            }
            if (newB)
            {
                CHECK(consumed.commandBuffers[static_cast<size_t>(newA)].commandBuffer == stateB.current.acquireBuffers[stateB.imageIndex]);
            }
            if (reacquired)
            {
                CHECK(consumed.commandBuffers[0].commandBuffer == test.impl.presentation.acquireBarrier);
                for (const std::string& message : messages.take())
                {
                    FAIL_CHECK(message);
                }
            }

            if (reacquired && stripStage)
            {
                const VkImage image = stateB.current.images[stateB.imageIndex].image;
                CommandList list = test.device.acquireCommandList(QueueType::Graphics, "test.swapchain.clear");
                {
                    StripAcquireStage strip(test.impl, list, image);
                    recordClear(list, b, Stage::All, Layout::Undefined);
                    REQUIRE(strip.stripped == 1);
                    REQUIRE(test.impl.vkd.vkEndCommandBuffer(strip.commands) == VK_SUCCESS);
                    present.unorderedGraphics = strip.commands;
                }
                graphics.submit({ &list, 1 });
                REQUIRE(present.unorderedSubmit.has_value());
                const std::string handle = std::format("{:#x}", reinterpret_cast<uint64_t>(image));
                bool hazard = false;
                for (const std::string& message : messages.take())
                {
                    const bool syncHazard = message.starts_with("SYNC-HAZARD-") && message.contains(handle);
                    const bool missingAcquire = message.starts_with(kMissingAcquireDiagnostic) && message.contains(std::format(" [VkImage {}]", handle));
                    if ((syncHazard || missingAcquire) && message.contains("vkQueueSubmit2"))
                    {
                        hazard = true;
                    }
                    else
                    {
                        FAIL_CHECK(message);
                    }
                }
                CHECK(hazard);
            }
            else
            {
                submitClear(test.device, b, Stage::All);
            }
            REQUIRE(present.submits.size() == batch + 2);
            CHECK(present.submits[batch + 1].waits.empty());
            CHECK(present.submits[batch + 1].commandBuffers.size() == 1);
            graphics.present(first);
            graphics.present(second);
        }
        for (const std::string& message : messages.take())
        {
            FAIL_CHECK(message);
        }
    }
    CHECK(reacquired);
}

TEST_CASE("Vulkan orders compute swapchain barriers after a pending acquire", "[vulkan]")
{
    requireUnsharedPresentationQueues();
    if (!vulkan::debugSelection().syncValidation)
    {
        SKIP("the compute acquire dependency requires --rojorhi_vulkan_debug=sync");
    }
    bool deferHandoff = false;
    bool consumeOnGraphics = false;
    SECTION("the spare queue handoff orders the compute barrier")
    {
    }
    SECTION("the compute barrier without the handoff reports a hazard on a repeat acquire")
    {
        deferHandoff = true;
    }
    SECTION("an unrelated graphics submit consumes the acquire before the compute barrier")
    {
        consumeOnGraphics = true;
    }

    TestDevice test;
    REQUIRE(test.impl.validationLayer);
    if (deferHandoff)
    {
        requireLayerWithoutWaitAnyTracking(test.impl);
    }
    MessageCollection messages(test.impl, deferHandoff);
    Swapchain swapchain = makeSwapchain(test.device, describe());
    const Result<Fence> fence = test.device.createFence(0, "test.swapchain.computeDone");
    REQUIRE(fence.has_value());
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);
    std::vector<bool> seen(state.current.images.size());
    AcquireProbe acquire(test.impl);
    PresentProbe present(test.impl);
    Queue graphics = test.device.queue(QueueType::Graphics);
    Queue compute = test.device.queue(QueueType::Compute);
    const QueueImpl& nativeGraphics = QueueImpl::of(graphics);
    const QueueImpl& nativeCompute = QueueImpl::of(compute);
    bool repeated = false;
    // The validation layer can detect unordered access against an earlier presentation on a repeat acquire.
    for (size_t i = 0; i <= seen.size() && !repeated; ++i)
    {
        const size_t firstSubmit = present.submits.size();
        const std::array toGraphics{ FenceValue{ *fence, i + 1 } };
        VkCommandBuffer unrelated = VK_NULL_HANDLE;
        {
            const Frame frame(test.device);
            if (deferHandoff)
            {
                acquire.waitOnNextAcquire();
            }
            const Texture image = swapchain.acquire();
            REQUIRE(image.bits != 0);
            const uint32_t index = state.imageIndex;
            repeated = seen[index];
            seen[index] = true;
            if (consumeOnGraphics)
            {
                CommandList graphicsList = test.device.acquireCommandList(QueueType::Graphics, "test.swapchain.unrelatedGraphics");
                graphicsList.end();
                unrelated = CommandListImpl::of(graphicsList).native.commands;
                graphics.submit({ &graphicsList, 1 });
                CommandList later = test.device.acquireCommandList(QueueType::Graphics, "test.swapchain.laterGraphics");
                later.end();
                graphics.submit({ &later, 1 });
            }
            CommandList list = test.device.acquireCommandList(QueueType::Compute, "test.swapchain.compute");
            const TextureBarrier barrier{ .texture = image,
                                          .srcStage = Stage::ComputeShader,
                                          .dstStage = Stage::ComputeShader,
                                          .oldLayout = Layout::Undefined,
                                          .newLayout = Layout::General };
            list.barrier({}, {}, { &barrier, 1 });
            list.end();
            if (repeated && deferHandoff)
            {
                present.deferHandoffForAcquire = acquire.acquireSemaphore;
            }
            compute.submit({ &list, 1 }, {}, toGraphics);
            // An empty submit must leave any spare wait for the next batch that does work.
            graphics.submit({});
            // Pre-call recording can report the missing acquire and leave the layer's tracked layout unchanged
            // even when the trial reaches the driver. The clear can discard after waiting for Compute either way.
            const Layout clearLayout = present.unorderedSubmit == VK_SUCCESS ? Layout::Undefined : Layout::General;
            submitClear(test.device, image, Stage::ColorAttachment, clearLayout, toGraphics);
            graphics.present(swapchain);
        }
        const size_t computeSubmit = firstSubmit + (consumeOnGraphics ? 2u : 1u);
        REQUIRE(present.submits.size() == computeSubmit + 4);
        const SubmitCall& handoff = present.submits[firstSubmit];
        CHECK(handoff.queue == (consumeOnGraphics ? nativeGraphics.native : test.impl.presentation.spareQueue));
        REQUIRE(handoff.waits.size() == 1);
        CHECK(handoff.waits[0].semaphore == acquire.acquireSemaphore);
        REQUIRE(handoff.commandBuffers.size() == (consumeOnGraphics ? 2u : 1u));
        CHECK(handoff.commandBuffers[0].commandBuffer == (repeated ? test.impl.presentation.acquireBarrier : state.current.acquireBuffers[state.imageIndex]));
        if (consumeOnGraphics)
        {
            CHECK(handoff.commandBuffers[1].commandBuffer == unrelated);
        }
        REQUIRE(handoff.signals.size() == 1);
        CHECK(handoff.signals[0].semaphore == (consumeOnGraphics ? nativeGraphics.progress.semaphore : test.impl.presentation.spareProgress));
        const uint64_t acquireConsumed =
            consumeOnGraphics ? test.impl.presentation.graphicsAcquireConsumed : test.impl.presentation.spareAcquireConsumed.load();
        CHECK(handoff.signals[0].value == acquireConsumed);
        if (consumeOnGraphics)
        {
            const SubmitCall& later = present.submits[firstSubmit + 1];
            CHECK(later.signals.empty());
        }
        const SubmitCall& work = present.submits[computeSubmit];
        CHECK(work.queue == nativeCompute.native);
        REQUIRE(work.waits.size() == 1);
        CHECK(work.waits[0].semaphore == handoff.signals[0].semaphore);
        CHECK(work.waits[0].value == handoff.signals[0].value);
        CHECK((work.waits[0].stageMask & VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT) != 0);
        const auto& graphicsWaits = present.submits[computeSubmit + 1].waits;
        REQUIRE(graphicsWaits.size() == (consumeOnGraphics ? 1u : 2u));
        REQUIRE(work.signals.size() == 1);
        CHECK(graphicsWaits[0].semaphore == work.signals[0].semaphore);
        CHECK(graphicsWaits[0].value == work.signals[0].value);
        if (!consumeOnGraphics)
        {
            CHECK(graphicsWaits[1].semaphore == handoff.signals[0].semaphore);
            CHECK(graphicsWaits[1].value == handoff.signals[0].value);
            CHECK(graphicsWaits[1].stageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
        }
        CHECK(present.submits[computeSubmit + 2].waits.empty());

        bool detected = false;
        const std::string imageHandle = std::format("{:#x}", reinterpret_cast<uint64_t>(state.current.images[state.imageIndex].image));
        const std::string imageObject = std::format(" [VkImage {}]", imageHandle);
        for (const std::string& message : messages.take())
        {
            const bool syncHazard = message.starts_with("SYNC-HAZARD-") && message.contains(imageHandle);
            const bool missingAcquire = message.starts_with(kMissingAcquireDiagnostic) && message.contains(imageObject);
            if (repeated && deferHandoff && (syncHazard || missingAcquire) && message.contains("vkQueueSubmit2"))
            {
                detected = true;
            }
            else
            {
                FAIL_CHECK(message);
            }
        }
        if (repeated && deferHandoff)
        {
            CHECK(detected);
            REQUIRE(present.unorderedSubmit.has_value());
        }
        CHECK(test.device.wait(toGraphics[0], UINT64_MAX));
        CHECK(test.device.completedValue(*fence) == toGraphics[0].value);
    }
    CHECK(repeated);
    test.device.destroy(*fence);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan waits for both graphics and spare acquire progress in one Compute batch", "[vulkan]")
{
    TestDevice test;
    Swapchain first = makeSwapchain(test.device, describe());
    Swapchain second = makeSwapchain(test.device, describe(2, 1));
    const Result<Fence> done = test.device.createFence(0, "test.swapchain.computeDone");
    REQUIRE(done.has_value());
    const std::array toGraphics{ FenceValue{ *done, 1 } };
    Queue graphics = test.device.queue(QueueType::Graphics);
    Queue compute = test.device.queue(QueueType::Compute);
    const QueueImpl& nativeGraphics = QueueImpl::of(graphics);
    AcquireProbe acquire(test.impl);
    PresentProbe present(test.impl);
    {
        const Frame frame(test.device);
        const Texture a = first.acquire();
        REQUIRE(a.bits != 0);
        const VkSemaphore acquireA = acquire.acquireSemaphore;
        graphics.submit({});

        const Texture b = second.acquire();
        REQUIRE(b.bits != 0);
        const VkSemaphore acquireB = acquire.acquireSemaphore;
        CommandList list = test.device.acquireCommandList(QueueType::Compute, "test.swapchain.computeBoth");
        const std::array barriers{
            TextureBarrier{ .texture = a,
                            .srcStage = Stage::ComputeShader,
                            .dstStage = Stage::ComputeShader,
                            .oldLayout = Layout::Undefined,
                            .newLayout = Layout::General },
            TextureBarrier{ .texture = b,
                            .srcStage = Stage::ComputeShader,
                            .dstStage = Stage::ComputeShader,
                            .oldLayout = Layout::Undefined,
                            .newLayout = Layout::General },
        };
        list.barrier({}, {}, barriers);
        list.end();
        compute.submit({ &list, 1 }, {}, toGraphics);

        REQUIRE(present.submits.size() == 3);
        const SubmitCall& graphicsDrain = present.submits[0];
        const SubmitCall& spareHandoff = present.submits[1];
        const SubmitCall& computeWork = present.submits[2];
        CHECK(graphicsDrain.queue == nativeGraphics.native);
        CHECK(spareHandoff.queue == test.impl.presentation.spareQueue);
        CHECK(computeWork.queue == QueueImpl::of(compute).native);
        REQUIRE(graphicsDrain.waits.size() == 1);
        REQUIRE(spareHandoff.waits.size() == 1);
        CHECK(graphicsDrain.waits[0].semaphore == acquireA);
        CHECK(spareHandoff.waits[0].semaphore == acquireB);
        REQUIRE(graphicsDrain.signals.size() == 1);
        REQUIRE(spareHandoff.signals.size() == 1);
        CHECK(graphicsDrain.signals[0].semaphore == nativeGraphics.progress.semaphore);
        CHECK(spareHandoff.signals[0].semaphore == test.impl.presentation.spareProgress);
        CHECK(graphicsDrain.signals[0].value > 0);
        CHECK(spareHandoff.signals[0].value > 0);

        VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        if ((CommandListImpl::of(list).native.familyFlags & VK_QUEUE_GRAPHICS_BIT) != 0)
        {
            stages |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        }
        REQUIRE(computeWork.waits.size() == 2);
        for (const auto& progress : { graphicsDrain.signals[0], spareHandoff.signals[0] })
        {
            const auto wait = std::ranges::find(computeWork.waits, progress.semaphore, &VkSemaphoreSubmitInfo::semaphore);
            REQUIRE(wait != computeWork.waits.end());
            CHECK(wait->value == progress.value);
            CHECK(wait->stageMask == stages);
        }

        submitClear(test.device, a, Stage::ColorAttachment, Layout::General, toGraphics);
        submitClear(test.device, b, Stage::ColorAttachment, Layout::General);
        graphics.present(first);
        graphics.present(second);
    }
    test.device.destroy(*done);
    test.device.destroy(second);
    test.device.destroy(first);
}

TEST_CASE("Vulkan leaves a pending acquire out of unrelated compute submissions", "[vulkan]")
{
    requireUnsharedPresentationQueues();
    if (vulkan::debugSelection().syncValidation)
    {
        SKIP("the unrelated compute submission is probed without synchronization validation");
    }
    TestDevice test(Presentation::Required, /*validationTracker=*/false);
    Swapchain swapchain = makeSwapchain(test.device, describe());
    const Result<Fence> fence = test.device.createFence(0, "test.swapchain.unrelatedComputeDone");
    REQUIRE(fence.has_value());
    const std::array toGraphics{ FenceValue{ *fence, 1 } };
    PresentProbe present(test.impl);
    Queue compute = test.device.queue(QueueType::Compute);
    Queue graphics = test.device.queue(QueueType::Graphics);
    {
        const Frame frame(test.device);
        REQUIRE(swapchain.acquire().bits != 0);
        CommandList list = test.device.acquireCommandList(QueueType::Compute, "test.swapchain.unrelatedCompute");
        list.end();
        compute.submit({ &list, 1 }, {}, toGraphics);
        REQUIRE(present.submits.size() == 1);
        CHECK(present.submits[0].queue == QueueImpl::of(compute).native);
        CHECK(present.submits[0].waits.empty());
        REQUIRE(present.submits[0].commandBuffers.size() == 1);
        CHECK(present.submits[0].commandBuffers[0].commandBuffer == CommandListImpl::of(list).native.commands);
        graphics.submit({}, toGraphics);
        graphics.present(swapchain);
    }
    test.device.destroy(*fence);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan swapchain barriers add the acquire stage only on graphics-capable queue families", "[vulkan]")
{
    bool withoutGraphics = false;
    SECTION("Compute uses the selected family flags")
    {
    }
    SECTION("Compute uses family flags without graphics support")
    {
        withoutGraphics = true;
    }

    TestDevice test;
    if (!test.impl.validationLayer)
    {
        SKIP("the swapchain handoff requires the Khronos validation layer");
    }
    Swapchain swapchain = makeSwapchain(test.device, describe());
    const Result<Fence> fence = test.device.createFence(0, "test.swapchain.handoff");
    REQUIRE(fence.has_value());
    const std::array toCompute{ FenceValue{ *fence, 1 } };
    const std::array toGraphics{ FenceValue{ *fence, 2 } };
    Queue graphics = test.device.queue(QueueType::Graphics);
    Queue compute = test.device.queue(QueueType::Compute);
    const VkQueueFlags selectedFlags = QueueImpl::of(compute).slot.familyFlags;

    {
        const Frame frame(test.device);
        const Texture image = swapchain.acquire();
        REQUIRE(image.bits != 0);
        const SwapchainImpl& state = SwapchainImpl::of(swapchain);
        ImageBarrierProbe barriers(test.impl, state.current.images[state.imageIndex].image);

        CommandList first = test.device.acquireCommandList(QueueType::Graphics, "test.swapchain.toCompute");
        test::transition(first, image, Layout::Undefined, Layout::ColorAttachment);
        test::transition(first, image, Layout::ColorAttachment, Layout::General);
        first.end();
        graphics.submit({ &first, 1 }, {}, toCompute);

        CommandList handoff = test.device.acquireCommandList(QueueType::Compute, "test.swapchain.compute");
        {
            // All current queues come from a graphics-capable family. Vary the lowering input while keeping
            // the real command pool and queue so validation still sees a valid handoff and present.
            VkQueueFlags& flags = CommandListImpl::of(handoff).native.familyFlags;
            const Patch<VkQueueFlags> familyFlags(flags, withoutGraphics ? flags & ~VK_QUEUE_GRAPHICS_BIT : flags);
            test::transition(handoff, image, Layout::General, Layout::General);
        }
        handoff.end();
        compute.submit({ &handoff, 1 }, toCompute, toGraphics);

        CommandList back = test.device.acquireCommandList(QueueType::Graphics, "test.swapchain.toPresent");
        test::transition(back, image, Layout::General, Layout::Present);
        back.end();
        graphics.submit({ &back, 1 }, toGraphics);
        graphics.present(swapchain);

        REQUIRE(barriers.sourceStages.size() == 4);
        const auto hasAcquireStage = [&](size_t index) { return (barriers.sourceStages[index] & VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT) != 0; };
        CHECK(hasAcquireStage(0));
        CHECK(hasAcquireStage(1));
        CHECK(hasAcquireStage(2) == (!withoutGraphics && (selectedFlags & VK_QUEUE_GRAPHICS_BIT) != 0));
        CHECK(hasAcquireStage(3));
    }
    test.device.destroy(*fence);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan retires work from a destroyed swapchain before reusing its window", "[vulkan]")
{
    TestDevice test;
    const SwapchainDesc desc = describe();
    Swapchain first = makeSwapchain(test.device, desc);
    const SwapchainImpl& firstState = SwapchainImpl::of(first);
    const VkSwapchainKHR oldHandle = firstState.current.handle;
    const VkSurfaceKHR windowSurface = firstState.surface;
    const Extent2D extent = firstState.core.extent;
    SurfaceProbe surface(test.impl);
    PresentProbe present(test.impl);
    RetirementProbe retirement(test.impl);
    SwapchainDestroyProbe destroyed(test.impl, oldHandle, windowSurface);
    const auto replace = [&]() {
        const size_t submits = present.submits.size();
        const size_t waits = retirement.semaphoreWaits;
        const Swapchain replacement = makeSwapchain(test.device, desc);
        CHECK(present.submits.size() == submits);
        CHECK(retirement.semaphoreWaits == waits);
        CHECK(surface.oldSwapchain == oldHandle);
        CHECK(SwapchainImpl::of(replacement).surface == windowSurface);
        CHECK(destroyed.swapchainDestroys == 0);
        CHECK(destroyed.surfaceDestroys == 0);
        return replacement;
    };
    SECTION("the swapchain has a present in the open frame")
    {
        VkFence lastPresent = VK_NULL_HANDLE;
        Swapchain replacement;
        {
            const Frame frame(test.device);
            presentInFrame(test.device, first);
            REQUIRE(present.presents.size() == 1);
            lastPresent = present.presents.back().fence;
            test.device.destroy(first);
            replacement = replace();
        }

        // Wait for the real frame and fence, then test each condition independently while the other one passes.
        REQUIRE(vulkan::waitSemaphore(test.impl, test.impl.frames.semaphore(), test.impl.core.frameNumber(), UINT64_MAX, "the test"));
        REQUIRE(test.impl.vkd.vkWaitForFences(test.impl.device, 1, &lastPresent, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
        retirement.framePending = true;
        replacement.resize(extent);
        CHECK(destroyed.swapchainDestroys == 0);
        retirement.framePending = false;
        retirement.presentPending = lastPresent;
        replacement.resize(extent);
        CHECK(destroyed.swapchainDestroys == 0);
        retirement.presentPending = VK_NULL_HANDLE;
        replacement.resize(extent);
        CHECK(destroyed.swapchainDestroys == 1);
        CHECK(destroyed.surfaceDestroys == 0);
        presentFrame(test.device, replacement);
        const VkFence replacementPresent = present.presents.back().fence;
        REQUIRE(test.impl.vkd.vkWaitForFences(test.impl.device, 1, &replacementPresent, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
        REQUIRE(test.impl.vkd.vkDeviceWaitIdle(test.impl.device) == VK_SUCCESS);
        test.device.destroy(replacement);
        CHECK(destroyed.swapchainDestroys == 1);
        CHECK(destroyed.surfaceDestroys == 1);
    }
    SECTION("replacement succeeds while the destroyed swapchain's acquire is in the open frame")
    {
        if (!test.impl.validationLayer)
        {
            SKIP("checking the open-frame replacement for validation messages requires the Khronos validation layer");
        }
        MessageCollection messages(test.impl);
        AcquireProbe acquire(test.impl);
        Swapchain replacement;
        {
            const Frame frame(test.device);
            REQUIRE(first.acquire().bits != 0);
            test.device.destroy(first);
            replacement = replace();
            CHECK(present.submits.empty());
            CHECK(retirement.semaphoreWaits == 0);
        }
        REQUIRE(present.submits.size() == 1);
        CHECK(present.submits[0].commandBuffers.size() == 1);
        REQUIRE(present.submits[0].waits.size() == 1);
        CHECK(present.submits[0].waits[0].semaphore == acquire.acquireSemaphore);
        REQUIRE_FALSE(present.submits[0].signals.empty());
        CHECK(present.submits[0].signals[0].semaphore == test.impl.frames.semaphore());

        presentFrame(test.device, replacement);
        const VkFence replacementPresent = present.presents.back().fence;
        REQUIRE(test.impl.vkd.vkWaitForFences(test.impl.device, 1, &replacementPresent, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
        REQUIRE(test.impl.vkd.vkDeviceWaitIdle(test.impl.device) == VK_SUCCESS);
        replacement.resize(extent);
        CHECK(destroyed.swapchainDestroys == 1);
        CHECK(destroyed.surfaceDestroys == 0);
        test.device.destroy(replacement);
        CHECK(destroyed.swapchainDestroys == 1);
        CHECK(destroyed.surfaceDestroys == 1);
        for (const std::string& message : messages.take())
        {
            FAIL_CHECK(message);
        }
    }
    SECTION("the frame signal consumes the acquire of a destroyed swapchain")
    {
        {
            const Frame frame(test.device);
            REQUIRE(first.acquire().bits != 0);
            test.device.destroy(first);
        }
        REQUIRE(present.submits.size() == 1);
        const QueueImpl& graphics = QueueImpl::of(test.device.queue(QueueType::Graphics));
        CHECK(present.submits[0].queue == graphics.native);
        CHECK(present.submits[0].commandBuffers.size() == 1);
        REQUIRE(present.submits[0].waits.size() == 1);
        CHECK(present.submits[0].waits[0].stageMask == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
        REQUIRE(present.submits[0].signals.size() == 2);
        CHECK(present.submits[0].signals[0].semaphore == test.impl.frames.semaphore());
        CHECK(present.submits[0].signals[1].semaphore == graphics.progress.semaphore);
        CHECK(test.impl.presentation.graphicsAcquireConsumed == present.submits[0].signals[1].value);
    }
}

TEST_CASE("Vulkan counts one WSI create when taking over a retained surface", "[vulkan]")
{
    OwnedWindow window;
    TestDevice test;
    const SwapchainDesc desc{ .nativeSurface = window.handle, .format = kSdrFormat };
    const Swapchain original = makeSwapchain(test.device, desc);
    const SwapchainImpl& state = SwapchainImpl::of(original);
    const VkSwapchainKHR oldHandle = state.current.handle;
    const VkSurfaceKHR oldSurface = state.surface;
    Swapchain replacement;
    {
        const Frame frame(test.device);
        presentInFrame(test.device, original);
        test.device.destroy(original);

        SurfaceProbe surface(test.impl);
        const uint64_t before = test.device.counters().nativeCreateCalls;
        replacement = makeSwapchain(test.device, desc);
        REQUIRE(surface.createCalls == 1);
        CHECK(surface.oldSwapchain == oldHandle);
        CHECK(SwapchainImpl::of(replacement).surface == oldSurface);
        CHECK(surface.surfaceCreateCalls == 0);
        CHECK(surface.nativeCreateCallsAtImageQuery - before == surface.createCalls);
    }
    test.device.destroy(replacement);
}

TEST_CASE("Vulkan destroys an idle retained swapchain when its window is reused", "[vulkan]")
{
    TestDevice test;
    const SwapchainDesc desc = describe();
    Swapchain swapchain = makeSwapchain(test.device, desc);
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);
    const VkSwapchainKHR oldHandle = state.current.handle;
    SwapchainDestroyProbe destroyed(test.impl, oldHandle, state.surface);
    VkFence lastPresent = VK_NULL_HANDLE;
    {
        const Frame frame(test.device);
        presentInFrame(test.device, swapchain);
        REQUIRE(state.current.lastPresentId == 1);
        lastPresent = state.current.presents.back().fence;
        test.device.destroy(swapchain);
    }
    REQUIRE(test.impl.vkd.vkWaitForFences(test.impl.device, 1, &lastPresent, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    // Cycling back to this frame slot waits for the frame timeline and releases its non-WSI objects, on Android all.
    for (uint32_t i = 0; i < test.impl.core.framesInFlight(); ++i)
    {
        const Frame frame(test.device);
    }
#if defined(__ANDROID__)
    CHECK(test.impl.presentation.swapchains.empty());
    CHECK(destroyed.swapchainDestroys == 1);
    CHECK(destroyed.surfaceDestroys == 1);
#else
    REQUIRE(test.impl.presentation.swapchains.size() == 1);
    const SwapchainImpl& retained = *test.impl.presentation.swapchains.front();
    CHECK(retained.retired);
    CHECK(retained.current.handle == oldHandle);
    CHECK(retained.current.images.empty());
    CHECK(retained.current.acquirePool.empty());
    CHECK(destroyed.swapchainDestroys == 0);
    CHECK(destroyed.surfaceDestroys == 0);
#endif

    SurfaceProbe surface(test.impl);
    const Swapchain replacement = makeSwapchain(test.device, desc);
    CHECK(destroyed.swapchainDestroys == 1);
    CHECK(destroyed.surfaceDestroys == 1);
    CHECK(surface.surfaceCreateCalls == 1);
    CHECK(surface.createCalls == 1);
    CHECK(surface.oldSwapchain == VK_NULL_HANDLE);
    presentFrame(test.device, replacement);
}

TEST_CASE("Vulkan refuses a retry after a failed takeover until the retired swapchain's work passes", "[vulkan]")
{
    TestDevice test;
    const SwapchainDesc desc = describe();
    const Swapchain swapchain = makeSwapchain(test.device, desc);
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);
    const VkSwapchainKHR original = state.current.handle;
    SurfaceProbe surface(test.impl);
    SwapchainDestroyProbe destroyed(test.impl, original, state.surface);
    VkFence lastPresent = VK_NULL_HANDLE;
    {
        const Frame frame(test.device);
        presentInFrame(test.device, swapchain);
        REQUIRE(state.current.lastPresentId != 0);
        lastPresent = state.current.presents.back().fence;
        test.device.destroy(swapchain);

        surface.failCreate = true;
        const Result<Swapchain> failed = test.device.createSwapchain(desc);
        REQUIRE_FALSE(failed.has_value());
        CHECK(failed.error().category == ErrorCategory::DriverFailure);
        CHECK(failed.error().message.contains("vkCreateSwapchainKHR"));
        CHECK(surface.createCalls == 1);
        CHECK(surface.oldSwapchain == original);
        CHECK(surface.surfaceCreateCalls == 0);

        surface.failCreate = false;
        checkUnsupported(test.device, desc, "retired swapchains still hold the window");
        CHECK(surface.createCalls == 1);
        CHECK(surface.surfaceCreateCalls == 0);
        CHECK(destroyed.swapchainDestroys == 0);
        CHECK(destroyed.surfaceDestroys == 0);
    }

    REQUIRE(vulkan::waitSemaphore(test.impl, test.impl.frames.semaphore(), test.impl.core.frameNumber(), kTestWaitNs, "the test"));
    REQUIRE(test.impl.vkd.vkWaitForFences(test.impl.device, 1, &lastPresent, VK_TRUE, kTestWaitNs) == VK_SUCCESS);
    const Swapchain replacement = makeSwapchain(test.device, desc);
    CHECK(destroyed.swapchainDestroys == 1);
    CHECK(destroyed.surfaceDestroys == 1);
    CHECK(surface.createCalls == 2);
    CHECK(surface.surfaceCreateCalls == 1);
    CHECK(surface.oldSwapchain == VK_NULL_HANDLE);
    presentFrame(test.device, replacement);
    test.device.destroy(replacement);
}

TEST_CASE("Vulkan releases a retained swapchain after its window is destroyed", "[vulkan]")
{
    OwnedWindow window;
    TestDevice test;
    if (!test.impl.validationLayer)
    {
        SKIP("checking retained swapchain destruction after its window is gone requires the Khronos validation layer");
    }
    MessageCollection messages(test.impl);
    Swapchain swapchain = makeSwapchain(test.device, { .nativeSurface = window.handle, .format = kSdrFormat, .label = "test.vulkan.swapchain" });
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);
    SwapchainDestroyProbe destroyed(test.impl, state.current.handle, state.surface);
    {
        const Frame frame(test.device);
        presentInFrame(test.device, swapchain);
        REQUIRE(state.current.lastPresentId == 1);
        test.device.destroy(swapchain);
        REQUIRE(test.impl.presentation.swapchains.size() == 1);
        CHECK(test.impl.presentation.swapchains.front()->retired);
    }
    REQUIRE(vulkan::waitSemaphore(test.impl, test.impl.frames.semaphore(), test.impl.core.frameNumber(), UINT64_MAX, "the test"));
    window.destroy();
    CHECK(destroyed.swapchainDestroys == 0);
    CHECK(destroyed.surfaceDestroys == 0);

    destroyed.keepThroughDeviceDestruction();
    messages.destroyWithMessages(test);
    CHECK(destroyed.swapchainDestroys == 1);
    CHECK(destroyed.surfaceDestroys == 1);
    for (const std::string& message : messages.take())
    {
        FAIL_CHECK(message);
    }
}

TEST_CASE("Vulkan does not take over a retained surface whose frames have passed", "[vulkan]")
{
    bool completeDuringWait = false;
    SECTION("the present completes during the wait")
    {
        completeDuringWait = true;
    }
    SECTION("the present stays pending")
    {
    }

    std::optional<OwnedWindow> window(std::in_place);
    TestDevice test;
    SwapchainDesc desc{ .nativeSurface = window->handle, .format = kSdrFormat, .label = "test.vulkan.swapchain" };
    const Swapchain swapchain = makeSwapchain(test.device, desc);
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);
    const VkSwapchainKHR oldHandle = state.current.handle;
    const VkSurfaceKHR oldSurface = state.surface;
    const PFN_vkWaitForFences nativeWait = test.impl.vkd.vkWaitForFences;
    SwapchainDestroyProbe destroyed(test.impl, oldHandle, oldSurface);
    std::optional<PresentFenceProbe> present;
    VkFence presentFence = VK_NULL_HANDLE;
    {
        const Frame frame(test.device);
        presentInFrame(test.device, swapchain);
        REQUIRE(state.current.lastPresentId == 1);
        presentFence = state.current.presents.back().fence;
        present.emplace(test.impl, presentFence);
        test.device.destroy(swapchain);
    }
    // Waiting for the frame that held the destroy also retires every earlier frame in flight.
    REQUIRE(vulkan::waitSemaphore(test.impl, test.impl.frames.semaphore(), test.impl.core.frameNumber(), kTestWaitNs, "the test"));
    // Complete the real fence while its window lives. Only the backend's view of this fence stays pending.
    REQUIRE(nativeWait(test.impl.device, 1, &presentFence, VK_TRUE, kTestWaitNs) == VK_SUCCESS);
    auto& entries = test.impl.presentation.swapchains;
    REQUIRE(entries.size() == 1);
    CHECK(entries.front()->retired);
    CHECK(entries.front()->current.handle == oldHandle);
    CHECK(destroyed.swapchainDestroys == 0);
    CHECK(destroyed.surfaceDestroys == 0);

    window->destroy();
    window.emplace();
    desc.nativeSurface = window->handle;
    // Simulate Win32 recycling the HWND by giving the retained entry the new window's lookup key.
    // Its VkSurfaceKHR still belongs to the destroyed window.
    entries.front()->core.surface = desc.nativeSurface;
    SurfaceProbe surface(test.impl);
    surface.deadSurface = oldSurface;
    present->completeOnWait = completeDuringWait;

    Result<Swapchain> replacement = test.device.createSwapchain(desc);
    CHECK(present->longestWait > 0);
    CHECK(present->longestWait <= 1'000'000'000);
    CHECK(surface.deadSurfaceQueries == 0);
    if (!completeDuringWait)
    {
        CHECK(surface.surfaceCreateCalls == 0);
        CHECK(surface.createCalls == 0);
        CHECK(destroyed.swapchainDestroys == 0);
        CHECK(destroyed.surfaceDestroys == 0);
        REQUIRE_FALSE(replacement.has_value());
        CAPTURE(replacement.error().message);
        CHECK(replacement.error().category == ErrorCategory::Unsupported);
        CHECK(replacement.error().message.contains("present"));
        REQUIRE(entries.size() == 1);
        CHECK(entries.front()->retired);
        CHECK(entries.front()->current.handle == oldHandle);
        CHECK(entries.front()->surface == oldSurface);

        present->pending = false;
        replacement = test.device.createSwapchain(desc);
    }

    CHECK(destroyed.swapchainDestroys == 1);
    CHECK(destroyed.surfaceDestroys == 1);
    CHECK(surface.surfaceCreateCalls == 1);
    CHECK(surface.createCalls == 1);
    CHECK(surface.oldSwapchain == VK_NULL_HANDLE);
    INFO((replacement ? "ok" : replacement.error().message));
    REQUIRE(replacement.has_value());
    present.reset();
    presentFrame(test.device, *replacement);
    test.device.destroy(*replacement);
}

TEST_CASE("Vulkan rejects a retained surface when querying its frame progress fails", "[vulkan]")
{
    VkResult queryResult = VK_ERROR_OUT_OF_HOST_MEMORY;
    ErrorCategory category = ErrorCategory::OutOfMemory;
    SECTION("the frame query runs out of host memory")
    {
    }
    SECTION("the frame query reports device loss")
    {
        queryResult = VK_ERROR_DEVICE_LOST;
        category = ErrorCategory::DriverFailure;
    }

    std::optional<OwnedWindow> window(std::in_place);
    TestDevice test;
    SwapchainDesc desc{ .nativeSurface = window->handle, .format = kSdrFormat, .label = "test.vulkan.retainedSurface" };
    const Swapchain swapchain = makeSwapchain(test.device, desc);
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);
    const VkSwapchainKHR oldHandle = state.current.handle;
    const VkSurfaceKHR oldSurface = state.surface;
    VkFence presentFence = VK_NULL_HANDLE;
    {
        const Frame frame(test.device);
        presentInFrame(test.device, swapchain);
        presentFence = state.current.presents.back().fence;
        test.device.destroy(swapchain);
    }
    REQUIRE(vulkan::waitSemaphore(test.impl, test.impl.frames.semaphore(), test.impl.core.frameNumber(), kTestWaitNs, "the test"));
    REQUIRE(test.impl.vkd.vkWaitForFences(test.impl.device, 1, &presentFence, VK_TRUE, kTestWaitNs) == VK_SUCCESS);
    auto& entries = test.impl.presentation.swapchains;
    REQUIRE(entries.size() == 1);
    REQUIRE(entries.front().get() == &state);
    REQUIRE(state.retired);
    const uint64_t retiredFrame = state.current.retiredFrame;
    const uint64_t deferredRetirements = state.current.deferredRetirements;

    window->destroy();
    window.emplace();
    desc.nativeSurface = window->handle;
    // The retained VkSurfaceKHR still names the destroyed window after Win32 reuses the lookup key.
    entries.front()->core.surface = desc.nativeSurface;
    SurfaceProbe surface(test.impl);
    surface.deadSurface = oldSurface;
    SwapchainDestroyProbe destroyed(test.impl, oldHandle, oldSurface);
    RetirementProbe retirement(test.impl);
    retirement.frameQueryResult = queryResult;

    const Result<Swapchain> failed = test.device.createSwapchain(desc);
    CHECK(retirement.frameQueries == 1);
    CHECK(surface.capabilityQueries == 0);
    CHECK(surface.deadSurfaceQueries == 0);
    CHECK(surface.surfaceCreateCalls == 0);
    CHECK(surface.createCalls == 0);
    CHECK(destroyed.swapchainDestroys == 0);
    CHECK(destroyed.surfaceDestroys == 0);
    REQUIRE_FALSE(failed.has_value());
    CHECK(failed.error().category == category);
    CHECK(failed.error().message.contains("vkGetSemaphoreCounterValue"));
    CHECK(failed.error().message.contains(vulkan::resultName(queryResult)));
    REQUIRE(entries.size() == 1);
    REQUIRE(entries.front().get() == &state);
    CHECK(state.retired);
    CHECK(state.surface == oldSurface);
    CHECK(state.current.handle == oldHandle);
    CHECK(state.current.retiredFrame == retiredFrame);
    CHECK(state.current.deferredRetirements == deferredRetirements);

    retirement.frameQueryResult = VK_SUCCESS;
    const Swapchain replacement = makeSwapchain(test.device, desc);
    CHECK(surface.oldSwapchain == VK_NULL_HANDLE);
    CHECK(surface.surfaceCreateCalls == 1);
    CHECK(destroyed.swapchainDestroys == 1);
    CHECK(destroyed.surfaceDestroys == 1);
    test.device.destroy(replacement);
}

TEST_CASE("Vulkan acquire does not wait on a present blocked by the window thread", "[vulkan]")
{
    TestDevice test;
    Swapchain first = makeSwapchain(test.device, describe());
    Swapchain second = makeSwapchain(test.device, describe(2, 1));
    Queue graphics = test.device.queue(QueueType::Graphics);
    PresentProbe submissions(test.impl);
    PresentCheckpoint present(test.impl, first);
    {
        const Frame frame(test.device);
        const Texture firstImage = first.acquire();
        REQUIRE(firstImage.bits != 0);
        submitClear(test.device, firstImage);

        Texture secondImage;
        bool sawPresent = false;
        std::jthread windowThread([&] {
            sawPresent = waitUntil([&] { return present.entered(); });
            if (sawPresent)
            {
                secondImage = second.acquire();
            }
            present.reach();
        });
        graphics.present(first);
        const bool reachedAfterPresent = present.waitForCheckpoint();
        windowThread.join();

        CHECK(sawPresent);
        CHECK(reachedAfterPresent);
        CHECK(present.reachedInPresent);
        REQUIRE(secondImage.bits != 0);
        const auto& acquires = SwapchainImpl::of(second).current.acquirePool;
        REQUIRE_FALSE(acquires.empty());
        const VkSemaphore acquire = acquires.back().semaphore;
        const size_t nextSubmit = submissions.submits.size();
        submitClear(test.device, secondImage);
        graphics.present(second);

        REQUIRE(submissions.submits.size() > nextSubmit);
        const auto& waits = submissions.submits[nextSubmit].waits;
        CHECK(std::ranges::any_of(waits, [acquire](const auto& wait) { return wait.semaphore == acquire; }));
    }
    test.device.destroy(second);
    test.device.destroy(first);
}

TEST_CASE("Vulkan acquire on the window's own thread does not wait on a present paused on a worker", "[vulkan]")
{
    OwnedWindow window;
    TestDevice test;
    Swapchain first = makeSwapchain(test.device, { .nativeSurface = test::surface(), .format = kSdrFormat, .imageCount = 2, .maxLatency = 1 });
    Swapchain second = makeSwapchain(test.device, { .nativeSurface = window.handle, .format = kSdrFormat, .imageCount = 2, .maxLatency = 1 });
    Queue graphics = test.device.queue(QueueType::Graphics);
    {
        const Frame frame(test.device);
        REQUIRE(first.acquire() != Texture{});
        // The checkpoint times out and returns without entering Win32 WSI if acquire waits for present.
        PresentCheckpoint present(test.impl, first, PresentCheckpoint::Completion::OutOfDate);
        std::jthread render([&] { graphics.present(first); });
        const bool entered = waitUntil([&] { return present.entered(); });
        const Texture image = entered ? second.acquire() : Texture{};
        present.reach();
        render.join();

        REQUIRE(entered);
        REQUIRE(present.reachedInPresent);
        REQUIRE(image != Texture{});
        graphics.present(second);
    }
    test.device.destroy(second);
    test.device.destroy(first);
}

TEST_CASE("Vulkan Compute submits from the window's thread do not wait on a blocked present", "[vulkan]")
{
    OwnedWindow window;
    TestDevice test;
    Swapchain first = makeSwapchain(test.device, { .nativeSurface = window.handle, .format = kSdrFormat });
    Swapchain second = makeSwapchain(test.device, describe(2, 1));
    const Result<Fence> done = test.device.createFence(0, "test.swapchain.computeDone");
    REQUIRE(done.has_value());
    const std::array toGraphics{ FenceValue{ *done, 1 } };
    Queue graphics = test.device.queue(QueueType::Graphics);
    Queue compute = test.device.queue(QueueType::Compute);
    {
        const Frame frame(test.device);
        REQUIRE(first.acquire().bits != 0);
        PresentCheckpoint present(test.impl, first, PresentCheckpoint::Completion::OutOfDate);
        std::jthread render([&] { graphics.present(first); });
        REQUIRE(waitUntil([&] { return present.entered(); }));

        // Acquiring B after A's signal submission leaves B's acquire pending for the Compute handoff.
        const Texture image = second.acquire();
        REQUIRE(image.bits != 0);
        const TextureBarrier barrier{
            .texture = image, .srcStage = Stage::ComputeShader, .dstStage = Stage::ComputeShader, .oldLayout = Layout::Undefined, .newLayout = Layout::General
        };
        CommandList list = test.device.acquireCommandList(QueueType::Compute, "test.swapchain.compute");
        list.barrier({}, {}, { &barrier, 1 });
        list.end();
        compute.submit({ &list, 1 }, {}, toGraphics);
        present.reach();
        render.join();
        CHECK(present.reachedInPresent);
        CHECK(present.presentedQueue == QueueImpl::of(graphics).native);
        REQUIRE(present.windowSubmits.size() == 2);
        CHECK(present.windowSubmits[0] == test.impl.presentation.spareQueue);
        CHECK(present.windowSubmits[0] != present.presentedQueue);
        CHECK(present.windowSubmits[1] == QueueImpl::of(compute).native);

        submitClear(test.device, image, Stage::ColorAttachment, Layout::General, toGraphics);
        graphics.present(second);
    }
    test.device.destroy(*done);
    test.device.destroy(second);
    test.device.destroy(first);
}

TEST_CASE("Vulkan texture creation on the window's thread does not wait on a blocked present", "[vulkan]")
{
    const vulkan::ForceGraphicsQueueCount count(2);
    OwnedWindow window;
    TestDevice test;
    Swapchain swapchain = makeSwapchain(test.device, { .nativeSurface = window.handle, .format = kSdrFormat });
    Queue graphics = test.device.queue(QueueType::Graphics);
    const VkQueue nativeGraphics = QueueImpl::of(graphics).native;
    const VkQueue spare = test.impl.presentation.spareQueue;
    REQUIRE(spare != nativeGraphics);
    REQUIRE(test.impl.upload.native == spare);
    REQUIRE(test.impl.presentation.spareSubmitLock != nullptr);
    CHECK(test.impl.upload.submitLock == test.impl.presentation.spareSubmitLock);
    for (const QueueType type : { QueueType::Compute, QueueType::Copy })
    {
        const QueueImpl& queue = QueueImpl::of(test.device.queue(type));
        CHECK(queue.native == spare);
        CHECK(queue.submitLock == test.impl.presentation.spareSubmitLock);
    }
    {
        const Frame frame(test.device);
        REQUIRE(swapchain.acquire().bits != 0);
        PresentCheckpoint present(test.impl, swapchain, PresentCheckpoint::Completion::OutOfDate);
        BoundedUploadWait wait(test.impl);
        std::jthread render([&] { graphics.present(swapchain); });
        REQUIRE(waitUntil([&] { return present.entered(); }));

        const Result<Texture> texture = test.device.createTexture({ .format = Format::RGBA8Unorm, .extent = { 8, 8, 1 }, .usage = TextureUsage::Sampled });
        present.reach();
        render.join();
        CHECK(present.reachedInPresent);
        CHECK(present.presentedQueue == nativeGraphics);
        REQUIRE(present.windowSubmits.size() == 1);
        CHECK(present.windowSubmits[0] == spare);
        INFO((texture ? "ok" : texture.error().message));
        REQUIRE(texture.has_value());
        CHECK(wait.waits == 1);
        test.device.destroy(*texture);
    }
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan destroy finishes during a blocked present and a Compute submit paused before the spare lock", "[vulkan]")
{
    TestDevice test;
    REQUIRE(test.impl.presentation.spareSubmitLock != nullptr);
    Swapchain first = makeSwapchain(test.device, describe());
    Swapchain second = makeSwapchain(test.device, describe(2, 1));
    Swapchain destroyed = makeSwapchain(test.device, describe(2, 2));
    const Result<Fence> done = test.device.createFence(0, "test.swapchain.computeDone");
    REQUIRE(done.has_value());
    const std::array toGraphics{ FenceValue{ *done, 1 } };
    Queue graphics = test.device.queue(QueueType::Graphics);
    Queue compute = test.device.queue(QueueType::Compute);
    PresentCheckpoint present(test.impl, first, PresentCheckpoint::Completion::OutOfDate);
    {
        const Frame frame(test.device);
        const Texture firstImage = first.acquire();
        REQUIRE(firstImage.bits != 0);
        submitClear(test.device, firstImage);
        const Texture secondImage = second.acquire();
        REQUIRE(secondImage.bits != 0);
        REQUIRE(destroyed.acquire().bits != 0);

        CommandList list = test.device.acquireCommandList(QueueType::Compute, "test.swapchain.compute");
        const TextureBarrier barrier{ .texture = secondImage,
                                      .srcStage = Stage::ComputeShader,
                                      .dstStage = Stage::ComputeShader,
                                      .oldLayout = Layout::Undefined,
                                      .newLayout = Layout::General };
        list.barrier({}, {}, { &barrier, 1 });
        list.end();

        struct Checkpoint
        {
            std::atomic<bool> entered = false;
            std::atomic<bool> released = false;
            bool releasedInTime = false;
        } checkpoint;
        bool sawPresent = false;
        std::jthread renderThread([&] { graphics.present(first); });
        std::jthread computeThread([&] {
            sawPresent = waitUntil([&] { return present.entered(); });
            const vulkan::ComputeHandoffCheckpoint hold(
                [](void* context) noexcept {
                    auto& gate = *static_cast<Checkpoint*>(context);
                    gate.entered.store(true, std::memory_order_release);
                    gate.releasedInTime = waitUntil([&] { return gate.released.load(std::memory_order_acquire); });
                },
                &checkpoint
            );
            compute.submit({ &list, 1 }, {}, toGraphics);
        });
        const bool reachedSubmitLock = waitUntil([&] { return checkpoint.entered.load(std::memory_order_acquire); });
        if (reachedSubmitLock)
        {
            // Destroying the acquired image needs the tracker lock. A submit waiting for the spare lock must leave it free.
            test.device.destroy(destroyed);
        }
        present.reach();
        checkpoint.released.store(true, std::memory_order_release);
        renderThread.join();
        computeThread.join();
        if (!reachedSubmitLock)
        {
            test.device.destroy(destroyed);
        }

        submitClear(test.device, secondImage, Stage::ColorAttachment, Layout::General, toGraphics);
        graphics.present(second);
        REQUIRE(sawPresent);
        REQUIRE(reachedSubmitLock);
        REQUIRE(checkpoint.releasedInTime);
        REQUIRE(present.reachedInPresent);
    }
    test.device.destroy(second);
    test.device.destroy(first);
    test.device.destroy(*done);
}

TEST_CASE("Vulkan releases a destroyed swapchain's native handles without a same-window replacement", "[vulkan]")
{
    TestDevice test;
    Swapchain swapchain = makeSwapchain(test.device, describe());
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);

    SECTION("Destroyed after its frames passed")
    {
        presentFrame(test.device, swapchain);
        presentFrame(test.device, swapchain);
        REQUIRE(state.current.lastPresentId == 2);
        REQUIRE_FALSE(state.current.presents.empty());
        const VkFence lastPresent = state.current.presents.back().fence;
        REQUIRE(test.impl.vkd.vkWaitForFences(test.impl.device, 1, &lastPresent, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
        REQUIRE(test.impl.vkd.vkDeviceWaitIdle(test.impl.device) == VK_SUCCESS);

        // A frame that never used this swapchain can still be open when it is destroyed.
        const Frame frame(test.device);
        SwapchainDestroyProbe probe(test.impl, state.current.handle, state.surface);
        test.device.destroy(swapchain);
        CHECK(probe.swapchainDestroys == 1);
        CHECK(probe.surfaceDestroys == 1);
    }
    SECTION("Destroyed with an acquire in the open frame")
    {
        if (!test.impl.validationLayer)
        {
            SKIP("checking swapchain teardown for leaks requires the Khronos validation layer");
        }
        {
            SwapchainDestroyProbe probe(test.impl, state.current.handle, state.surface);
            {
                const Frame frame(test.device);
                REQUIRE(swapchain.acquire() != Texture{});
                test.device.destroy(swapchain);
                CHECK(probe.swapchainDestroys == 0);
                CHECK(probe.surfaceDestroys == 0);
            }
            for (uint32_t i = 0; i < test.impl.core.framesInFlight(); ++i)
            {
                const Frame frame(test.device);
            }
#if defined(__ANDROID__)
            // A paused program may never see this window again, so nothing waits for a next swapchain on it.
            CHECK(test.impl.presentation.swapchains.empty());
            CHECK(probe.swapchainDestroys == 1);
            CHECK(probe.surfaceDestroys == 1);
#else
            REQUIRE(test.impl.presentation.swapchains.size() == 1);
            CHECK(test.impl.presentation.swapchains.front()->current.images.empty());
            CHECK(probe.swapchainDestroys == 0);
            CHECK(probe.surfaceDestroys == 0);

            Swapchain other = makeSwapchain(test.device, describe(2, 1));
            CHECK(probe.swapchainDestroys == 0);
            CHECK(probe.surfaceDestroys == 0);
            other.resize(SwapchainImpl::of(other).core.extent);
            CHECK(probe.swapchainDestroys == 0);
            CHECK(probe.surfaceDestroys == 0);
            test.device.destroy(other);
            CHECK(probe.swapchainDestroys == 0);
            CHECK(probe.surfaceDestroys == 0);
#endif
        }

        MessageCollection messages(test.impl);
        messages.destroyWithMessages(test);
        for (const std::string& message : messages.take())
        {
            const bool namesHandle = message.contains("VkSwapchainKHR") || message.contains("VkSurfaceKHR");
            const bool reportsLeak = message.contains("ObjectTracker") || message.contains("VUID-vkDestroyDevice-device-05137") ||
                                     message.contains("VUID-vkDestroyInstance-instance-00629");
            INFO(message);
            CHECK_FALSE((namesHandle && reportsLeak));
        }
    }
}

TEST_CASE("Vulkan presents first and repeat acquisitions without work under validation", "[vulkan]")
{
    // The tracker accepts a present without work (VU-rojo-present-0018).
    // The backend's prerecorded transition makes it valid natively.
    TestDevice test;
    if (!test.impl.validationLayer)
    {
        SKIP("the real Vulkan present loop requires the Khronos validation layer");
    }
    Swapchain swapchain = makeSwapchain(test.device, describe(3));
    PresentProbe present(test.impl);
    checkAcquireBarriers(test.device, swapchain, present, /*clearImage=*/false);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan clears and presents first and repeat acquisitions before and after resize under validation", "[vulkan]")
{
    const SwapchainDesc desc = describe(3, 7);
    const WindowSize size(desc.nativeSurface);
    TestDevice test;
    if (!test.impl.validationLayer)
    {
        SKIP("the real Vulkan present loop requires the Khronos validation layer");
    }
    Swapchain swapchain = makeSwapchain(test.device, desc);
    const VkSwapchainKHR original = SwapchainImpl::of(swapchain).current.handle;
    PresentProbe present(test.impl);
    checkAcquireBarriers(test.device, swapchain, present, /*clearImage=*/true);
    size.grow();
    {
        AcquireProbe acquire(test.impl);
        acquire.waitResultSwapchain = original;
        acquire.waitResult = VK_SUCCESS;
        swapchain.resize({ kSurfaceExtent.width + 32, kSurfaceExtent.height + 32 });
    }
    REQUIRE(SwapchainImpl::of(swapchain).current.handle != original);
    checkAcquireBarriers(test.device, swapchain, present, /*clearImage=*/true);
    test.device.destroy(swapchain);
}

TEST_CASE("Vulkan clears and presents with latency one and two under validation", "[vulkan]")
{
    for (const uint32_t latency : { 1u, 2u })
    {
        CAPTURE(latency);
        const SwapchainDesc desc = describe(latency, 7);
        const WindowSize size(desc.nativeSurface);
        TestDevice test;
        if (!test.impl.validationLayer)
        {
            SKIP("the real Vulkan present loop requires the Khronos validation layer");
        }
        Swapchain swapchain = makeSwapchain(test.device, desc);
        for (int i = 0; i < 5; ++i)
        {
            presentFrame(test.device, swapchain);
        }
        size.grow();
        swapchain.resize({ kSurfaceExtent.width + 32, kSurfaceExtent.height + 32 });
        const Extent2D actual = SwapchainImpl::of(swapchain).core.extent;
        CHECK(actual.width == kSurfaceExtent.width + 32);
        CHECK(actual.height == kSurfaceExtent.height + 32);
        presentFrame(test.device, swapchain);
        test.device.destroy(swapchain);
        for (int i = 0; i < 3; ++i)
        {
            const Frame frame(test.device);
        }
    }
}

#if defined(__ANDROID__)
TEST_CASE("Vulkan on Android keeps the identity pre-transform and its swapchain when a swapchain is suboptimal", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    // A rotated display: the surface's current transform is not the identity.
    surface.currentTransform = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
    const Swapchain swapchain = makeSwapchain(test.device, describe());
    CHECK(surface.preTransform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR);
    const VkSwapchainKHR handle = SwapchainImpl::of(swapchain).current.handle;

    AcquireProbe acquire(test.impl);
    PresentProbe present(test.impl);
    presentFrame(test.device, swapchain);
    present.reportSuboptimal = true;
    presentFrame(test.device, swapchain);
    present.reportSuboptimal = false;
    acquire.reportSuboptimal = true;
    presentFrame(test.device, swapchain);
    presentFrame(test.device, swapchain);
    CHECK(surface.createCalls == 1);
    CHECK(SwapchainImpl::of(swapchain).current.handle == handle);
}

TEST_CASE("Vulkan on Android refuses a surface without the identity transform, one of no extent too", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    surface.supportedTransforms = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
    checkUnsupported(test.device, describe(), "the identity pre-transform");
    surface.extent = VkExtent2D{};
    checkUnsupported(test.device, describe(), "the identity pre-transform");
    CHECK(surface.createCalls == 0);
}

TEST_CASE("Vulkan on Android takes the first composite alpha a surface offers, opaque first", "[vulkan]")
{
    using Offer = std::pair<VkCompositeAlphaFlagsKHR, VkCompositeAlphaFlagBitsKHR>;
    TestDevice test;
    SurfaceProbe surface(test.impl);
    // The driver never sees the creation: the emulator's surface offers inherited alone.
    surface.failCreate = true;
    for (const auto& [offered, taken] :
         { Offer{ VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR | VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR },
           Offer{ VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR | VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR },
           Offer{ VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR | VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR },
           Offer{ VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR } })
    {
        CAPTURE(offered);
        surface.supportedCompositeAlpha = offered;
        CHECK_FALSE(test.device.createSwapchain(describe()).has_value());
        CHECK(surface.compositeAlpha == taken);
    }
}

TEST_CASE("Vulkan on Android refuses a window that another producer takes before the native swapchain", "[vulkan]")
{
    TestDevice test;
    SurfaceProbe surface(test.impl);
    surface.failCreate = true;
    surface.createFailure = VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;
    checkUnsupported(test.device, describe(), "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR");
}

// Chapter 11's lost surface, a real one. The acquire is what finds it here: no present wait is due, one frame having been
// presented under a latency of two. Validation layer 1.4.363 reports VUID-vkWaitForPresent2KHR-None-10815 and
// VUID-VkPresentInfoKHR-presentId2Supported-10822 when a present wait or a present meets a lost surface first, asking it
// for capabilities it can no longer answer, so no case here does that on a real loss. The mocked cases cover those calls.
TEST_CASE("Vulkan acquires null on an Android surface whose consumer is gone, until the swapchain is recreated", "[vulkan]")
{
    OwnedWindow lost;
    OwnedWindow next;
    TestDevice test;
    const SwapchainDesc desc{ .nativeSurface = lost.handle, .format = kSdrFormat, .maxLatency = 2, .label = "test.vulkan.lostSurface" };
    Swapchain swapchain = makeSwapchain(test.device, desc);
    presentFrame(test.device, swapchain);

    lost.reader.loseConsumer();
    checkNullAcquire(test.device, swapchain);
    CHECK(SwapchainImpl::of(swapchain).status == vulkan::SwapchainStatus::SurfaceLost);
    swapchain.resize(kSurfaceExtent);
    checkNullAcquire(test.device, swapchain);

    test.device.destroy(swapchain);
    // The window that lost its consumer takes no swapchain: the refusal is a result, not an abort.
    CHECK_FALSE(test.device.createSwapchain(desc).has_value());
    const Swapchain replacement = makeSwapchain(test.device, { .nativeSurface = next.handle, .format = kSdrFormat });
    presentFrame(test.device, replacement);
}

// A paused program: the swapchain goes with its frame pending, then the system takes the window, and no other comes. The
// native swapchain and surface outlive the window and go at a later frame.
TEST_CASE("Vulkan on Android frees a swapchain destroyed with work pending after its window is released", "[vulkan]")
{
    auto window = std::make_unique<test::ReaderWindow>();
    TestDevice test;
    const Swapchain swapchain = makeSwapchain(test.device, { .nativeSurface = window->window(), .format = kSdrFormat });
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);
    SwapchainDestroyProbe destroyed(test.impl, state.current.handle, state.surface);
    // Past the first frame, the work can pass before the frame watermark reaches the swapchain's last frame.
    presentFrame(test.device, swapchain);
    VkFence lastPresent = VK_NULL_HANDLE;
    const uint64_t retired = test.device.counters().deferredDestructionsRetired;
    uint64_t deferred = 0;
    {
        const Frame frame(test.device);
        presentInFrame(test.device, swapchain);
        REQUIRE(state.current.lastPresentId == 2);
        lastPresent = state.current.presents.back().fence;
        test.device.destroy(swapchain);
        CHECK(destroyed.swapchainDestroys == 0);
        deferred = state.current.deferredRetirements;
        window.reset();
    }
    REQUIRE(test.impl.vkd.vkWaitForFences(test.impl.device, 1, &lastPresent, VK_TRUE, kTestWaitNs) == VK_SUCCESS);
    for (uint32_t i = 0; i < test.impl.core.framesInFlight(); ++i)
    {
        const Frame frame(test.device);
    }
    CHECK(destroyed.swapchainDestroys == 1);
    CHECK(destroyed.surfaceDestroys == 1);
    CHECK(test.impl.presentation.swapchains.empty());
    // The swapchain, and the texture handles of the two acquired images.
    CHECK(deferred == 1);
    CHECK(test.device.counters().deferredDestructionsRetired == retired + deferred + 2);
}

TEST_CASE("Vulkan refuses a swapchain on an Android window that another surface holds", "[vulkan]")
{
    OwnedWindow window;
    TestDevice test;
    TestDevice other;
    const SwapchainDesc desc{ .nativeSurface = window.handle, .format = kSdrFormat, .label = "test.vulkan.heldWindow" };
    const Swapchain first = makeSwapchain(test.device, desc);
    checkUnsupported(other.device, desc, "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR");
    presentFrame(test.device, first);
    test.device.destroy(first);
    test.destroy();
    const Swapchain second = makeSwapchain(other.device, desc);
    presentFrame(other.device, second);
}
#endif

#endif
