//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanSwapchainImagesTests.cpp
/// @brief Exercises Vulkan swapchains whose latency bound is their images, presented without present waits.
//----------------------------------------------------------------------------------------------------------------------

#if defined(_WIN32) || defined(__ANDROID__)

#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/MessageScope.h"
#include "Support/PassKit.h"
#include "TestSeams.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"
#include "VulkanPresentation.h"

#include <catch2/catch_test_macros.hpp>

#if defined(__ANDROID__)
#include "Support/Android/ReaderWindow.h"
#endif

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kSurface = 4;

    struct TestDevice
    {
        TestDevice()
        {
            if (vulkan::sharedQueuesForced())
            {
                SKIP("Vulkan presentation needs a second queue in the graphics queue family, which has one");
            }
            DeviceDesc desc{ .framesInFlight = 3, .pipelineCacheData = false };
#ifndef NDEBUG
            desc.validation = true;
#endif
            const Result<Device> created = createDevice(desc);
            if (!created && created.error().category == ErrorCategory::Unsupported && created.error().message.contains(vulkan::kValidationLayer) &&
                created.error().message.contains("is not installed"))
            {
                SKIP("the Vulkan swapchain tests require the Khronos validation layer in this build");
            }
            INFO((created ? "ok" : created.error().message));
            REQUIRE(created.has_value());
            device = *created;
        }

        ~TestDevice()
        {
            destroyDevice(device);
        }

        TestDevice(const TestDevice&) = delete;
        TestDevice& operator=(const TestDevice&) = delete;

        DeviceImpl& impl()
        {
            return DeviceImpl::of(device);
        }

        Device device;
    };

    // Present fences, in either form, and the surface extensions they depend on.
    void requirePresentFences(TestDevice& test)
    {
        if (!test.impl().surfaceExtensions.platformSurface || !test.impl().swapchainExtensions.presentFences())
        {
            SKIP("the device has no present fences to present with");
        }
    }

    bool hasPresentWaits(TestDevice& test)
    {
        const vulkan::SwapchainExtensions& extensions = test.impl().swapchainExtensions;
        return extensions.presentWait2 && extensions.swapchainMaintenance1;
    }

    template<typename T> class Patch
    {
      public:
        Patch(T& entry, T replacement) : native(entry), m_entry(entry)
        {
            entry = replacement;
        }

        ~Patch()
        {
            m_entry = native;
        }

        Patch(const Patch&) = delete;
        Patch& operator=(const Patch&) = delete;

        const T native;

      private:
        T& m_entry;
    };

    SwapchainDesc describe(Device device, uint32_t maxLatency = 2, LatencyBound bound = LatencyBound::Images)
    {
        return { .nativeSurface = test::surface(kSurface),
                 .format = device.capabilities().sdrSwapchainFormat,
                 .maxLatency = maxLatency,
                 .label = "test.swapchain.images",
                 .latencyBound = bound };
    }

    Swapchain makeSwapchain(Device device, const SwapchainDesc& desc)
    {
        const Result<Swapchain> created = device.createSwapchain(desc);
        INFO((created ? "ok" : created.error().message));
        REQUIRE(created.has_value());
        return *created;
    }

    void checkRefused(Device device, const SwapchainDesc& desc, std::string_view naming)
    {
        const Result<Swapchain> created = device.createSwapchain(desc);
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().category == ErrorCategory::Unsupported);
        INFO(created.error().message);
        CHECK(created.error().message.contains(naming));
    }

    // The window's size, which a new swapchain takes.
    Extent2D extentOf(Swapchain swapchain)
    {
        return SwapchainImpl::of(swapchain).core.extent;
    }

    // Ends the frame on every way out, so a failed check reports instead of destroying the device with a frame open.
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

    // Empty frames, one for each frame in flight, after which every frame submitted before them has finished.
    void passFrames(Device device)
    {
        for (int frame = 0; frame < 3; ++frame)
        {
            const Frame empty(device);
        }
    }

    bool presentFrame(Device device, Swapchain swapchain)
    {
        device.beginFrame();
        const bool acquired = swapchain.acquire() != Texture{};
        if (acquired)
        {
            device.queue(QueueType::Graphics).present(swapchain);
        }
        device.endFrame();
        return acquired;
    }

    void presentFrames(Device device, Swapchain swapchain, int count)
    {
        for (int frame = 0; frame < count; ++frame)
        {
            CAPTURE(frame);
            REQUIRE(presentFrame(device, swapchain));
        }
    }

    // Counts native waits for and acquisitions of swapchain images, and can hold every fence wait back.
    class AcquireCounter
    {
      public:
        explicit AcquireCounter(DeviceImpl& impl)
            : m_acquire(impl.vkd.vkAcquireNextImageKHR, acquire), m_wait(impl.vkd.vkWaitForFences, waitForFences),
              m_status(impl.vkd.vkGetFenceStatus, fenceStatus)
        {
            s_counter = this;
        }

        ~AcquireCounter()
        {
            s_counter = nullptr;
        }

        // Waits for a fence through the native entry, which no held fence turns back.
        void waitNatively(DeviceImpl& impl, VkFence fence) const
        {
            constexpr uint64_t kTimeoutNs = 5'000'000'000;
            REQUIRE(m_wait.native(impl.device, 1, &fence, VK_TRUE, kTimeoutNs) == VK_SUCCESS);
        }

        size_t acquires = 0;
        size_t fencedAcquires = 0;
        VkFence held = VK_NULL_HANDLE; // While set, a wait for it times out and its status is not ready.
        bool holdNext = false;         // Holds the fence of the next acquisition.

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL
        acquire(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index) noexcept
        {
            auto& counter = *s_counter;
            ++counter.acquires;
            counter.fencedAcquires += fence != VK_NULL_HANDLE;
            const VkResult result = counter.m_acquire.native(device, swapchain, timeout, semaphore, fence, index);
            if ((result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) && std::exchange(counter.holdNext, false))
            {
                counter.held = fence;
            }
            return result;
        }

        static VKAPI_ATTR VkResult VKAPI_CALL waitForFences(VkDevice device, uint32_t count, const VkFence* fences, VkBool32 waitAll, uint64_t timeout) noexcept
        {
            auto& counter = *s_counter;
            if (count == 1 && counter.held != VK_NULL_HANDLE && fences[0] == counter.held)
            {
                return VK_TIMEOUT;
            }
            return counter.m_wait.native(device, count, fences, waitAll, timeout);
        }

        static VKAPI_ATTR VkResult VKAPI_CALL fenceStatus(VkDevice device, VkFence fence) noexcept
        {
            auto& counter = *s_counter;
            return counter.held != VK_NULL_HANDLE && fence == counter.held ? VK_NOT_READY : counter.m_status.native(device, fence);
        }

        static inline AcquireCounter* s_counter = nullptr;
        Patch<PFN_vkAcquireNextImageKHR> m_acquire;
        Patch<PFN_vkWaitForFences> m_wait;
        Patch<PFN_vkGetFenceStatus> m_status;
    };

    // Changes what the surface reports and what vkCreateSwapchainKHR is asked for.
    class SurfacePatch
    {
      public:
        explicit SurfacePatch(DeviceImpl& impl)
            : m_capabilities(impl.vki.vkGetPhysicalDeviceSurfaceCapabilities2KHR, capabilities), m_create(impl.vkd.vkCreateSwapchainKHR, create)
        {
            s_patch = this;
        }

        ~SurfacePatch()
        {
            s_patch = nullptr;
        }

        uint32_t maxImagesAboveMinimum = UINT32_MAX;
        uint32_t extraImages = 0; // Added to what the backend asks for, as a driver that creates more would.
        bool noPresentWaits = false;
        uint32_t minImageCount = 0;
        uint32_t maxImageCount = 0; // The surface's own, whatever maxImagesAboveMinimum reports.
        uint32_t askedImages = 0;
        VkSwapchainCreateFlagsKHR flags = 0;

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL
        capabilities(VkPhysicalDevice physical, const VkPhysicalDeviceSurfaceInfo2KHR* info, VkSurfaceCapabilities2KHR* output) noexcept
        {
            auto& patch = *s_patch;
            const VkResult result = patch.m_capabilities.native(physical, info, output);
            auto& caps = output->surfaceCapabilities;
            // The count follows the query that names no present mode.
            if (info->pNext == nullptr)
            {
                patch.minImageCount = caps.minImageCount;
                patch.maxImageCount = caps.maxImageCount;
            }
            if (patch.maxImagesAboveMinimum != UINT32_MAX)
            {
                caps.maxImageCount = caps.minImageCount + patch.maxImagesAboveMinimum;
            }
            for (auto* entry = static_cast<VkBaseOutStructure*>(output->pNext); entry != nullptr && patch.noPresentWaits; entry = entry->pNext)
            {
                if (entry->sType == VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR)
                {
                    reinterpret_cast<VkSurfaceCapabilitiesPresentWait2KHR*>(entry)->presentWait2Supported = VK_FALSE;
                }
            }
            return result;
        }

        static VKAPI_ATTR VkResult VKAPI_CALL
        create(VkDevice device, const VkSwapchainCreateInfoKHR* info, const VkAllocationCallbacks* allocator, VkSwapchainKHR* output) noexcept
        {
            auto& patch = *s_patch;
            patch.askedImages = info->minImageCount;
            patch.flags = info->flags;
            VkSwapchainCreateInfoKHR changed = *info;
            if (patch.maxImageCount == 0 || changed.minImageCount + patch.extraImages <= patch.maxImageCount)
            {
                changed.minImageCount += patch.extraImages;
            }
            return patch.m_create.native(device, &changed, allocator, output);
        }

        static inline SurfacePatch* s_patch = nullptr;
        Patch<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR> m_capabilities;
        Patch<PFN_vkCreateSwapchainKHR> m_create;
    };

    struct Warnings
    {
        Warnings()
            : scope(
                  [](MessageSeverity severity, std::string_view message, void* user) {
                      auto& warnings = *static_cast<Warnings*>(user);
                      if (severity == MessageSeverity::Warning)
                      {
                          const std::lock_guard lock(warnings.mutex);
                          warnings.messages.emplace_back(message);
                      }
                  },
                  this
              )
        {
        }

        size_t count(std::string_view text)
        {
            const std::lock_guard lock(mutex);
            return static_cast<size_t>(std::ranges::count_if(messages, [&](const std::string& message) { return message.contains(text); }));
        }

        std::mutex mutex;
        std::vector<std::string> messages;
        // Declared last so the scope detaches and waits for in-flight calls before the state above is destroyed.
        test::MessageScope scope;
    };

    // The presents of the swapchain's current native swapchain that have not reached the display, read through present
    // waits, which the backend leaves to the test.
    struct Displayed
    {
        uint64_t waiting(DeviceImpl& impl, const SwapchainImpl& swapchain)
        {
            while (displayed < swapchain.presentId)
            {
                VkPresentWait2InfoKHR wait{ VK_STRUCTURE_TYPE_PRESENT_WAIT_2_INFO_KHR };
                wait.presentId = displayed + 1;
                const VkResult result = impl.vkd.vkWaitForPresent2KHR(impl.device, swapchain.current.handle, &wait);
                if (result == VK_TIMEOUT)
                {
                    break;
                }
                REQUIRE((result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR));
                ++displayed;
            }
            return swapchain.presentId - displayed;
        }

        uint64_t displayed = 0;
    };
} // namespace

