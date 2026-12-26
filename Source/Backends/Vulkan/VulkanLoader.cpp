//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanLoader.cpp
/// @brief Implements the Vulkan loader, dispatch tables, debug messenger, object names and shared result helpers; `VulkanCommon.h` declares them.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanCommon.h"

#include "Base/Assert.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__linux__)
#include <dlfcn.h>
#else
#error VulkanLoader requires Windows or Linux
#endif

#include <cstdlib>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace rojoRHI::vulkan {
    namespace {
        std::unexpected<Error> missing(std::string_view what)
        {
            return std::unexpected(Error{ ErrorCategory::Unsupported, std::format("the Vulkan loader does not provide {}", what) });
        }

#if defined(_WIN32)
        // The Vulkan floor runs on Windows 11, build 22000 or later. RtlGetVersion reports the true build whatever the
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
#elif defined(__ANDROID__)
        void* module = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        if (module == nullptr)
        {
            const char* reason = dlerror();
            return std::unexpected(
                Error{ ErrorCategory::Unsupported,
                       std::format("no Vulkan loader: libvulkan.so could not be loaded ({})", reason != nullptr ? reason : "unknown error") }
            );
        }
        Loader loader;
        loader.m_module.reset(module);
        loader.vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(module, "vkGetInstanceProcAddr"));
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
#elif defined(__ANDROID__) && defined(ROJORHI_VULKAN_SETS)
        return loader;
#elif defined(__ANDROID__)
        return std::unexpected(
            Error{ ErrorCategory::Unsupported,
                   "the Vulkan floor's platform on Android takes the sets binding (xmake --rojorhi_vulkan_binding=sets, CMake -DROJORHI_VULKAN_BINDING=sets), "
                   "and this is a heap build" }
        );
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
        ROJORHI_VULKAN_BLOCK_FUNCTIONS(ROJORHI_VULKAN_LOAD_DEVICE)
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
        extensions.platformSurface &= extensions.surface;
        extensions.surfaceCapabilities2 &= extensions.surface;
        extensions.swapchainColorspace &= extensions.surface;
#if defined(ROJORHI_VULKAN_PRESENTS)
        if (extensions.platformSurface)
        {
            bool complete = true;
            ROJORHI_VULKAN_PLATFORM_SURFACE_FUNCTIONS(ROJORHI_VULKAN_LOAD_OPTIONAL)
            extensions.platformSurface = complete;
        }
#endif
        if (extensions.surfaceCapabilities2)
        {
            bool complete = true;
            ROJORHI_VULKAN_SURFACE_CAPABILITIES2_FUNCTIONS(ROJORHI_VULKAN_LOAD_OPTIONAL)
            extensions.surfaceCapabilities2 = complete;
        }
        extensions.surfaceMaintenance1 &= extensions.surfaceCapabilities2;
        extensions.surfaceMaintenance1Ext &= extensions.surfaceCapabilities2;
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
        extensions.swapchainMaintenance1Ext &= extensions.swapchain;
        if (extensions.presentFences())
        {
            bool complete = true;
            ROJORHI_VULKAN_PRESENT_FENCE_FUNCTIONS(ROJORHI_VULKAN_LOAD_OPTIONAL)
            extensions.swapchainMaintenance1 &= complete;
            extensions.swapchainMaintenance1Ext &= complete;
        }
        if (extensions.presentWait2)
        {
            bool complete = true;
            ROJORHI_VULKAN_PRESENT_WAIT2_FUNCTIONS(ROJORHI_VULKAN_LOAD_OPTIONAL)
            extensions.presentWait2 = complete;
        }
