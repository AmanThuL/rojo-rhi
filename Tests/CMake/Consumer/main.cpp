#include <rojoRHI/RHI.h>

#include <cstdio>

// A consumer of the CMake build: it creates a device on the configured backend, reads one capability and destroys the
// device, so the library compiles, links and runs from the consumer's own project.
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
    rojoRHI::destroyDevice(*device);
    std::printf("RojoRHI %d.%d.%d: maxViews %u\n", ROJORHI_VERSION_MAJOR, ROJORHI_VERSION_MINOR, ROJORHI_VERSION_PATCH, maxViews);
    return maxViews == 0 ? 1 : 0;
}