TEST_CASE("Vulkan keeps the display as the latency bound where it offers present waits, whichever was asked", "[vulkan]")
{
    TestDevice test;
    if (!hasPresentWaits(test))
    {
        SKIP("the device has no present waits");
    }
    for (const LatencyBound asked : { LatencyBound::Display, LatencyBound::Images })
    {
        CAPTURE(asked == LatencyBound::Images);
        Swapchain swapchain = makeSwapchain(test.device, describe(test.device, 2, asked));
        CHECK(SwapchainImpl::of(swapchain).bound == LatencyBound::Display);
        CHECK(SwapchainImpl::of(swapchain).presentIds);
        AcquireCounter counter(test.impl());
        presentFrames(test.device, swapchain, 6);
        CHECK(counter.acquires == 6);
        CHECK(counter.fencedAcquires == 0);
        test.device.destroy(swapchain);
    }
}

TEST_CASE("Vulkan refuses the display latency bound where present waits are taken away", "[vulkan]")
{
    const vulkan::IgnorePresentWaits ignore;
    TestDevice test;
    requirePresentFences(test);
    checkRefused(test.device, describe(test.device, 2, LatencyBound::Display), VK_KHR_PRESENT_ID_2_EXTENSION_NAME);
}

TEST_CASE("Vulkan sizes the images by maxLatency and prints how many presents wait", "[vulkan]")
{
    const vulkan::IgnorePresentWaits ignore;
#if defined(__ANDROID__)
    // A shared test window's consumer takes images as fast as they come, so nothing would ever wait. The window is declared
    // before the device, so it outlives the swapchains the device retires.
    const test::ReaderWindow window(std::chrono::milliseconds(16));
#endif
    TestDevice test;
    requirePresentFences(test);
    if (!hasPresentWaits(test))
    {
        SKIP("counting presents not yet displayed needs present waits");
    }
#if defined(__ANDROID__)
    void* const nativeSurface = window.window();
#else
    void* const nativeSurface = test::surface(kSurface);
#endif
    // The counts are printed and not checked. VK_KHR_present_wait2 sets no precise timing between an image reaching the
    // display and its present ID completing, so an image can come back while its present still counts as waiting.
    for (const uint32_t maxLatency : { 1u, 2u, 3u })
    {
        CAPTURE(maxLatency);
        SurfacePatch surface(test.impl());
        SwapchainDesc desc = describe(test.device, maxLatency);
        desc.nativeSurface = nativeSurface;
        Swapchain swapchain = makeSwapchain(test.device, desc);
        const SwapchainImpl& state = SwapchainImpl::of(swapchain);
        REQUIRE(state.bound == LatencyBound::Images);
        if (!state.presentIds)
        {
            SKIP("the surface takes no present IDs");
        }
        CHECK(surface.askedImages == surface.minImageCount + maxLatency - 1);
        const size_t images = state.current.images.size();

        constexpr int kFrames = 240;
        Displayed displayed;
        std::array<uint32_t, 16> histogram{};
        uint64_t mostBeforeTheFirst = 0;
        for (int frame = 0; frame < kFrames; ++frame)
        {
            const Frame open(test.device);
            REQUIRE(swapchain.acquire() != Texture{});
            const uint64_t waiting = displayed.waiting(test.impl(), state);
            // Until a present reaches the display, the display holds no image, so more can wait.
            if (displayed.displayed == 0)
            {
                mostBeforeTheFirst = std::max(mostBeforeTheFirst, waiting);
            }
            else
            {
                ++histogram[std::min<uint64_t>(waiting, histogram.size() - 1)];
            }
            test.device.queue(QueueType::Graphics).present(swapchain);
        }
        std::string line = std::format(
            "presents not yet displayed at acquire, maxLatency {}, surface minImageCount {}, asked {}, created {}:",
            maxLatency,
            surface.minImageCount,
            surface.askedImages,
            images
        );
        for (size_t waiting = 0; waiting < histogram.size(); ++waiting)
        {
            if (histogram[waiting] != 0)
            {
                line += std::format(" {}: {}", waiting, histogram[waiting]);
            }
        }
        std::cout << line << std::format("; before the first was displayed, at most {}", mostBeforeTheFirst) << '\n';
        test.device.destroy(swapchain);
    }
}