#undef ROJORHI_VULKAN_LOAD_OPTIONAL
    }

    namespace {
        // The loader and the layers call it from their own frames, so nothing may unwind out of it: an allocation that
        // fails while the message is formatted or logged reaches std::terminate here, as in a public entry.
        VKAPI_ATTR VkBool32 VKAPI_CALL forward(
            VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types, const VkDebugUtilsMessengerCallbackDataEXT* data, void*
        ) noexcept
        {
            forwardDebugMessage(severity, types, *data, [](std::string_view id, std::string_view text) { return std::format("Vulkan {}: {}", id, text); });
            return VK_FALSE;
        }
    } // namespace

    std::optional<MessageSeverity> forwardedSeverity(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types, std::string_view id, std::string_view text
    )
    {
        const bool error = (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0;
        const bool aboutLayer = text.starts_with("Layer ") || text.starts_with("Removing layer ");
        if (!error && aboutLayer && types == VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT && id == "Loader Message")
        {
            return std::nullopt;
        }
        return error ? MessageSeverity::Error : MessageSeverity::Warning;
    }

    void forwardDebugMessage(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT types,
        const VkDebugUtilsMessengerCallbackDataEXT& data,
        DebugMessageFormatter formatMessage
    ) noexcept
    {
        const bool error = (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0;
        const std::string_view id = data.pMessageIdName != nullptr ? data.pMessageIdName : "-";
        const std::string_view text = data.pMessage != nullptr ? data.pMessage : "";
        // Only a validation error is misuse. The loader reports general messages too, about the implicit layers a
        // machine installs (overlays and capture hooks), and those are logged, never fatal.
        if (error && (types & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT) != 0)
        {
            // The message reaches stderr even when a callback keeps it, so the abort never hides its cause.
            base::emitFatal(formatMessage(id, text));
            std::abort();
        }
        if (const std::optional<MessageSeverity> forwarded = forwardedSeverity(severity, types, id, text))
        {
            base::emitMessage(*forwarded, formatMessage(id, text));
        }
    }

    DebugSelection debugSelection()
    {
        DebugSelection selection;
#if defined(ROJORHI_VULKAN_DEBUG_LAYER)
        selection.validationLayer = true;
#elif defined(ROJORHI_VULKAN_DEBUG_SYNC)
        selection.validationLayer = true;
        selection.syncValidation = true;
#elif !defined(ROJORHI_VULKAN_DEBUG_OFF) && !defined(NDEBUG)
        selection.validationLayer = true;
#endif
#ifndef NDEBUG
        selection.debugUtilsRequired = true;
#endif
        return selection;
    }

    VkDebugUtilsMessengerCreateInfoEXT messengerInfo()
    {
        VkDebugUtilsMessengerCreateInfoEXT info{ VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
        info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        info.messageType =
            VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        info.pfnUserCallback = forward;
        return info;
    }

    Result<void> Messenger::create(const InstanceTable& table, VkInstance instance)
    {
        const VkDebugUtilsMessengerCreateInfoEXT info = messengerInfo();
        if (const VkResult result = table.vkCreateDebugUtilsMessengerEXT(instance, &info, nullptr, &m_messenger); result != VK_SUCCESS)
        {
            m_messenger = VK_NULL_HANDLE;
            return std::unexpected(failure(result, "vkCreateDebugUtilsMessengerEXT"));
        }
        return {};
    }

    void Messenger::destroy(const InstanceTable& table, VkInstance instance)
    {
        if (m_messenger != VK_NULL_HANDLE)
        {
            table.vkDestroyDebugUtilsMessengerEXT(instance, m_messenger, nullptr);
            m_messenger = VK_NULL_HANDLE;
        }
    }

    void setName(const InstanceTable& table, VkDevice device, VkObjectType type, uint64_t handle, const char* label)
    {
        if (table.vkSetDebugUtilsObjectNameEXT == nullptr)
        {
            return;
        }
        VkDebugUtilsObjectNameInfoEXT info{ VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT };
        info.objectType = type;
        info.objectHandle = handle;
        info.pObjectName = label;
        // A name is a diagnostic: a failure to set one leaves the object unnamed.
        static_cast<void>(table.vkSetDebugUtilsObjectNameEXT(device, &info));
    }

    void setName(const InstanceTable& table, VkDevice device, VkObjectType type, uint64_t handle, std::string_view label)
    {
        if (table.vkSetDebugUtilsObjectNameEXT != nullptr)
        {
            const std::string name(label);
            setName(table, device, type, handle, name.c_str());
        }
    }

    namespace {
        [[noreturn]] void failResult(VkResult result, std::string_view what)
        {
            ROJORHI_LOG_FATAL("{} failed with {}", what, resultName(result));
            std::abort();
        }
    } // namespace

    std::string resultName(VkResult result)
    {
        switch (result)
        {
        case VK_SUCCESS: return "VK_SUCCESS";
        case VK_INCOMPLETE: return "VK_INCOMPLETE";
        case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
        case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
        case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
        case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
        case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
        case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
        case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
        case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
        case VK_ERROR_UNKNOWN: return "VK_ERROR_UNKNOWN";
        case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
        case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
        case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
        default: return std::format("VkResult {}", static_cast<int>(result));
        }
    }

    Error failure(VkResult result, std::string_view what)
    {
        ErrorCategory category = ErrorCategory::DriverFailure;
        switch (result)
        {
        case VK_ERROR_OUT_OF_HOST_MEMORY:
        case VK_ERROR_OUT_OF_DEVICE_MEMORY: category = ErrorCategory::OutOfMemory; break;
        case VK_ERROR_LAYER_NOT_PRESENT:
        case VK_ERROR_EXTENSION_NOT_PRESENT:
        case VK_ERROR_FEATURE_NOT_PRESENT:
        case VK_ERROR_INCOMPATIBLE_DRIVER: category = ErrorCategory::Unsupported; break;
        default: break;
        }
        return Error{ category, std::format("{} failed with {}", what, resultName(result)) };
    }

    void notImplemented(std::string_view entry)
    {
        ROJORHI_LOG_ERROR("{} is not implemented by the Vulkan backend", entry);
        std::abort();
    }

    std::unexpected<Error> unsupported(std::string_view entry)
    {
        return std::unexpected(Error{ ErrorCategory::Unsupported, std::format("{} is not supported by the Vulkan backend", entry) });
    }

    void requireSuccess(VkResult result, std::string_view what)
    {
        if (result != VK_SUCCESS)
        {
            failResult(result, what);
        }
    }

    void failFormattedResult(VkResult result, std::string_view what, std::format_args args)
    {
        failResult(result, std::vformat(what, args));
    }
} // namespace rojoRHI::vulkan
