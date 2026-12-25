#include <rojoRHI/RHI.h>
#ifdef ROJORHI_CONSUMER_IMGUI
#include <rojoRHI/ImGuiAdapter.h>
#endif

#include <cstdio>

// A consumer of the CMake build: it creates a device on the configured backend, reads one capability and destroys the
// device, so the library compiles, links and runs from the consumer's own project. With an ImGui target of its own it
// also initializes and shuts down the adapter, which loads the shader library the build embedded.
int main()
{
    // The consumer and the library must agree on NDEBUG. A Debug build of the library contains the validation tracker
    // and creates a validating device; a Release build contains none and returns ErrorCategory::Unsupported.
    rojoRHI::Result<rojoRHI::Device> validating = rojoRHI::createDevice({ .validation = true, .label = "cmake-consumer-validation" });
#ifdef NDEBUG
    if (validating || validating.error().category != rojoRHI::ErrorCategory::Unsupported)
    {
        std::fprintf(stderr, "a Release consumer's validating device was not refused with Unsupported\n");
        return 1;
    }
#else
    if (!validating)
    {
        std::fprintf(stderr, "a Debug consumer's validating device failed: %s\n", validating.error().message.c_str());
        return 1;
    }
    rojoRHI::destroyDevice(*validating);
#endif

    rojoRHI::Result<rojoRHI::Device> device = rojoRHI::createDevice({ .label = "cmake-consumer" });
    if (!device)
    {
        std::fprintf(stderr, "createDevice failed: %s\n", device.error().message.c_str());
        return 1;
    }
    const uint32_t maxViews = device->capabilities().maxViews;
#ifdef ROJORHI_CONSUMER_IMGUI
    ImGui::CreateContext();
    const rojoRHI::Result<void> adapter = rojoRHI::imgui::init({ .device = *device });
    if (!adapter)
    {
        std::fprintf(stderr, "rojoRHI::imgui::init failed: %s\n", adapter.error().message.c_str());
        return 1;
    }
    rojoRHI::imgui::shutdown();
    ImGui::DestroyContext();
#endif
    rojoRHI::destroyDevice(*device);
    std::printf("RojoRHI %d.%d.%d: maxViews %u\n", ROJORHI_VERSION_MAJOR, ROJORHI_VERSION_MINOR, ROJORHI_VERSION_PATCH, maxViews);
    return maxViews == 0 ? 1 : 0;
}