TEST_CASE("Vulkan resizes and destroys a swapchain bounded by its images while it presents", "[vulkan]")
{
    const vulkan::IgnorePresentWaits ignore;
    TestDevice test;
    requirePresentFences(test);
    Swapchain swapchain = makeSwapchain(test.device, describe(test.device));
    AcquireCounter counter(test.impl());
    presentFrames(test.device, swapchain, 8);
    CHECK(counter.fencedAcquires == counter.acquires);
    const Extent2D window = extentOf(swapchain);
    swapchain.resize(window);
    presentFrames(test.device, swapchain, 8);
    swapchain.resize({ window.width / 2, window.height / 2 });
    presentFrame(test.device, swapchain);
    swapchain.resize(window);
    presentFrames(test.device, swapchain, 8);
    test.device.destroy(swapchain);
    Swapchain again = makeSwapchain(test.device, describe(test.device));
    presentFrames(test.device, again, 8);
}

TEST_CASE("Vulkan keeps an image whose acquire fence has not signalled for the next acquire", "[vulkan]")
{
    const vulkan::IgnorePresentWaits ignore;
    TestDevice test;
    requirePresentFences(test);
    Swapchain swapchain = makeSwapchain(test.device, describe(test.device));
    AcquireCounter counter(test.impl());
    presentFrames(test.device, swapchain, 4);
    counter.holdNext = true;
    CHECK_FALSE(presentFrame(test.device, swapchain));
    CHECK_FALSE(presentFrame(test.device, swapchain));
    CHECK(counter.acquires == 5);
    CHECK(SwapchainImpl::of(swapchain).current.kept.has_value());
    counter.held = VK_NULL_HANDLE;
    CHECK(presentFrame(test.device, swapchain));
    CHECK(counter.acquires == 5);
    CHECK_FALSE(SwapchainImpl::of(swapchain).current.kept.has_value());
    presentFrames(test.device, swapchain, 8);
}

