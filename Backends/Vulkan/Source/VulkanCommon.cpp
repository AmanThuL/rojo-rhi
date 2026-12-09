//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanCommon.cpp
/// @brief Implements the shared Vulkan helpers: native failures, and an unimplemented entry's refusal and abort.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanCommon.h"

#include "Base/Log.h"

#include <cstdlib>
#include <format>

namespace rojoRHI::vulkan {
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
