//----------------------------------------------------------------------------------------------------------------------
/// @file SwapchainTests.cpp
/// @brief Tests swapchains and presentation against chapter 11.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    std::vector<std::string> g_warnings;

    [[maybe_unused]] void collectWarning(MessageSeverity severity, std::string_view message, void*)
    {
        if (severity == MessageSeverity::Warning)
        {
            g_warnings.emplace_back(message);
        }
    }

    Swapchain makeSwapchain(Device device, uint32_t index = 0)
    {
        Result<Swapchain> created = device.createSwapchain(SwapchainDesc{ .nativeSurface = test::surface(index), .label = "test.swapchain" });
        REQUIRE(created.has_value());
        return *created;
    }

    void moveImage(CommandList list, Texture image, Layout oldLayout, Layout newLayout)
    {
        const std::array<TextureBarrier, 1> barriers{ TextureBarrier{ .texture = image,
                                                                      .range = { .mipCount = kAllMips },
                                                                      .srcStage = Stage::All,
                                                                      .dstStage = Stage::All,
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
    void presentFrame(Device device, Swapchain swapchain)
    {
        device.beginFrame();
        const Texture image = swapchain.acquire();
        REQUIRE(image.bits != 0);
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        moveImage(list, image, Layout::Undefined, Layout::ColorAttachment);
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = image } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, 1, 1 } });
        list.endRenderPass();
        moveImage(list, image, Layout::ColorAttachment, Layout::Present);
        list.end();
        Queue queue = device.queue(QueueType::Graphics);
        const std::array<CommandList, 1> lists{ list };
        queue.submit(lists);
        queue.present(swapchain);
        device.endFrame();
    }
} // namespace

TEST_CASE("a swapchain is created from a description with every default", "[contract]")
{
    Device device = *createDevice({ .pipelineCacheData = false });
    CHECK(device.createSwapchain(SwapchainDesc{ .nativeSurface = test::surface(0) }).has_value());
    destroyDevice(device);
}

TEST_CASE("a swapchain for an unsupported window system returns Unsupported and creates nothing", "[contract]")
{
    Device device = *createDevice({ .pipelineCacheData = false });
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
    Device device = *createDevice({ .pipelineCacheData = false });
    CHECK(device.createSwapchain(SwapchainDesc{ .nativeSurface = test::surface(0), .format = Format::BGRA8Unorm, .colorSpace = ColorSpace::SRGB }).has_value());
    CHECK(device.createSwapchain(SwapchainDesc{ .nativeSurface = test::surface(1), .format = Format::RGBA16Float, .colorSpace = ColorSpace::ExtendedLinear })
              .has_value());
    CHECK(
        device.createSwapchain(SwapchainDesc{ .nativeSurface = test::surface(2), .format = Format::RGB10A2Unorm, .colorSpace = ColorSpace::HDR10 }).has_value()
    );
    destroyDevice(device);
}

TEST_CASE("every image count and present mode is accepted", "[contract]")
{
    Device device = *createDevice({ .pipelineCacheData = false });
    CHECK(
        device.createSwapchain(SwapchainDesc{ .nativeSurface = test::surface(0), .imageCount = 2, .mode = PresentMode::Mailbox, .maxLatency = 1 }).has_value()
    );
    CHECK(
        device.createSwapchain(SwapchainDesc{ .nativeSurface = test::surface(1), .imageCount = 3, .mode = PresentMode::Immediate, .maxLatency = 3 }).has_value()
    );
    destroyDevice(device);
}

TEST_CASE("acquire returns a texture a frame can draw to and present", "[contract]")
{
    Device device = *createDevice({ .pipelineCacheData = false });
    const Swapchain swapchain = makeSwapchain(device);
    presentFrame(device, swapchain);
    destroyDevice(device);
}

TEST_CASE("a swapchain presents frame after frame", "[contract]")
{
    Device device = *createDevice({ .pipelineCacheData = false });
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

    Device device = *createDevice({ .pipelineCacheData = false });
    int presentedPairs = 0;
    for (const HdrPair& pair : kHdrPairs)
    {
        INFO(pair.formatName << " / " << pair.colorSpaceName);
        const Result<Swapchain> created = device.createSwapchain(
            SwapchainDesc{ .nativeSurface = test::surface(pair.surfaceIndex), .format = pair.format, .colorSpace = pair.colorSpace, .label = "test.swapchain" }
        );
        if (!created.has_value())
        {
            const Error& error = created.error();
            if (!test::colorSpaceMayBeRefused())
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
    Device device = *createDevice({ .pipelineCacheData = false });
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
    Device device = *createDevice({ .pipelineCacheData = false });
    Swapchain swapchain = makeSwapchain(device);
    device.beginFrame();
    CHECK(swapchain.acquire().bits != 0);
    device.queue(QueueType::Graphics).present(swapchain);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("resize outside a frame lets the next acquire and present proceed", "[contract]")
{
    Device device = *createDevice({ .pipelineCacheData = false });
    Swapchain swapchain = makeSwapchain(device);
    presentFrame(device, swapchain);
    swapchain.resize({ 640, 480 });
    presentFrame(device, swapchain);
    swapchain.resize({ 1, 1 });
    presentFrame(device, swapchain);
    destroyDevice(device);
}

TEST_CASE("a destroyed swapchain's surface takes a new swapchain", "[contract]")
{
    Device device = *createDevice({ .pipelineCacheData = false });
    const Swapchain first = makeSwapchain(device);
    device.destroy(first);
    CHECK(device.createSwapchain(SwapchainDesc{ .nativeSurface = test::surface(0) }).has_value());
    destroyDevice(device);
}

TEST_CASE("two swapchains of one device present on their own surfaces", "[contract]")
{
    Device device = *createDevice({ .pipelineCacheData = false });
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
    Device device = *createDevice({ .pipelineCacheData = false });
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
    Device device = *createDevice({ .pipelineCacheData = false });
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
    g_warnings.clear();
    setMessageCallback(collectWarning, nullptr);
    Device device = *createDevice(DeviceDesc{ .validation = true, .pipelineCacheData = false });
    Swapchain swapchain = makeSwapchain(device);
    device.beginFrame();
    CHECK(swapchain.acquire().bits != 0);
    device.endFrame();
    destroyDevice(device);
    setMessageCallback(nullptr, nullptr);
    CHECK(g_warnings.size() == 1);
#endif
}
