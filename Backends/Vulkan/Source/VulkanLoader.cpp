//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanLoader.cpp
/// @brief Implements the run-time load of the Vulkan loader and of the instance and device function tables.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanLoader.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__linux__)
#include <dlfcn.h>
#else
#error VulkanLoader requires Windows or Linux
#endif

#include <format>
#include <string_view>
#include <utility>

namespace rojoRHI::vulkan {
    namespace {
        std::unexpected<Error> missing(std::string_view what)
        {
            return std::unexpected(Error{ ErrorCategory::Unsupported, std::format("the Vulkan loader does not provide {}", what) });
        }

#if defined(_WIN32)
        // ADR 0050's floor runs on Windows 11, build 22000 or later. RtlGetVersion reports the true build whatever the
        // executable's compatibility manifest says, as the D3D12 backend reads it.
        Result<void> checkWindows()
        {
            using RtlGetVersionFunction = LONG(WINAPI*)(RTL_OSVERSIONINFOW*);
            constexpr ULONG kMinimumBuild = 22'000;
            const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
            const auto rtlGetVersion = ntdll != nullptr ? reinterpret_cast<RtlGetVersionFunction>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
            RTL_OSVERSIONINFOW version = {};
            version.dwOSVersionInfoSize = static_cast<ULONG>(sizeof(version));
            if (rtlGetVersion == nullptr || rtlGetVersion(&version) != 0)
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported, "Windows 11 (build 22000) or later is required, and RtlGetVersion did not report the build" }
                );
            }
            if (version.dwBuildNumber < kMinimumBuild)
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported, std::format("Windows 11 (build 22000) or later is required; this is build {}", version.dwBuildNumber) }
                );
            }
            return {};
        }
#endif
    } // namespace

    void Loader::Release::operator()(void* module) const
    {
#if defined(_WIN32)
        FreeLibrary(static_cast<HMODULE>(module));
#elif defined(__linux__)
        dlclose(module);
#endif
    }

    Result<Loader> Loader::open()
    {
#if defined(_WIN32)
        if (Result<void> windows = checkWindows(); !windows)
        {
            return std::unexpected(std::move(windows.error()));
        }
        HMODULE module = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (module == nullptr)
        {
            return std::unexpected(
                Error{ ErrorCategory::Unsupported, std::format("no Vulkan loader: vulkan-1.dll is not in the system directory (error {})", GetLastError()) }
            );
        }
        Loader loader;
        loader.m_module.reset(module);
        loader.vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(module, "vkGetInstanceProcAddr")));
#elif defined(__linux__)
        void* module = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
        if (module == nullptr)
        {
            const char* reason = dlerror();
            return std::unexpected(
                Error{ ErrorCategory::Unsupported,
                       std::format("no Vulkan loader: libvulkan.so.1 could not be loaded ({})", reason != nullptr ? reason : "unknown error") }
            );
        }
        Loader loader;
        loader.m_module.reset(module);
        loader.vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(module, "vkGetInstanceProcAddr"));
#endif
        if (loader.vkGetInstanceProcAddr == nullptr)
        {
            return missing("vkGetInstanceProcAddr");
        }
