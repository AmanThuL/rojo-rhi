//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanBackend.cpp
/// @brief Implements the backend-dependent test support for the Vulkan backend, and forces its queues to share on request.
//----------------------------------------------------------------------------------------------------------------------

#include "Support/Backend.h"
#include "Support/Vulkan/NativeGraphicsQueue.h"

#include "Core/DeviceCore.h"
#include "TestSeams.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI::test {
    namespace {
        // The `conformance-shared` entry sets ROJORHI_TEST_SHARED_QUEUES=1, so every device of the process puts its queues
        // on the graphics queue. It is made during static initialization, before any case creates a device, and the
        // library reads no environment variable; the seam's count is constant-initialized, so it is ready first.
        std::optional<vulkan::ForceSharedQueues> sharedQueuesFromEnvironment()
        {
            const char* value = std::getenv("ROJORHI_TEST_SHARED_QUEUES");
            if (value == nullptr || std::string_view(value) != "1")
            {
                return std::nullopt;
            }
            return std::optional<vulkan::ForceSharedQueues>(std::in_place);
        }

        const std::optional<vulkan::ForceSharedQueues> g_sharedQueues = sharedQueuesFromEnvironment();

#if defined(ROJORHI_VULKAN_PRESENTS)
        // A surface of the case's own on a window that no swapchain holds: Android's windows take one at a time.
        struct NativeTestSurface
        {
            NativeTestSurface(const DeviceImpl& impl, void* window) : impl(impl)
            {
#if defined(_WIN32)
                const auto hwnd = static_cast<HWND>(window);
                const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
                REQUIRE(instance != nullptr);
                const VkWin32SurfaceCreateInfoKHR info{ VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, nullptr, 0, instance, hwnd };
                REQUIRE(impl.vki.vkCreateWin32SurfaceKHR(impl.instance, &info, nullptr, &surface) == VK_SUCCESS);
#else
                const VkAndroidSurfaceCreateInfoKHR info{ VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, nullptr, 0, static_cast<ANativeWindow*>(window) };
                REQUIRE(impl.vki.vkCreateAndroidSurfaceKHR(impl.instance, &info, nullptr, &surface) == VK_SUCCESS);
#endif
            }

            ~NativeTestSurface()
            {
                impl.vki.vkDestroySurfaceKHR(impl.instance, surface, nullptr);
            }

            NativeTestSurface(const NativeTestSurface&) = delete;
            NativeTestSurface& operator=(const NativeTestSurface&) = delete;

            bool supportsGraphics() const
            {
                const uint32_t family = impl.queues[static_cast<size_t>(QueueType::Graphics)].slot.family;
                VkBool32 supported = VK_FALSE;
                REQUIRE(impl.vki.vkGetPhysicalDeviceSurfaceSupportKHR(impl.physical, family, surface, &supported) == VK_SUCCESS);
                return supported == VK_TRUE;
            }

            const DeviceImpl& impl;
            VkSurfaceKHR surface = VK_NULL_HANDLE;
        };
#endif

        // Fails the running case when the file is missing or empty.
        std::vector<std::byte> readLibrary(const std::filesystem::path& path)
        {
            std::ifstream file(path, std::ios::binary);
            if (!file)
            {
                FAIL("the shader library " << std::filesystem::absolute(path) << " is missing");
            }
            const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            if (text.empty())
            {
                FAIL("the shader library " << std::filesystem::absolute(path) << " is empty");
            }
            const auto* begin = reinterpret_cast<const std::byte*>(text.data());
            return { begin, begin + text.size() };
        }

        // A `sets` build loads the containers of the sets modules.
#if defined(ROJORHI_VULKAN_SETS)
        constexpr std::string_view kLibraryExtension = ".sets.vklib";
#else
        constexpr std::string_view kLibraryExtension = ".vklib";
#endif

        std::filesystem::path libraryPath(std::string_view name)
        {
            return std::filesystem::path("Shaders") / (std::string(name) + std::string(kLibraryExtension));
        }

        // Read on first use and kept for the process.
        const std::vector<std::byte>& standardBytes()
        {
            static const std::vector<std::byte> bytes = readLibrary(libraryPath("Standard"));
            return bytes;
        }
    } // namespace

    NativeGraphicsQueue nativeGraphicsQueue(Device device)
    {
        const DeviceImpl& impl = DeviceImpl::of(device);
        const QueueImpl& graphics = impl.queues[static_cast<size_t>(QueueType::Graphics)];
        return { impl.device, graphics.native, graphics.slot.family, impl.vkd };
    }

    std::vector<std::byte> standardLibrary()
    {
        return standardBytes();
    }

    // The container's second line is `abi <N>`; replacing it leaves the SPIR-V byte counts unchanged.
    std::vector<std::byte> libraryStampedWith(uint32_t abi)
    {
        std::vector<std::byte> bytes = standardBytes();
        const auto newline = [&](size_t from) {
            return std::find(bytes.begin() + static_cast<std::ptrdiff_t>(from), bytes.end(), std::byte{ '\n' }) - bytes.begin();
        };
        const size_t start = static_cast<size_t>(newline(0)) + 1;
        const size_t end = static_cast<size_t>(newline(start));
        REQUIRE(end < bytes.size());
        const std::string line = "abi " + std::to_string(abi);
        const auto* text = reinterpret_cast<const std::byte*>(line.data());
        bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.begin() + static_cast<std::ptrdiff_t>(end));
        bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(start), text, text + line.size());
        return bytes;
    }

    std::vector<std::byte> foreignLibrary()
    {
        const std::string_view text = "rojorhi.null.shaderlibrary\nabi 1\nentry vsMain vertex\n";
        const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
        return { bytes, bytes + text.size() };
    }

    // Fails the running case through Catch2, so it is called from a test thread.
    std::vector<std::byte> shaderLibraryFile(std::string_view name)
    {
        return readLibrary(libraryPath(name));
    }

    // No Vulkan library of an earlier release exists: 1.0.x had no Vulkan backend.
    std::vector<std::byte> releasedLibraryFile(std::string_view, std::string_view)
    {
        return {};
    }