TEST_CASE("Vulkan retires a resized swapchain with a kept image once its acquire fence signals", "[vulkan]")
{
    const vulkan::IgnorePresentWaits ignore;
    TestDevice test;
    requirePresentFences(test);
    Swapchain swapchain = makeSwapchain(test.device, describe(test.device));
    AcquireCounter counter(test.impl());
    presentFrames(test.device, swapchain, 4);
    counter.holdNext = true;
    CHECK_FALSE(presentFrame(test.device, swapchain));
    swapchain.resize(extentOf(swapchain));
    const SwapchainImpl& state = SwapchainImpl::of(swapchain);
    REQUIRE(state.previous.size() == 1);
    CHECK_FALSE(state.current.kept.has_value());
    presentFrames(test.device, swapchain, 4);
    // Its frames have passed and both its fences have signalled, so only the held fence can keep the old generation back.
    const auto& old = state.previous.front();
    REQUIRE(old.kept.has_value());
    REQUIRE_FALSE(old.presents.empty());
    counter.waitNatively(test.impl(), old.presents.back().fence);
    counter.waitNatively(test.impl(), counter.held);
    swapchain.resize(extentOf(swapchain));
    CHECK(std::ranges::any_of(state.previous, [](const auto& generation) { return generation.kept.has_value(); }));
    counter.held = VK_NULL_HANDLE;
    presentFrames(test.device, swapchain, 4);
    swapchain.resize(extentOf(swapchain));
    CHECK(std::ranges::none_of(state.previous, [](const auto& generation) { return generation.kept.has_value(); }));
}

