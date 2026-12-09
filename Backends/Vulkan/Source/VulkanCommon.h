//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanCommon.h
/// @brief Declares the shared Vulkan helpers: native failures, and an unimplemented entry's refusal and abort.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "VulkanApi.h"

#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI::vulkan {
    // The enumerator's name, such as "VK_ERROR_INITIALIZATION_FAILED", or its value for one this list lacks.
    std::string resultName(VkResult result);

    // `OutOfMemory` for the two out-of-memory results, `Unsupported` for a missing layer, extension or feature or an
    // incompatible driver, and `DriverFailure` otherwise; the message names `what` and the result.
    Error failure(VkResult result, std::string_view what);

    // The items of a Vulkan list, through `call(&count, data)`: one call for the count, then one for the items, again
    // while the second returns VK_INCOMPLETE, the list having grown in between. A count of 0 is the empty list. Any other
    // result is `failure`'s.
    template<typename T, typename Call> Result<std::vector<T>> enumerate(std::string_view what, Call call)
    {
        std::vector<T> items;
        for (;;)
        {
            uint32_t count = 0;
            if (const VkResult result = call(&count, static_cast<T*>(nullptr)); result != VK_SUCCESS)
            {
                return std::unexpected(failure(result, what));
            }
            // An empty list ends here: a second call through an empty vector's null data would count again, and a list
            // that grew in between would read as items never written.
            if (count == 0)
            {
                items.clear();
                return items;
            }
            items.resize(count);
            const VkResult result = call(&count, items.data());
            if (result == VK_INCOMPLETE)
            {
                continue;
            }
            if (result != VK_SUCCESS)
            {
                return std::unexpected(failure(result, what));
            }
            items.resize(count);
            return items;
        }
    }

    // Logs that the Vulkan backend does not implement `entry`, named `Class::member`, then aborts, in every build.
    [[noreturn]] void notImplemented(std::string_view entry);

    // Returns the `Unsupported` error an entry that returns a `Result` gives, naming `entry` as `Class::member`.
    std::unexpected<Error> unsupported(std::string_view entry);

    // For a call whose entry returns nothing, so cannot report a failure: logs `what` and the result, then aborts, in
    // every build. A lost device is one such failure, and nothing the backend does after it would complete.
    void requireSuccess(VkResult result, std::string_view what);

    [[noreturn]] void failFormattedResult(VkResult result, std::string_view what, std::format_args args);

    template<typename... Args>
        requires(sizeof...(Args) > 0)
    void requireSuccess(VkResult result, std::format_string<Args...> what, Args&&... args)
    {
        if (result != VK_SUCCESS)
        {
            failFormattedResult(result, what.get(), std::make_format_args(args...));
        }
    }
} // namespace rojoRHI::vulkan
