//----------------------------------------------------------------------------------------------------------------------
/// @file SwapchainTests.cpp
/// @brief Tests swapchains and presentation against chapter 11.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Support/Backend.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    std::mutex g_warningsMutex;
    std::vector<std::string> g_warnings;

    [[maybe_unused]] void collectWarning(MessageSeverity severity, std::string_view message, void*)
    {
        if (severity == MessageSeverity::Warning)
        {
            const std::lock_guard lock(g_warningsMutex);
            g_warnings.emplace_back(message);
        }
    }

    void clearWarnings()
    {
        const std::lock_guard lock(g_warningsMutex);
        g_warnings.clear();
    }

    Swapchain makeSwapchain(Device device, uint32_t index = 0)
    {
        Result<Swapchain> created = device.createSwapchain(
            SwapchainDesc{ .nativeSurface = test::surface(index), .format = device.capabilities().sdrSwapchainFormat, .label = "test.swapchain" }
        );
        REQUIRE(created.has_value());
        return *created;
    }

    void moveImage(CommandList list, Texture image, Layout oldLayout, Layout newLayout)
    {
        const Access srcAccess = oldLayout == Layout::ColorAttachment ? Access::ColorAttachmentWrite : Access::None;
        const Access dstAccess = newLayout == Layout::ColorAttachment ? Access::ColorAttachmentWrite : Access::None;
        const std::array<TextureBarrier, 1> barriers{ TextureBarrier{ .texture = image,
                                                                      .range = { .mipCount = kAllMips },
                                                                      .srcStage = Stage::All,
                                                                      .srcAccess = srcAccess,
                                                                      .dstStage = Stage::All,
                                                                      .dstAccess = dstAccess,
                                                                      .oldLayout = oldLayout,
                                                                      .newLayout = newLayout } };
        list.barrier({}, {}, barriers);
    }

    bool namesIdentifier(std::string_view text, std::string_view name)
    {
        if (name.empty())
        {
            return false;
        }

        const auto isIdentifierCharacter = [](char character) {
            return (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') ||
                   character == '_';
        };
        for (auto start = text.find(name); start != std::string_view::npos; start = text.find(name, start + 1))
        {
            const auto end = start + name.size();
            if ((start == 0 || !isIdentifierCharacter(text[start - 1])) && (end == text.size() || !isIdentifierCharacter(text[end])))
            {
                return true;
            }
        }
        return false;
    }

    // One frame in chapter 11's order: acquire, render, present.
    Extent2D presentFrame(Device device, Swapchain swapchain)
    {
        device.beginFrame();
        const Texture image = swapchain.acquire();
        REQUIRE(image.bits != 0);
        const core::TextureRecord* desc = core::coreOf(device).pool<Texture>().checked(image, false);
        REQUIRE(desc != nullptr);
        const Extent2D extent{ desc->extent.width, desc->extent.height };
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        moveImage(list, image, Layout::Undefined, Layout::ColorAttachment);
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = image, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, 1, 1 } });
        list.endRenderPass();
        moveImage(list, image, Layout::ColorAttachment, Layout::Present);
        list.end();
        Queue queue = device.queue(QueueType::Graphics);
        const std::array<CommandList, 1> lists{ list };
        queue.submit(lists);
        queue.present(swapchain);
        device.endFrame();
        return extent;
    }

    void clearAndPresentImage(Device device, Swapchain swapchain, Texture image)
    {
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        test::transition(list, image, Layout::Undefined, Layout::ColorAttachment);
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = image, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, 1, 1 } });
        list.endRenderPass();
        test::transition(list, image, Layout::ColorAttachment, Layout::Present);
        list.end();
        Queue queue = device.queue(QueueType::Graphics);
        const std::array<CommandList, 1> lists{ list };
        queue.submit(lists);
        queue.present(swapchain);
    }
} // namespace

TEST_CASE("a swapchain is created from a description with every default", "[contract]")
{
    void* const surface = test::surface(0);
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Result<Swapchain> created = device.createSwapchain(SwapchainDesc{ .nativeSurface = surface });
    // Chapter 11: an Android surface need not list the default format, BGRA8Unorm, and creation then refuses it.
    if (!created && device.capabilities().sdrSwapchainFormat != SwapchainDesc{}.format && created.error().category == ErrorCategory::Unsupported &&
        created.error().message.contains("BGRA8Unorm"))
    {
        const std::string refusal = created.error().message;
        destroyDevice(device);
        SKIP("the surface does not take the default format: " << refusal);
    }
    CHECK(created.has_value());
    destroyDevice(device);
}