TEST_CASE("Vulkan destroys a swapchain with a kept image once its acquire fence signals", "[vulkan]")
{
    const vulkan::IgnorePresentWaits ignore;
    TestDevice test;
    requirePresentFences(test);
    Swapchain swapchain = makeSwapchain(test.device, describe(test.device));
    AcquireCounter counter(test.impl());
    presentFrames(test.device, swapchain, 4);
    counter.holdNext = true;
    CHECK_FALSE(presentFrame(test.device, swapchain));
    // The frames have passed and both fences have signalled, so only the held fence can keep the swapchain back.
    passFrames(test.device);
    const auto& generation = SwapchainImpl::of(swapchain).current;
    REQUIRE(generation.kept.has_value());
    REQUIRE_FALSE(generation.presents.empty());
    counter.waitNatively(test.impl(), generation.presents.back().fence);
    counter.waitNatively(test.impl(), counter.held);
    const auto& swapchains = test.impl().presentation.swapchains;
    SECTION("the fence is pending at destroy, so the device keeps the swapchain")
    {
        test.device.destroy(swapchain);
        passFrames(test.device);
        REQUIRE(swapchains.size() == 1);
        CHECK(swapchains.front()->retired);
        counter.held = VK_NULL_HANDLE;
#if defined(__ANDROID__)
        // Android releases a destroyed swapchain as a frame begins.
        passFrames(test.device);
        CHECK(swapchains.empty());
#endif
        // Elsewhere the next creation on the window releases it.
        Swapchain again = makeSwapchain(test.device, describe(test.device));
        REQUIRE(swapchains.size() == 1);
        CHECK_FALSE(swapchains.front()->retired);
        CHECK(swapchains.front()->previous.empty());
        presentFrames(test.device, again, 8);
    }
    SECTION("the fence has signalled at destroy")
    {
        counter.held = VK_NULL_HANDLE;
        test.device.destroy(swapchain);
        CHECK(swapchains.empty());
    }
}

TEST_CASE("Vulkan presents without present waits in Fifo only", "[vulkan]")
{
    const vulkan::IgnorePresentWaits ignore;
    TestDevice test;
    requirePresentFences(test);
    for (const PresentMode mode : { PresentMode::Mailbox, PresentMode::Immediate })
    {
        SwapchainDesc desc = describe(test.device);
        desc.mode = mode;
        checkRefused(test.device, desc, "PresentMode::Fifo");
    }
}

