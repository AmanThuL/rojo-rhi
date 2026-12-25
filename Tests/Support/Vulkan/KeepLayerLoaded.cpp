//----------------------------------------------------------------------------------------------------------------------
/// @file KeepLayerLoaded.cpp
/// @brief Keeps the validation layer loaded for the life of an Android test process.
//----------------------------------------------------------------------------------------------------------------------
#if defined(__ANDROID__)

#include "Support/Death.h"
#include "VulkanCommon.h"

#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

namespace rojoRHI::test {
    namespace {
        // Android's loader unloads the layer with the last instance that enables it, and the layer loses two of the
        // process's 128 pthread keys at each reload. A process that loaded it for each device ran out of keys and died,
        // near its 62nd device. One instance held from the start of the run keeps the layer loaded.
        class KeepLayerLoaded final : public Catch::EventListenerBase
        {
          public:
            using Catch::EventListenerBase::EventListenerBase;

            void testRunStarting(const Catch::TestRunInfo&) override
            {
                // A death-test child runs one case, far from the limit.
                if (!vulkan::debugSelection().validationLayer || isDeathChild())
                {
                    return;
                }
                // A missing loader or layer leaves nothing to keep, and the runner's probe reports it.
                // Never destroyed, as its destructor would unload the library under the instance.
                static const auto* const loader = new Result<vulkan::Loader>(vulkan::Loader::open());
                if (!*loader)
                {
                    return;
                }
                const char* layer = vulkan::kValidationLayer.data();
                VkApplicationInfo application{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
                application.apiVersion = VK_API_VERSION_1_3;
                VkInstanceCreateInfo info{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
                info.pApplicationInfo = &application;
                info.enabledLayerCount = 1;
                info.ppEnabledLayerNames = &layer;
                // Never destroyed: the process's end releases it.
                static VkInstance held = VK_NULL_HANDLE;
                static_cast<void>((*loader)->vkCreateInstance(&info, nullptr, &held));
            }
        };
    } // namespace
} // namespace rojoRHI::test

CATCH_REGISTER_LISTENER(rojoRHI::test::KeepLayerLoaded)

#endif