TEST_CASE("a swapchain that states the capabilities' SDR format is created and presents", "[contract]")
{
    void* const surface = test::surface(0);
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Format format = device.capabilities().sdrSwapchainFormat;
    const Result<Swapchain> created = device.createSwapchain(SwapchainDesc{ .nativeSurface = surface, .format = format });
    REQUIRE(created.has_value());
    presentFrame(device, *created);
    destroyDevice(device);
}

TEST_CASE("a swapchain that accepts its images as the latency bound is created and presents", "[contract]")
{
    void* const surface = test::surface(0);
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const uint32_t maxLatency : { 1u, 2u, 3u })
    {
        CAPTURE(maxLatency);
        const Result<Swapchain> created = device.createSwapchain(
            SwapchainDesc{
                .nativeSurface = surface, .format = device.capabilities().sdrSwapchainFormat, .maxLatency = maxLatency, .latencyBound = LatencyBound::Images }
        );
        INFO((created ? "ok" : created.error().message));
        REQUIRE(created.has_value());
        for (int frame = 0; frame < 8; ++frame)
        {
            presentFrame(device, *created);
        }
        device.destroy(*created);
    }
    destroyDevice(device);
}

TEST_CASE("a swapchain that states the other SDR format presents or is refused as Unsupported", "[contract]")
{
    void* const surface = test::surface(0);
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const bool bgraStated = device.capabilities().sdrSwapchainFormat == Format::BGRA8Unorm;
    const Format other = bgraStated ? Format::RGBA8Unorm : Format::BGRA8Unorm;
    const Result<Swapchain> created = device.createSwapchain(SwapchainDesc{ .nativeSurface = surface, .format = other });
    if (!created)
    {
        const Error error = created.error();
        destroyDevice(device);
        INFO(error.message);
        REQUIRE(error.category == ErrorCategory::Unsupported);
        CHECK(error.message.contains(bgraStated ? "RGBA8Unorm" : "BGRA8Unorm"));
        SKIP("the surface does not take the other SDR format: " << error.message);
    }
    presentFrame(device, *created);
    destroyDevice(device);
}

TEST_CASE("a swapchain for an unsupported window system returns Unsupported and creates nothing", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    int display = 0;
    void* surface = test::surface(0);
    const uint64_t createsBefore = device.counters().nativeCreateCalls;
    const uint64_t allocationsBefore = device.counters().cpuAllocations;
    for (const WindowSystem system : { WindowSystem::Xlib, WindowSystem::Xcb, WindowSystem::Wayland })
    {
        const Result<Swapchain> created =
            device.createSwapchain(SwapchainDesc{ .nativeSurface = surface, .label = "test.swapchain", .nativeDisplay = &display, .windowSystem = system });
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().category == ErrorCategory::Unsupported);
        CHECK_FALSE(created.error().message.empty());
        CHECK(device.counters().nativeCreateCalls == createsBefore);
        CHECK(device.counters().cpuAllocations == allocationsBefore);
    }
    destroyDevice(device);
}

TEST_CASE("each color space is created with its format", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Result<Swapchain> srgb = device.createSwapchain(
        { .nativeSurface = test::surface(0),
          .format = device.capabilities().sdrSwapchainFormat,
          .colorSpace = ColorSpace::SRGB,
          .imageCount = 2,
          .maxLatency = 1 }
    );
    CHECK(srgb.has_value());

    // Chapter 11 allows creation to fail when the requested color space is unavailable for the surface.
    const auto checkSurfaceColorSpace = [&device](const SwapchainDesc& desc, std::string_view colorSpaceName) {
        const Result<Swapchain> created = device.createSwapchain(desc);
        if (!created.has_value())
        {
            CAPTURE(colorSpaceName);
            INFO(created.error().message);
            const bool mayBeRefused = test::colorSpaceMayBeRefused(device, desc.nativeSurface, desc.format, desc.colorSpace);
            CHECK(mayBeRefused);
            CHECK(created.error().category == ErrorCategory::Unsupported);
            CHECK(created.error().message.contains(colorSpaceName));
        }
    };
    checkSurfaceColorSpace(
        { .nativeSurface = test::surface(1), .format = Format::RGBA16Float, .colorSpace = ColorSpace::ExtendedLinear, .imageCount = 2, .maxLatency = 1 },
        "ExtendedLinear"
    );
    checkSurfaceColorSpace(
        { .nativeSurface = test::surface(2), .format = Format::RGB10A2Unorm, .colorSpace = ColorSpace::HDR10, .imageCount = 2, .maxLatency = 1 }, "HDR10"
    );
    destroyDevice(device);
}