#define ROJORHI_VULKAN_LOAD_GLOBAL(name)                                                                                                                       \
    loader.name = reinterpret_cast<PFN_##name>(loader.vkGetInstanceProcAddr(VK_NULL_HANDLE, #name));                                                           \
    if (loader.name == nullptr)                                                                                                                                \
    {                                                                                                                                                          \
        return missing(#name);                                                                                                                                 \
    }
        ROJORHI_VULKAN_GLOBAL_FUNCTIONS(ROJORHI_VULKAN_LOAD_GLOBAL)
#undef ROJORHI_VULKAN_LOAD_GLOBAL
#if defined(_WIN32)
        return loader;
#elif defined(__linux__)
        return std::unexpected(Error{ ErrorCategory::Unsupported, "the Vulkan floor's platform is Windows 11 x64, and this is Linux" });
#endif
    }

    Result<void> loadInstanceTable(const Loader& loader, VkInstance instance, bool debugUtils, InstanceTable& table)
    {
#define ROJORHI_VULKAN_LOAD_INSTANCE(name)                                                                                                                     \
    table.name = reinterpret_cast<PFN_##name>(loader.vkGetInstanceProcAddr(instance, #name));                                                                  \
    if (table.name == nullptr)                                                                                                                                 \
    {                                                                                                                                                          \
        return missing(#name);                                                                                                                                 \
    }
        ROJORHI_VULKAN_INSTANCE_FUNCTIONS(ROJORHI_VULKAN_LOAD_INSTANCE)
        if (debugUtils)
        {
            ROJORHI_VULKAN_DEBUG_FUNCTIONS(ROJORHI_VULKAN_LOAD_INSTANCE)
        }
#undef ROJORHI_VULKAN_LOAD_INSTANCE
        return {};
    }

    Result<void> loadDeviceTable(const InstanceTable& instance, VkDevice device, DeviceTable& table)
    {
#define ROJORHI_VULKAN_LOAD_DEVICE(name)                                                                                                                       \
    table.name = reinterpret_cast<PFN_##name>(instance.vkGetDeviceProcAddr(device, #name));                                                                    \
    if (table.name == nullptr)                                                                                                                                 \
    {                                                                                                                                                          \
        return missing(#name);                                                                                                                                 \
    }
        ROJORHI_VULKAN_DEVICE_FUNCTIONS(ROJORHI_VULKAN_LOAD_DEVICE)
#undef ROJORHI_VULKAN_LOAD_DEVICE
        return {};
    }

    void loadSurfaceEntries(const Loader& loader, VkInstance instance, InstanceTable& table, SurfaceExtensions& extensions)
    {
#define ROJORHI_VULKAN_LOAD_OPTIONAL(name)                                                                                                                     \
    table.name = reinterpret_cast<PFN_##name>(loader.vkGetInstanceProcAddr(instance, #name));                                                                  \
    complete &= table.name != nullptr;
        if (extensions.surface)
        {
            bool complete = true;
            ROJORHI_VULKAN_SURFACE_FUNCTIONS(ROJORHI_VULKAN_LOAD_OPTIONAL)
            extensions.surface = complete;
        }
        extensions.win32Surface &= extensions.surface;
        extensions.surfaceCapabilities2 &= extensions.surface;
        extensions.swapchainColorspace &= extensions.surface;
#if defined(_WIN32)
        if (extensions.win32Surface)
        {
            bool complete = true;
            ROJORHI_VULKAN_WIN32_SURFACE_FUNCTIONS(ROJORHI_VULKAN_LOAD_OPTIONAL)
            extensions.win32Surface = complete;
        }
#endif
        if (extensions.surfaceCapabilities2)
        {
            bool complete = true;
            ROJORHI_VULKAN_SURFACE_CAPABILITIES2_FUNCTIONS(ROJORHI_VULKAN_LOAD_OPTIONAL)
            extensions.surfaceCapabilities2 = complete;
        }
        extensions.surfaceMaintenance1 &= extensions.surfaceCapabilities2;
#undef ROJORHI_VULKAN_LOAD_OPTIONAL
    }

    void loadSwapchainEntries(const InstanceTable& instance, VkDevice device, DeviceTable& table, SwapchainExtensions& extensions)
    {
#define ROJORHI_VULKAN_LOAD_OPTIONAL(name)                                                                                                                     \
    table.name = reinterpret_cast<PFN_##name>(instance.vkGetDeviceProcAddr(device, #name));                                                                    \
    complete &= table.name != nullptr;
        if (extensions.swapchain)
        {
            bool complete = true;
            ROJORHI_VULKAN_SWAPCHAIN_FUNCTIONS(ROJORHI_VULKAN_LOAD_OPTIONAL)
            extensions.swapchain = complete;
        }
        extensions.presentId2 &= extensions.swapchain;
        extensions.presentWait2 &= extensions.presentId2;
        extensions.swapchainMaintenance1 &= extensions.swapchain;
        if (extensions.swapchainMaintenance1)
        {
            bool complete = true;
            ROJORHI_VULKAN_PRESENT_FENCE_FUNCTIONS(ROJORHI_VULKAN_LOAD_OPTIONAL)
            extensions.swapchainMaintenance1 = complete;
        }
        if (extensions.presentWait2)
        {
            bool complete = true;
            ROJORHI_VULKAN_PRESENT_WAIT2_FUNCTIONS(ROJORHI_VULKAN_LOAD_OPTIONAL)
            extensions.presentWait2 = complete;
        }
#undef ROJORHI_VULKAN_LOAD_OPTIONAL
    }
} // namespace rojoRHI::vulkan
