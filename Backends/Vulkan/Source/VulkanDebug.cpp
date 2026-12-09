//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanDebug.cpp
/// @brief Implements the Vulkan debug selection, the validation messenger and object names.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanDebug.h"

#include "Base/Log.h"
#include "VulkanCommon.h"

#include <cstdlib>
#include <format>
#include <optional>
#include <string>

namespace rojoRHI::vulkan {
    namespace {
        // The loader and the layers call it from their own frames, so nothing may unwind out of it: an allocation that
        // fails while the message is formatted or logged reaches std::terminate here, as in a public entry (ADR 0054).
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
} // namespace rojoRHI::vulkan