TEST_CASE("every image count and available present mode is accepted", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    struct Mode
    {
        PresentMode mode;
        std::string_view name;
    };
    constexpr std::array modes{ Mode{ PresentMode::Fifo, "Fifo" }, Mode{ PresentMode::Mailbox, "Mailbox" }, Mode{ PresentMode::Immediate, "Immediate" } };
    uint32_t surface = 0;
    for (const uint32_t imageCount : { 2u, 3u })
    {
        for (const auto& [mode, name] : modes)
        {
            CAPTURE(imageCount, name);
            void* window = test::surface(surface++);
            const Result<Swapchain> created = device.createSwapchain(
                { .nativeSurface = window,
                  .format = device.capabilities().sdrSwapchainFormat,
                  .imageCount = imageCount,
                  .mode = mode,
                  .maxLatency = imageCount == 2 ? 1u : imageCount }
            );
            if (!created)
            {
                INFO(created.error().message);
                CHECK(created.error().category == ErrorCategory::Unsupported);
                if (created.error().message.contains("exceeds the surface's maxImageCount"))
                {
                    const bool mayBeRefused = test::imageCountMayBeRefused(device, window, imageCount);
                    CHECK(mayBeRefused);
                }
                else
                {
                    const bool mayBeRefused = test::presentModeMayBeRefused(device, window, mode);
                    CHECK(mayBeRefused);
                    CHECK(created.error().message.contains(name));
                }
            }
        }
    }
    destroyDevice(device);
}

TEST_CASE("acquire returns a texture a frame can draw to and present", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Swapchain swapchain = makeSwapchain(device);
    presentFrame(device, swapchain);
    destroyDevice(device);
}

TEST_CASE("a swapchain presents frame after frame", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Swapchain swapchain = makeSwapchain(device);
    for (int frame = 0; frame < 8; ++frame)
    {
        presentFrame(device, swapchain);
    }
    destroyDevice(device);
}

TEST_CASE("a refusal names its color space as a whole identifier", "[contract]")
{
    CHECK(namesIdentifier("ColorSpace::HDR10 (DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) is not supported for presentation", "HDR10"));
    CHECK(namesIdentifier("the surface format and color space RGB10A2Unorm/HDR10", "HDR10"));
    CHECK(namesIdentifier("RGBA16Float/ExtendedLinear", "ExtendedLinear"));
    CHECK(namesIdentifier("HDR10", "HDR10"));
    CHECK(namesIdentifier("VK_COLOR_SPACE_HDR10_HLG_EXT, not HDR10", "HDR10"));

    CHECK_FALSE(namesIdentifier("surface offers only VK_COLOR_SPACE_HDR10_HLG_EXT", "HDR10"));
    CHECK_FALSE(namesIdentifier("prefix_HDR10", "HDR10"));
    CHECK_FALSE(namesIdentifier("HDR100", "HDR10"));
    CHECK_FALSE(namesIdentifier("HDR10Plus", "HDR10"));
    CHECK_FALSE(namesIdentifier("ExtendedLinearSRGB", "ExtendedLinear"));
    CHECK_FALSE(namesIdentifier("", "HDR10"));
    CHECK_FALSE(namesIdentifier("HDR10", ""));
}

