//----------------------------------------------------------------------------------------------------------------------
/// @file PresentationConformanceTests.cpp
/// @brief Observes the acquire and present loop of chapter 11 on a GPU, through a surface outside any window.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Conformance.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <cstdint>

using namespace rojoRHI;

namespace {
    struct DeviceGuard
    {
        Device device;

        ~DeviceGuard()
        {
            destroyDevice(device);
        }
    };

    struct Frame
    {
        explicit Frame(Device device) : device(device)
        {
            device.beginFrame();
        }

        ~Frame()
        {
            device.endFrame();
        }

        Device device;
    };

    Swapchain requireCreatedSwapchain(const Result<Swapchain>& created)
    {
        if (!created)
        {
            INFO("swapchain creation failed with error category " << static_cast<int>(created.error().category) << " and message " << created.error().message);
            REQUIRE(created.has_value());
        }
        return *created;
    }

    void presentFrames(Device device, Swapchain swapchain, uint32_t frames, bool submit)
    {
        Queue graphics = device.queue(QueueType::Graphics);
        for (uint32_t frame = 1; frame <= frames; ++frame)
        {
            CAPTURE(frame);
            const Frame openFrame(device);
            const Texture image = swapchain.acquire();
            REQUIRE(image != Texture{});
            if (submit)
            {
                graphics.submit({});
            }
            graphics.present(swapchain);
        }
    }
} // namespace

TEST_CASE("every acquire returns an image within its deadline, for each image count, latency and framesInFlight", "[conformance]")
{
    test::requireGpu();
    const uint32_t imageCount = GENERATE(2u, 3u);
    const uint32_t maxLatency = GENERATE_COPY(range(1u, imageCount + 1));
    const uint32_t framesInFlight = GENERATE(2u, 3u);
    // Chapter 11: the graphics queue's submissions after an acquire are ordered after the display releases the image,
    // whether or not one comes between the acquire and the present.
    const bool submit = GENERATE(false, true);
    CAPTURE(imageCount, maxLatency, framesInFlight, submit);
    Device device = test::requireCreated(createDevice({ .framesInFlight = framesInFlight, .pipelineCacheData = false }), "device");
    const DeviceGuard guard{ device };
    Swapchain swapchain = requireCreatedSwapchain(device.createSwapchain(
        SwapchainDesc{
            .nativeSurface = test::surface(0), .format = device.capabilities().sdrSwapchainFormat, .imageCount = imageCount, .maxLatency = maxLatency }
    ));
    presentFrames(device, swapchain, 3 * framesInFlight, submit);
    device.destroy(swapchain);
}

TEST_CASE("a swapchain resized between frames goes on acquiring and presenting", "[conformance]")
{
    test::requireGpu();
    Device device = test::requireCreated(createDevice({ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    const DeviceGuard guard{ device };
    Swapchain swapchain =
        requireCreatedSwapchain(device.createSwapchain(SwapchainDesc{ .nativeSurface = test::surface(1), .format = device.capabilities().sdrSwapchainFormat }));
    presentFrames(device, swapchain, 6, true);
    constexpr Extent2D kResized{ 128, 96 };
    const bool mayBeRefused = test::resizeExtentMayBeRefused(device, swapchain, kResized);
    swapchain.resize(kResized);
    if (mayBeRefused)
    {
        const Frame openFrame(device);
        REQUIRE(swapchain.acquire() == Texture{});
    }
    else
    {
        presentFrames(device, swapchain, 6, true);
    }
    // The test surfaces are shared by the process, so the surface gets back the extent it started with.
    swapchain.resize({ 256, 256 });
    presentFrames(device, swapchain, 2, true);
    device.destroy(swapchain);
}

TEST_CASE("two swapchains acquire and present in the same frames", "[conformance]")
{
    test::requireGpu();
    Device device = test::requireCreated(createDevice({ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    const DeviceGuard guard{ device };
    Queue graphics = device.queue(QueueType::Graphics);
    Swapchain first =
        requireCreatedSwapchain(device.createSwapchain(SwapchainDesc{ .nativeSurface = test::surface(2), .format = device.capabilities().sdrSwapchainFormat }));
    Swapchain second = requireCreatedSwapchain(device.createSwapchain(
        SwapchainDesc{ .nativeSurface = test::surface(3), .format = device.capabilities().sdrSwapchainFormat, .imageCount = 2, .maxLatency = 1 }
    ));
    for (uint32_t frame = 1; frame <= 6; ++frame)
    {
        CAPTURE(frame);
        const Frame openFrame(device);
        const Texture a = first.acquire();
        const Texture b = second.acquire();
        REQUIRE(a != Texture{});
        REQUIRE(b != Texture{});
        graphics.submit({});
        graphics.present(first);
        graphics.present(second);
    }
    device.destroy(first);
    device.destroy(second);
}

TEST_CASE("an image cleared by a pass and moved to Present by a barrier presents in every frame", "[conformance]")
{
    test::requireGpu();
    // Chapter 11 lists both for SRGB; a surface that cannot take one refuses it.
    const Format format = GENERATE(Format::BGRA8Unorm, Format::RGBA8Unorm);
    CAPTURE(format == Format::BGRA8Unorm ? "BGRA8Unorm" : "RGBA8Unorm");
    // Outside Release the validation tracker checks the frame's barriers, among them VU-rojo-present-0018 (the last barrier
    // before the present moves the image to Present), so a missing barrier fails the case; a Release build, which refuses
    // validation, runs it as a smoke case.
#ifdef NDEBUG
    constexpr bool kValidation = false;
#else
    constexpr bool kValidation = true;
#endif
    Device device = test::requireCreated(createDevice({ .validation = kValidation, .framesInFlight = 2, .pipelineCacheData = false }), "device");
    const DeviceGuard guard{ device };
    Queue graphics = device.queue(QueueType::Graphics);
    // The test surfaces start at 256 by 256, the extent a new swapchain takes (chapter 11).
    constexpr uint32_t kExtent = 256;
    const Result<Swapchain> created = device.createSwapchain(SwapchainDesc{ .nativeSurface = test::surface(4), .format = format });
    if (!created && format != device.capabilities().sdrSwapchainFormat && created.error().category == ErrorCategory::Unsupported)
    {
        SKIP("the surface does not take this SDR format: " << created.error().message);
    }
    Swapchain swapchain = requireCreatedSwapchain(created);
    for (uint32_t frame = 1; frame <= 6; ++frame)
    {
        CAPTURE(frame);
        const Frame openFrame(device);
        const Texture image = swapchain.acquire();
        REQUIRE(image != Texture{});
        // Chapter 11's frame: from Undefined to ColorAttachment, render, then to Present before the present.
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.present");
        test::transition(list, image, Layout::Undefined, Layout::ColorAttachment);
        const std::array colors{ ColorAttachment{ .texture = image, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, kExtent, kExtent }, .label = "test.presentPass" });
        list.endRenderPass();
        test::transition(list, image, Layout::ColorAttachment, Layout::Present);
        list.end();
        graphics.submit(std::array{ list });
        graphics.present(swapchain);
    }
    device.destroy(swapchain);
}