#if !defined(ROJORHI_VULKAN_PRESENTS)
    void* surface(uint32_t)
    {
        FAIL("the Vulkan test support has no surface on this platform");
    }
#endif

    // Reads the core texture record's extent because the Vulkan texture payload stores no extent.
    Extent2D swapchainImageExtent(Device device, Texture image)
    {
        const Extent3D extent = core::coreOf(device).pool<Texture>().lookup(image).record->extent;
        return { extent.width, extent.height };
    }

    std::optional<Extent2D> nativeSwapchainExtent(Swapchain)
    {
        // Vulkan stores the requested extent in the core and keeps no extent on the native generation.
        return std::nullopt;
    }

    bool runsOnGpu()
    {
        return true;
    }

    bool refusesOneDimensionalRenderTargets()
    {
        return false;
    }

    bool hostWaitsBlock()
    {
        return true;
    }

    bool buffersAreBlockRanges()
    {
#if defined(ROJORHI_VULKAN_SETS)
        return true;
#else
        return false;
#endif
    }

    bool colorSpaceMayBeRefused(
        [[maybe_unused]] Device device, [[maybe_unused]] void* window, [[maybe_unused]] Format format, [[maybe_unused]] ColorSpace colorSpace
    )
    {
#if defined(ROJORHI_VULKAN_PRESENTS)
#if defined(__ANDROID__)
        // Chapter 11: Vulkan on Android refuses every color space but SRGB, whatever the surface lists.
        if (colorSpace != ColorSpace::SRGB)
        {
            return true;
        }
#endif
        const DeviceImpl& impl = DeviceImpl::of(device);
        if (impl.presentation.spareQueue == VK_NULL_HANDLE || !impl.surfaceExtensions.platformSurface)
        {
            return true;
        }
        const NativeTestSurface surface(impl, window);
        if (!surface.supportsGraphics())
        {
            return true;
        }
        constexpr VkColorSpaceKHR spaces[] = { VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT, VK_COLOR_SPACE_HDR10_ST2084_EXT };
        const auto formats = vulkan::enumerate<VkSurfaceFormatKHR>("vkGetPhysicalDeviceSurfaceFormatsKHR", [&](uint32_t* count, VkSurfaceFormatKHR* data) {
            return impl.vki.vkGetPhysicalDeviceSurfaceFormatsKHR(impl.physical, surface.surface, count, data);
        });
        REQUIRE(formats.has_value());
        const VkFormat nativeFormat = vulkan::nativeFormat(format);
        return std::ranges::none_of(*formats, [&](const VkSurfaceFormatKHR& entry) {
            return entry.format == nativeFormat && entry.colorSpace == spaces[static_cast<size_t>(colorSpace)];
        });
#else
        FAIL("the Vulkan test support has no surface on this platform");
#endif
    }

    bool presentModeMayBeRefused([[maybe_unused]] Device device, [[maybe_unused]] void* window, [[maybe_unused]] PresentMode mode)
    {
#if defined(ROJORHI_VULKAN_PRESENTS)
        const DeviceImpl& impl = DeviceImpl::of(device);
        if (impl.presentation.spareQueue == VK_NULL_HANDLE || !impl.surfaceExtensions.platformSurface)
        {
            return true;
        }
        const NativeTestSurface surface(impl, window);
        if (!surface.supportsGraphics())
        {
            return true;
        }
        constexpr VkPresentModeKHR nativeModes[] = { VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR };
        const auto modes = vulkan::enumerate<VkPresentModeKHR>("vkGetPhysicalDeviceSurfacePresentModesKHR", [&](uint32_t* count, VkPresentModeKHR* data) {
            return impl.vki.vkGetPhysicalDeviceSurfacePresentModesKHR(impl.physical, surface.surface, count, data);
        });
        REQUIRE(modes.has_value());
        return std::ranges::find(*modes, nativeModes[static_cast<size_t>(mode)]) == modes->end();
#else
        FAIL("the Vulkan test support has no surface on this platform");
#endif
    }

    bool imageCountMayBeRefused([[maybe_unused]] Device device, [[maybe_unused]] void* window, [[maybe_unused]] uint32_t imageCount)
    {
#if defined(ROJORHI_VULKAN_PRESENTS)
        const DeviceImpl& impl = DeviceImpl::of(device);
        if (impl.presentation.spareQueue == VK_NULL_HANDLE || !impl.surfaceExtensions.platformSurface)
        {
            return false;
        }
        const NativeTestSurface surface(impl, window);
        if (!surface.supportsGraphics())
        {
            return false;
        }
        const VkPhysicalDeviceSurfaceInfo2KHR info{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR, nullptr, surface.surface };
        VkSurfaceCapabilities2KHR caps{ VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR };
        REQUIRE(impl.vki.vkGetPhysicalDeviceSurfaceCapabilities2KHR(impl.physical, &info, &caps) == VK_SUCCESS);
        const uint32_t maximum = caps.surfaceCapabilities.maxImageCount;
        return maximum != 0 && imageCount > maximum;
#else
        FAIL("the Vulkan test support has no surface on this platform");
#endif
    }

    bool resizeExtentMayBeRefused([[maybe_unused]] Device device, [[maybe_unused]] Swapchain swapchain, [[maybe_unused]] Extent2D extent)
    {
#if defined(ROJORHI_VULKAN_PRESENTS)
        const DeviceImpl& impl = DeviceImpl::of(device);
        const VkSurfacePresentModeKHR mode{ VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_KHR, nullptr, VK_PRESENT_MODE_FIFO_KHR };
        const VkPhysicalDeviceSurfaceInfo2KHR surface{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR, &mode, SwapchainImpl::of(swapchain).surface };
        VkSurfacePresentScalingCapabilitiesKHR scaling{ VK_STRUCTURE_TYPE_SURFACE_PRESENT_SCALING_CAPABILITIES_KHR };
        VkSurfaceCapabilities2KHR caps{ VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR, &scaling };
        REQUIRE(impl.vki.vkGetPhysicalDeviceSurfaceCapabilities2KHR(impl.physical, &surface, &caps) == VK_SUCCESS);
        const bool stretch = (scaling.supportedPresentScaling & VK_PRESENT_SCALING_STRETCH_BIT_KHR) != 0;
        const VkExtent2D min = stretch ? scaling.minScaledImageExtent : caps.surfaceCapabilities.minImageExtent;
        const VkExtent2D max = stretch ? scaling.maxScaledImageExtent : caps.surfaceCapabilities.maxImageExtent;
        const auto concrete = [stretch](VkExtent2D bound) { return !stretch || bound.width != UINT32_MAX || bound.height != UINT32_MAX; };
        return (concrete(min) && (extent.width < min.width || extent.height < min.height)) ||
               (concrete(max) && (extent.width > max.width || extent.height > max.height));
#else
        FAIL("the Vulkan test support has no surface on this platform");
#endif
    }

    std::string_view misplacedClearEndsRecording()
    {
        return {};
    }

    std::string_view upscalesNeverComplete()
    {
        return {};
    }

    std::string_view fusesPreciseArithmetic()
    {
        return {};
    }

    std::string_view formatPending(Format)
    {
        return {};
    }
} // namespace rojoRHI::test