// The color space creation case never acquires or presents an HDR image. This case exercises presentation for each pair
// and checks that a backend allowed to refuse a pair names its color space.
TEST_CASE("each HDR color space presents frame after frame", "[contract]")
{
    struct HdrPair
    {
        Format format;
        ColorSpace colorSpace;
        uint32_t surfaceIndex;
        std::string_view formatName;
        std::string_view colorSpaceName;
    };
    constexpr std::array kHdrPairs{
        HdrPair{ Format::RGBA16Float, ColorSpace::ExtendedLinear, 1, "RGBA16Float", "ExtendedLinear" },
        HdrPair{ Format::RGB10A2Unorm, ColorSpace::HDR10, 2, "RGB10A2Unorm", "HDR10" },
    };

    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    int presentedPairs = 0;
    for (const HdrPair& pair : kHdrPairs)
    {
        INFO(pair.formatName << " / " << pair.colorSpaceName);
        void* window = test::surface(pair.surfaceIndex);
        const Result<Swapchain> created = device.createSwapchain(
            { .nativeSurface = window, .format = pair.format, .colorSpace = pair.colorSpace, .imageCount = 2, .maxLatency = 1, .label = "test.swapchain" }
        );
        if (!created.has_value())
        {
            const Error& error = created.error();
            if (!test::colorSpaceMayBeRefused(device, window, pair.format, pair.colorSpace))
            {
                destroyDevice(device);
                FAIL(error.message);
            }

            CHECK(error.category == ErrorCategory::Unsupported);
            CHECK(namesIdentifier(error.message, pair.colorSpaceName));
            WARN(pair.formatName << " / " << pair.colorSpaceName << " was refused: " << error.message);
            continue;
        }

        for (int frame = 0; frame < 8; ++frame)
        {
            presentFrame(device, *created);
        }
        ++presentedPairs;
    }
    destroyDevice(device);
    if (presentedPairs == 0)
    {
        SKIP("Neither HDR pair is presentable on this output");
    }
}

