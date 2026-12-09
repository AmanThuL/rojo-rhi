//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanDebug.h
/// @brief Declares the Vulkan debug features a build selects, the validation messenger and object names.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "VulkanApi.h"
#include "VulkanLoader.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace rojoRHI::vulkan {
    // What `rojorhi_vulkan_debug` selects: `mode` (the validation layer in Debug builds, nothing in Release; the
    // default), `off`, `layer`, or `sync` (the layer with synchronization validation).
    struct DebugSelection
    {
        bool validationLayer = false;
        bool syncValidation = false;
        // VK_EXT_debug_utils: required in Debug builds, used in Release when the loader exposes it, so that labels reach
        // the native objects without ever failing creation there.
        bool debugUtilsRequired = false;
    };

    DebugSelection debugSelection();

    inline constexpr std::string_view kValidationLayer = "VK_LAYER_KHRONOS_validation";

    // The severity a message is forwarded with, or none. The loader's general warnings about a layer ("Layer ..." and
    // "Removing layer ...") describe the implicit layers a machine installs (overlays and capture hooks), not the
    // device, so they are not forwarded: a device reports nothing of another vendor's overlay. The loader's other
    // warnings, such as a driver it skipped, its errors, and every other message keep their own severity.
    std::optional<MessageSeverity> forwardedSeverity(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types, std::string_view id, std::string_view text
    );

    using DebugMessageFormatter = std::string (*)(std::string_view id, std::string_view text);
    void forwardDebugMessage(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT types,
        const VkDebugUtilsMessengerCallbackDataEXT& data,
        DebugMessageFormatter formatMessage
    ) noexcept;

    // Warnings and errors of every type. The layer may call it on any thread, so the library's message callback may run
    // on any thread. A validation error aborts the process once it has been forwarded, as a D3D12 debug-layer error does,
    // so that it fails the running case; the loader's general messages, about a machine's implicit layers, are only logged.
    VkDebugUtilsMessengerCreateInfoEXT messengerInfo();

    class Messenger
    {
      public:
        Messenger() = default;
        Messenger(const Messenger&) = delete;
        Messenger& operator=(const Messenger&) = delete;

        Result<void> create(const InstanceTable& table, VkInstance instance);

        // Does nothing when none was created.
        void destroy(const InstanceTable& table, VkInstance instance);

      private:
        VkDebugUtilsMessengerEXT m_messenger = VK_NULL_HANDLE;
    };

    // Does nothing when the instance has no VK_EXT_debug_utils.
    void setName(const InstanceTable& table, VkDevice device, VkObjectType type, uint64_t handle, const char* label);
    void setName(const InstanceTable& table, VkDevice device, VkObjectType type, uint64_t handle, std::string_view label);
} // namespace rojoRHI::vulkan