TEST_CASE("Vulkan refuses a latency the surface's maxImageCount cannot size", "[vulkan]")
{
    const vulkan::IgnorePresentWaits ignore;
    TestDevice test;
    requirePresentFences(test);
    SurfacePatch surface(test.impl());
    surface.maxImagesAboveMinimum = 0;
    checkRefused(test.device, describe(test.device, 2), "maxImageCount");
    Swapchain swapchain = makeSwapchain(test.device, describe(test.device, 1));
    presentFrames(test.device, swapchain, 4);
}

TEST_CASE("Vulkan warns once when the driver creates more images than a latency bound by images asked for", "[vulkan]")
{
    const vulkan::IgnorePresentWaits ignore;
    TestDevice test;
    requirePresentFences(test);
    SurfacePatch surface(test.impl());
    surface.extraImages = 1;
    Warnings warnings;
    // With maxLatency 1 the backend asks for the surface's minimum, which leaves the most room for one more.
    Swapchain swapchain = makeSwapchain(test.device, describe(test.device, 1));
    if (surface.maxImageCount != 0 && surface.askedImages + surface.extraImages > surface.maxImageCount)
    {
        SKIP("the surface's maxImageCount leaves no room for one more image");
    }
    presentFrames(test.device, swapchain, 4);
    swapchain.resize(extentOf(swapchain));
    presentFrames(test.device, swapchain, 4);
    CHECK(warnings.count("images where") == 1);
}

TEST_CASE("Vulkan bounds by the images where the surface takes no present waits", "[vulkan]")
{
    TestDevice test;
    requirePresentFences(test);
    if (!hasPresentWaits(test))
    {
        SKIP("the device has no present waits");
    }
    SurfacePatch surface(test.impl());
    surface.noPresentWaits = true;
    checkRefused(test.device, describe(test.device, 2, LatencyBound::Display), "presentWait2Supported");
    Swapchain swapchain = makeSwapchain(test.device, describe(test.device));
    CHECK(SwapchainImpl::of(swapchain).bound == LatencyBound::Images);
    CHECK(surface.flags == 0);
    presentFrames(test.device, swapchain, 8);
}

TEST_CASE("Vulkan presents on a device that enables no present waits", "[vulkan]")
{
    const vulkan::HidePresentWaits hide;
    TestDevice test;
    requirePresentFences(test);
    CHECK_FALSE(test.impl().swapchainExtensions.presentId2);
    CHECK_FALSE(test.impl().swapchainExtensions.presentWait2);
    REQUIRE(test.impl().presentation.spareQueue != VK_NULL_HANDLE);
    checkRefused(test.device, describe(test.device, 2, LatencyBound::Display), VK_KHR_PRESENT_ID_2_EXTENSION_NAME);
    Swapchain swapchain = makeSwapchain(test.device, describe(test.device));
    presentFrames(test.device, swapchain, 8);
    swapchain.resize(extentOf(swapchain));
    presentFrames(test.device, swapchain, 8);
}

TEST_CASE("Vulkan presents without present waits on the EXT form of swapchain maintenance", "[vulkan]")
{
    const vulkan::HidePresentWaits waits;
    const vulkan::HideKhrSwapchainMaintenance khr;
    TestDevice test;
    if (!test.impl().swapchainExtensions.swapchainMaintenance1Ext)
    {
        SKIP("the device has no VK_EXT_swapchain_maintenance1");
    }
    CHECK_FALSE(test.impl().swapchainExtensions.swapchainMaintenance1);
    Swapchain swapchain = makeSwapchain(test.device, describe(test.device));
    presentFrames(test.device, swapchain, 8);
    swapchain.resize(extentOf(swapchain));
    presentFrames(test.device, swapchain, 8);
}

TEST_CASE("Vulkan refuses to bound by the images without present fences", "[vulkan]")
{
    const vulkan::IgnorePresentWaits ignore;
    TestDevice test;
    requirePresentFences(test);
    const Patch khr(test.impl().swapchainExtensions.swapchainMaintenance1, false);
    const Patch ext(test.impl().swapchainExtensions.swapchainMaintenance1Ext, false);
    checkRefused(test.device, describe(test.device), "VK_EXT_swapchain_maintenance1");
}

TEST_CASE("Vulkan refuses to bound by the images on a graphics family with one queue", "[vulkan]")
{
    const vulkan::IgnorePresentWaits ignore;
    const vulkan::ForceGraphicsQueueCount one(1);
    TestDevice test;
    requirePresentFences(test);
    checkRefused(test.device, describe(test.device), "second queue");
}

#endif