TEST_CASE("an acquired image is a new texture in each frame", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    Swapchain swapchain = makeSwapchain(device);
    device.beginFrame();
    const Texture first = swapchain.acquire();
    device.queue(QueueType::Graphics).present(swapchain);
    device.endFrame();
    device.beginFrame();
    const Texture second = swapchain.acquire();
    CHECK(first != second);
    device.queue(QueueType::Graphics).present(swapchain);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("an image acquired and presented without work is accepted", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    Swapchain swapchain = makeSwapchain(device);
    device.beginFrame();
    CHECK(swapchain.acquire().bits != 0);
    device.queue(QueueType::Graphics).present(swapchain);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("resize outside a frame lets the next acquire and present proceed", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    Swapchain swapchain = makeSwapchain(device);
    const Extent2D extent = presentFrame(device, swapchain);
    swapchain.resize(extent);
    presentFrame(device, swapchain);
    destroyDevice(device);
}

TEST_CASE("a swapchain resized to an extent other than its window's presents or has no images until resized back", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    Swapchain swapchain = makeSwapchain(device);
    const Extent2D window = presentFrame(device, swapchain);
    const Extent2D resized{ std::max(1u, window.width * 3 / 4), std::max(1u, window.height * 3 / 4) };
    REQUIRE((resized.width != window.width || resized.height != window.height));
    const bool mayBeRefused = test::resizeExtentMayBeRefused(device, swapchain, resized);
    swapchain.resize(resized);
    if (mayBeRefused)
    {
        device.beginFrame();
        REQUIRE(swapchain.acquire() == Texture{});
        device.endFrame();
    }
    else
    {
        for (int frame = 0; frame < 3; ++frame)
        {
            const Extent2D image = presentFrame(device, swapchain);
            CHECK(image.width == resized.width);
            CHECK(image.height == resized.height);
        }
    }
    swapchain.resize(window);
    for (int frame = 0; frame < 2; ++frame)
    {
        const Extent2D recovered = presentFrame(device, swapchain);
        CHECK(recovered.width == window.width);
        CHECK(recovered.height == window.height);
    }
    device.destroy(swapchain);
    destroyDevice(device);
}

TEST_CASE("a resize past the texture limit acquires null immediately and recovers", "[contract]")
{
    void* surface = test::surface(0);
    DeviceDesc desc{ .pipelineCacheData = false };
#ifndef NDEBUG
    desc.validation = true;
#endif
    const Result<Device> createdDevice = createDevice(desc);
    REQUIRE(createdDevice.has_value());
    Device device = *createdDevice;
    const Result<Swapchain> createdSwapchain =
        device.createSwapchain(SwapchainDesc{ .nativeSurface = surface, .format = device.capabilities().sdrSwapchainFormat, .label = "test.swapchain" });
    if (!createdSwapchain.has_value())
    {
        destroyDevice(device);
        FAIL(createdSwapchain.error().message);
    }
    Swapchain swapchain = *createdSwapchain;
    const uint32_t limit = device.capabilities().limits.maxTextureDimension2D;

    Extent2D startExtent;
    bool baselineAcquired = false;
    for (int frame = 0; frame < 3 && !baselineAcquired; ++frame)
    {
        device.beginFrame();
        const Texture image = swapchain.acquire();
        if (image.bits != 0)
        {
            startExtent = test::swapchainImageExtent(device, image);
            clearAndPresentImage(device, swapchain, image);
            baselineAcquired = true;
        }
        device.endFrame();
    }

    if (baselineAcquired)
    {
        const uint32_t recoveryWidth = startExtent.width > 16 ? startExtent.width - 16 : startExtent.width + 16;
        const uint32_t recoveryHeight = startExtent.height > 16 ? startExtent.height - 16 : startExtent.height + 16;
        struct ResizeExtents
        {
            Extent2D oversized;
            Extent2D recovery;
        };
        const std::array resizeExtents{
            ResizeExtents{ { limit + 1, startExtent.height }, { recoveryWidth, startExtent.height } },
            ResizeExtents{ { startExtent.width, limit + 1 }, { startExtent.width, recoveryHeight } },
        };
        for (const auto& [oversizedExtent, recoveryExtent] : resizeExtents)
        {
            INFO("Oversized extent " << oversizedExtent.width << " x " << oversizedExtent.height);
            const auto nativeBefore = test::nativeSwapchainExtent(swapchain);
            const uint64_t hostCallsBeforeResize = device.counters().nativeHostCalls;
            swapchain.resize(oversizedExtent);
            CHECK(device.counters().nativeHostCalls == hostCallsBeforeResize);
            const auto nativeAfter = test::nativeSwapchainExtent(swapchain);
            CHECK(nativeAfter.has_value() == nativeBefore.has_value());
            if (nativeBefore && nativeAfter)
            {
                CHECK(nativeAfter->width == nativeBefore->width);
                CHECK(nativeAfter->height == nativeBefore->height);
            }

            device.beginFrame();
            const uint64_t hostCallsBeforeAcquire = device.counters().nativeHostCalls;
            const auto start = std::chrono::steady_clock::now();
            const Texture oversized = swapchain.acquire();
            const auto elapsed = std::chrono::steady_clock::now() - start;
            CHECK(oversized.bits == 0);
            CHECK(elapsed < std::chrono::milliseconds(250));
            CHECK(device.counters().nativeHostCalls == hostCallsBeforeAcquire);
            if (oversized.bits != 0)
            {
                clearAndPresentImage(device, swapchain, oversized);
            }
            device.endFrame();

            swapchain.resize(recoveryExtent);
            const auto nativeRecovered = test::nativeSwapchainExtent(swapchain);
            CHECK(nativeRecovered.has_value() == nativeBefore.has_value());
            if (nativeRecovered)
            {
                CHECK(nativeRecovered->width == recoveryExtent.width);
                CHECK(nativeRecovered->height == recoveryExtent.height);
            }
            int recoveryPresents = 0;
            for (int frame = 0; frame < 10 && recoveryPresents < 3; ++frame)
            {
                INFO("Recovery frame " << frame + 1);
                device.beginFrame();
                const Texture image = swapchain.acquire();
                if (image.bits != 0)
                {
                    const Extent2D extent = test::swapchainImageExtent(device, image);
                    CHECK(extent.width == recoveryExtent.width);
                    CHECK(extent.height == recoveryExtent.height);
                    clearAndPresentImage(device, swapchain, image);
                    if (extent.width == recoveryExtent.width && extent.height == recoveryExtent.height)
                    {
                        ++recoveryPresents;
                    }
                }
                device.endFrame();
            }
            INFO("Expected three presents at " << recoveryExtent.width << " x " << recoveryExtent.height << " within ten recovery frames");
            CHECK(recoveryPresents == 3);
        }

        const Extent2D maxExtent{ limit, 64 };
        clearWarnings();
        setMessageCallback(collectWarning, nullptr);
        swapchain.resize(maxExtent);
        setMessageCallback(nullptr, nullptr);
        bool presentedAtLimit = false;
        bool allAcquiresNull = true;
        for (int frame = 0; frame < 10 && !presentedAtLimit; ++frame)
        {
            device.beginFrame();
            const Texture image = swapchain.acquire();
            if (image.bits != 0)
            {
                allAcquiresNull = false;
                const Extent2D extent = test::swapchainImageExtent(device, image);
                CHECK(extent.width == maxExtent.width);
                CHECK(extent.height == maxExtent.height);
                clearAndPresentImage(device, swapchain, image);
                presentedAtLimit = extent.width == maxExtent.width && extent.height == maxExtent.height;
            }
            device.endFrame();
        }
        {
            const std::string refusalPrefix = std::format("Swapchain::resize of \"test.swapchain\" to {} x {}: ", maxExtent.width, maxExtent.height);
            const std::lock_guard lock(g_warningsMutex);
            const bool refusedAtLimit =
                std::ranges::any_of(g_warnings, [&refusalPrefix](std::string_view warning) { return warning.starts_with(refusalPrefix); });
            INFO("Resize at the texture limit presented at the requested extent = " << presentedAtLimit << ", reported a refusal = " << refusedAtLimit);
            INFO("All acquires were null = " << allAcquiresNull);
            CHECK((presentedAtLimit || (refusedAtLimit && allAcquiresNull)));
            CHECK((!refusedAtLimit || allAcquiresNull));
        }

        swapchain.resize(startExtent);
        bool restored = false;
        for (int frame = 0; frame < 10 && !restored; ++frame)
        {
            INFO("Recovery frame " << frame + 1);
            device.beginFrame();
            const Texture image = swapchain.acquire();
            if (image.bits != 0)
            {
                const Extent2D extent = test::swapchainImageExtent(device, image);
                CHECK(extent.width == startExtent.width);
                CHECK(extent.height == startExtent.height);
                clearAndPresentImage(device, swapchain, image);
                restored = extent.width == startExtent.width && extent.height == startExtent.height;
            }
            device.endFrame();
        }
        INFO("Expected a present at " << startExtent.width << " x " << startExtent.height << " within ten recovery frames");
        CHECK(restored);
    }

    clearWarnings();
    setMessageCallback(collectWarning, nullptr);
    device.destroy(swapchain);
    destroyDevice(device);
    setMessageCallback(nullptr, nullptr);
    const std::lock_guard lock(g_warningsMutex);
    CHECK(g_warnings.empty());
    if (!baselineAcquired)
    {
        FAIL("No swapchain image was acquired in three baseline frames");
    }
}

TEST_CASE("a destroyed swapchain's surface takes a new swapchain", "[contract]")
{
    void* const surface = test::surface(0);
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Swapchain first = makeSwapchain(device);
    device.destroy(first);
    CHECK(device.createSwapchain(SwapchainDesc{ .nativeSurface = surface, .format = device.capabilities().sdrSwapchainFormat }).has_value());
    destroyDevice(device);
}

TEST_CASE("two swapchains of one device present on their own surfaces", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    Swapchain a = makeSwapchain(device, 0);
    Swapchain b = makeSwapchain(device, 1);
    device.beginFrame();
    const Texture imageA = a.acquire();
    const Texture imageB = b.acquire();
    CHECK(imageA != imageB);
    Queue queue = device.queue(QueueType::Graphics);
    queue.present(a);
    queue.present(b);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a swapchain destroyed after many frames releases its slot", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Swapchain swapchain = makeSwapchain(device);
    for (int frame = 0; frame < 6; ++frame)
    {
        presentFrame(device, swapchain);
    }
    device.destroy(swapchain);
    for (int frame = 0; frame < 4; ++frame)
    {
        device.beginFrame();
        device.endFrame();
    }
    destroyDevice(device);
}

TEST_CASE("a swapchain still live, with an image acquired, is drained by destroyDevice", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    Swapchain swapchain = makeSwapchain(device);
    device.beginFrame();
    CHECK(swapchain.acquire().bits != 0);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("destroyDevice warns of a live swapchain once, not again for its acquired image", "[contract]")
{
#ifdef NDEBUG
    SKIP("validation exists only in a Debug build");
#else
    clearWarnings();
    setMessageCallback(collectWarning, nullptr);
    const struct ResetCallback
    {
        ~ResetCallback()
        {
            setMessageCallback(nullptr, nullptr);
        }
    } resetCallback;
    Device device = test::requireCreated(createDevice(DeviceDesc{ .validation = true, .pipelineCacheData = false }), "device");
    Swapchain swapchain = makeSwapchain(device);
    device.beginFrame();
    CHECK(swapchain.acquire().bits != 0);
    device.endFrame();
    destroyDevice(device);
    setMessageCallback(nullptr, nullptr);
    const std::lock_guard lock(g_warningsMutex);
    CHECK(g_warnings.size() == 1);
#endif
}
