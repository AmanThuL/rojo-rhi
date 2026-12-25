//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12SwapchainTests.cpp
/// @brief Tests D3D12 swapchains against the DXGI flip-model swapchains, back buffers and presents they make.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "D3D12Common.h"
#include "D3D12Device.h"
#include "D3D12Presentation.h"
#include "D3D12Resources.h"
#include "Support/Backend.h"
#include "Support/D3D12/D3D12SwapchainProxy.h"
#include "Support/PassKit.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    // `layer` and `gbv` always select the debug layer, `mode` in Debug builds only.
#if defined(ROJORHI_D3D12_DEBUG_LAYER) || defined(ROJORHI_D3D12_DEBUG_GBV) || (defined(ROJORHI_D3D12_DEBUG_MODE) && !defined(NDEBUG))
    constexpr bool kDebugLayer = true;
#else
    constexpr bool kDebugLayer = false;
#endif

    // The message callback may fill `g_messages` from any thread.
    std::mutex g_messagesMutex;

    struct Message
    {
        MessageSeverity severity;
        std::string text;
    };

    std::vector<Message> g_messages;

    void collectMessage(MessageSeverity severity, std::string_view message, void*)
    {
        if (severity == MessageSeverity::Info)
        {
            return;
        }
        const std::lock_guard lock(g_messagesMutex);
        g_messages.push_back({ severity, std::string(message) });
    }

    void collectDebugLayerMessage(MessageSeverity severity, std::string_view message, void* user)
    {
        constexpr std::string_view kPrefix = "D3D12 ";
        if (!message.starts_with(kPrefix))
        {
            return;
        }
        // The relay puts a numeric message ID between the category and the colon.
        const size_t categoryEnd = message.find(' ', kPrefix.size());
        if (categoryEnd == std::string_view::npos)
        {
            return;
        }
        int id = 0;
        const char* end = message.data() + message.size();
        const auto [next, error] = std::from_chars(message.data() + categoryEnd + 1, end, id);
        if (error == std::errc() && std::string_view(next, end).starts_with(": "))
        {
            collectMessage(severity, message, user);
        }
    }

    // Removes the callback when it goes, however the case ends.
    class MessageCollection
    {
      public:
        explicit MessageCollection(MessageCallback callback = collectMessage);
        ~MessageCollection();

        MessageCollection(const MessageCollection&) = delete;

        MessageCollection& operator=(const MessageCollection&) = delete;

        void clear();
        size_t count() const;
        std::vector<Message> entries() const;
    };

    MessageCollection::MessageCollection(MessageCallback callback)
    {
        clear();
        setMessageCallback(callback, nullptr);
    }

    MessageCollection::~MessageCollection()
    {
        setMessageCallback(nullptr, nullptr);
    }

    void MessageCollection::clear()
    {
        const std::lock_guard lock(g_messagesMutex);
        g_messages.clear();
    }

    size_t MessageCollection::count() const
    {
        const std::lock_guard lock(g_messagesMutex);
        for (const Message& message : g_messages)
        {
            UNSCOPED_INFO("message: " << message.text);
        }
        return g_messages.size();
    }

    std::vector<Message> MessageCollection::entries() const
    {
        const std::lock_guard lock(g_messagesMutex);
        return g_messages;
    }

    Device makeDevice(const DeviceDesc& desc = {})
    {
        Result<Device> created = createDevice(desc);
        REQUIRE(created.has_value());
        return *created;
    }

    Swapchain makeSwapchain(Device device, const SwapchainDesc& desc)
    {
        Result<Swapchain> created = device.createSwapchain(desc);
        REQUIRE(created.has_value());
        return *created;
    }

    d3d12::SwapchainNative& nativeOf(Swapchain swapchain)
    {
        return SwapchainImpl::of(swapchain).native;
    }

    std::wstring objectName(ID3D12Object* object)
    {
        wchar_t name[128] = {};
        UINT size = static_cast<UINT>(sizeof(name));
        if (FAILED(object->GetPrivateData(WKPDID_D3DDebugObjectNameW, &size, name)))
        {
            return {};
        }
        // The size counts bytes; a terminating null, when stored, is dropped.
        std::wstring read(name, size / sizeof(wchar_t));
        while (!read.empty() && read.back() == L'\0')
        {
            read.pop_back();
        }
        return read;
    }

    // Each image payload must hold the back buffer DXGI returns for its index, named `<label>.image<i>`. The buffers
    // fetched here are released before the call returns.
    void checkBackBuffers(Swapchain swapchain, std::wstring_view label)
    {
        d3d12::SwapchainNative& native = nativeOf(swapchain);
        for (size_t i = 0; i < native.images.size(); ++i)
        {
            d3d12::Com<ID3D12Resource> buffer;
            REQUIRE(SUCCEEDED(native.swapchain->GetBuffer(static_cast<UINT>(i), IID_PPV_ARGS(buffer.put()))));
            CHECK(native.images[i]->resource == buffer.get());
            CHECK(objectName(buffer.get()) == std::wstring(label) + L".image" + std::to_wstring(i));
        }
    }

    void presentFrame(Device device, Swapchain swapchain)
    {
        device.beginFrame();
        REQUIRE(swapchain.acquire().bits != 0);
        device.queue(QueueType::Graphics).present(swapchain);
        device.endFrame();
    }

    void checkPresentAtExtent(Device device, Swapchain swapchain, Extent2D expected)
    {
        INFO("Expected a present at " << expected.width << " x " << expected.height << " within ten recovery frames");
        for (int frame = 0; frame < 10; ++frame)
        {
            device.beginFrame();
            const Texture image = swapchain.acquire();
            if (image.bits != 0)
            {
                const Extent2D extent = test::swapchainImageExtent(device, image);
                device.queue(QueueType::Graphics).present(swapchain);
                device.endFrame();
                CHECK(extent.width == expected.width);
                CHECK(extent.height == expected.height);
                return;
            }
            device.endFrame();
        }
        FAIL_CHECK("No swapchain image was acquired");
    }
} // namespace

TEST_CASE("a swapchain's back buffers carry the format, count and flags of its descriptor", "[d3d12]")
{
    const auto [format, expected] =
        GENERATE(std::pair{ Format::BGRA8Unorm, DXGI_FORMAT_B8G8R8A8_UNORM }, std::pair{ Format::RGBA8Unorm, DXGI_FORMAT_R8G8B8A8_UNORM });
    CAPTURE(expected);
    const MessageCollection messages;
    Device device = makeDevice();
    for (const uint32_t count : { 2u, 3u })
    {
        Swapchain swapchain = makeSwapchain(
            device,
            SwapchainDesc{
                .nativeSurface = test::surface(count - 2), .format = format, .imageCount = count, .maxLatency = count - 1, .label = "test.swapchain" }
        );
        d3d12::SwapchainNative& native = nativeOf(swapchain);
        DXGI_SWAP_CHAIN_DESC1 desc = {};
        REQUIRE(SUCCEEDED(native.swapchain->GetDesc1(&desc)));
        CHECK(desc.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD);
        CHECK(desc.BufferCount == count);
        CHECK(desc.Format == expected);
        CHECK((desc.Flags & static_cast<UINT>(DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)) != 0);
        CHECK((desc.Flags & static_cast<UINT>(DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING)) == 0);
        const Extent2D extent = SwapchainImpl::of(swapchain).core.extent;
        CHECK(extent.width > 0);
        CHECK(extent.height > 0);
        CHECK(desc.Width == extent.width);
        CHECK(desc.Height == extent.height);
        UINT latency = 0;
        REQUIRE(SUCCEEDED(native.swapchain->GetMaximumFrameLatency(&latency)));
        CHECK(latency == count - 1);
        CHECK(native.waitable != nullptr);
        REQUIRE(native.images.size() == count);
        checkBackBuffers(swapchain, L"test.swapchain");
        for (const std::unique_ptr<d3d12::TexturePayload>& image : native.images)
        {
            CHECK(image->resource->GetDesc().Format == expected);
            CHECK(image->resourceFormat == expected);
        }
        presentFrame(device, swapchain);
        device.destroy(swapchain);
    }
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("each color space sets its DXGI color space", "[d3d12]")
{
    CHECK(d3d12::colorSpaceOf(ColorSpace::SRGB) == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    CHECK(d3d12::colorSpaceOf(ColorSpace::ExtendedLinear) == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
    CHECK(d3d12::colorSpaceOf(ColorSpace::HDR10) == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
    const MessageCollection messages;
    Device device = makeDevice();
    constexpr std::array<std::pair<ColorSpace, Format>, 4> kSpaces = { { { ColorSpace::SRGB, Format::BGRA8Unorm },
                                                                         { ColorSpace::ExtendedLinear, Format::RGBA16Float },
                                                                         { ColorSpace::HDR10, Format::RGB10A2Unorm },
                                                                         { ColorSpace::SRGB, Format::RGBA8Unorm } } };
    for (uint32_t i = 0; i < kSpaces.size(); ++i)
    {
        const auto [space, format] = kSpaces[i];
        Result<Swapchain> created =
            device.createSwapchain(SwapchainDesc{ .nativeSurface = test::surface(i), .format = format, .colorSpace = space, .label = "test.swapchain" });
        if (created.has_value())
        {
            // DXGI reads no color space back, so the case checks that the output presents the one the swapchain was set to.
            d3d12::SwapchainNative& native = nativeOf(*created);
            UINT support = 0;
            REQUIRE(SUCCEEDED(native.swapchain->CheckColorSpaceSupport(d3d12::colorSpaceOf(space), &support)));
            CHECK((support & static_cast<UINT>(DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)) != 0);
            DXGI_SWAP_CHAIN_DESC1 desc = {};
            REQUIRE(SUCCEEDED(native.swapchain->GetDesc1(&desc)));
            CHECK(desc.Format == d3d12::dxgiFormat(format));
            device.destroy(*created);
        }
        else
        {
            WARN("the output refuses color space " << static_cast<int>(space) << ": " << created.error().message);
            CHECK(created.error().category == ErrorCategory::Unsupported);
            CHECK(created.error().message.find("ColorSpace::") != std::string::npos);
        }
    }
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("presentFlags maps each mode and refuses Immediate without tearing", "[d3d12]")
{
    const auto waitable = static_cast<UINT>(DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    const auto tearing = static_cast<UINT>(DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
    for (const bool supported : { false, true })
    {
        const Result<d3d12::PresentFlags> fifo = d3d12::presentFlags(PresentMode::Fifo, supported);
        REQUIRE(fifo.has_value());
        CHECK(fifo->interval == 1);
        CHECK(fifo->flags == 0);
        CHECK(fifo->swapchainFlags == waitable);
        const Result<d3d12::PresentFlags> mailbox = d3d12::presentFlags(PresentMode::Mailbox, supported);
        REQUIRE(mailbox.has_value());
        CHECK(mailbox->interval == 0);
        CHECK(mailbox->flags == 0);
        CHECK(mailbox->swapchainFlags == waitable);
    }
    const Result<d3d12::PresentFlags> immediate = d3d12::presentFlags(PresentMode::Immediate, true);
    REQUIRE(immediate.has_value());
    CHECK(immediate->interval == 0);
    CHECK(immediate->flags == static_cast<UINT>(DXGI_PRESENT_ALLOW_TEARING));
    CHECK(immediate->swapchainFlags == (waitable | tearing));
    const Result<d3d12::PresentFlags> refused = d3d12::presentFlags(PresentMode::Immediate, false);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().category == ErrorCategory::Unsupported);
    CHECK(refused.error().message.find("DXGI_FEATURE_PRESENT_ALLOW_TEARING") != std::string::npos);
}

TEST_CASE("acquire returns the current back buffer and present counts one submit call", "[d3d12]")
{
    const MessageCollection messages;
    Device device = makeDevice();
    Swapchain swapchain = makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(0), .label = "test.swapchain" });
    d3d12::SwapchainNative& native = nativeOf(swapchain);
    Queue graphics = device.queue(QueueType::Graphics);
    for (int frame = 0; frame < 5; ++frame)
    {
        device.beginFrame();
        const UINT current = native.swapchain->GetCurrentBackBufferIndex();
        const Counters before = device.counters();
        const Texture image = swapchain.acquire();
        const Counters acquired = device.counters();
        REQUIRE(image.bits != 0);
        // One wait on the frame-latency object; the index read is not counted.
        CHECK(acquired.nativeHostCalls - before.nativeHostCalls == 1);
        CHECK(acquired.nativeSubmitCalls == before.nativeSubmitCalls);
        const auto* payload = static_cast<const d3d12::TexturePayload*>(DeviceImpl::of(device).core.pool<Texture>().native(image));
        REQUIRE(payload != nullptr);
        CHECK(payload == native.images[current].get());
        {
            d3d12::Com<ID3D12Resource> buffer;
            REQUIRE(SUCCEEDED(native.swapchain->GetBuffer(current, IID_PPV_ARGS(buffer.put()))));
            CHECK(payload->resource == buffer.get());
        }
        CHECK(payload->targetCount == 1);
        graphics.present(swapchain);
        const Counters presented = device.counters();
        CHECK(presented.nativeSubmitCalls - acquired.nativeSubmitCalls == 1);
        CHECK(presented.nativeHostCalls == acquired.nativeHostCalls);
        CHECK(d3d12::presentSucceeded(native.presented));
        device.endFrame();
    }
    device.destroy(swapchain);
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("a compute barrier on an acquired image presents with no reported warning or error", "[d3d12]")
{
    if (!kDebugLayer)
    {
        SKIP("the build selects no debug layer");
    }
    constexpr uint32_t kFramesPerOrder = 3;
    constexpr uint64_t kFillSize = 256;
    Device device = makeDevice(DeviceDesc{ .framesInFlight = 2 });
    const MessageCollection messages(collectDebugLayerMessage);
    std::unique_ptr<Device, void (*)(Device*)> ownedDevice(&device, [](Device* held) { destroyDevice(*held); });
    const Result<Fence> computeDone = device.createFence(0, "test.computeDone");
    REQUIRE(computeDone.has_value());
    const Result<Buffer> scratch =
        device.createBuffer(BufferDesc{ .size = kFramesPerOrder * kFillSize, .usage = BufferUsage::ShaderWrite, .label = "test.scratch" });
    REQUIRE(scratch.has_value());
    Queue compute = device.queue(QueueType::Compute);
    Queue graphics = device.queue(QueueType::Graphics);
    uint64_t fenceValue = 0;
    for (const uint32_t order : { 1u, 2u })
    {
        Swapchain swapchain =
            makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(order - 1), .imageCount = 2, .maxLatency = 1, .label = "test.swapchain" });
        const Extent2D extent = SwapchainImpl::of(swapchain).core.extent;
        for (uint32_t frame = 0; frame < kFramesPerOrder; ++frame)
        {
            device.beginFrame();
            const Texture image = swapchain.acquire();
            if (image.bits == 0)
            {
                device.endFrame();
                ownedDevice.reset();
                CHECK(messages.count() == 0);
                FAIL("swapchain acquire timed out in order " << order << ", frame " << frame + 1);
            }
            if (order == 2)
            {
                CommandList fill = device.acquireCommandList(QueueType::Graphics, "test.fill");
                // Each frame fills its own range so the scratch work needs no barrier between frames.
                fill.fillBuffer(*scratch, frame * kFillSize, kFillSize, 0);
                fill.end();
                graphics.submit(std::array{ fill });
            }

            CommandList barrier = device.acquireCommandList(QueueType::Compute, "test.compute");
            const uint64_t barriers = device.counters().nativeBarriers;
            barrier.barrier({}, {}, std::array{ TextureBarrier{ .texture = image, .oldLayout = Layout::Undefined, .newLayout = Layout::General } });
            barrier.end();
            const std::array done{ FenceValue{ *computeDone, ++fenceValue } };
            compute.submit(std::array{ barrier }, {}, done);
            // Submission folds the list's recording counts into the device counters.
            CHECK(device.counters().nativeBarriers - barriers == 1u);

            CommandList render = device.acquireCommandList(QueueType::Graphics, "test.graphics");
            test::transition(render, image, Layout::General, Layout::ColorAttachment);
            const std::array colors{ ColorAttachment{ .texture = image, .load = LoadOp::Clear } };
            render.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, extent.width, extent.height }, .label = "test.clear" });
            render.endRenderPass();
            test::transition(render, image, Layout::ColorAttachment, Layout::Present);
            render.end();
            graphics.submit(std::array{ render }, done);
            graphics.present(swapchain);
            device.endFrame();
        }
    }
    ownedDevice.reset();
    // This checks warnings and errors relayed from the debug layer, including GPU-based validation when enabled.
    // It excludes informational messages and the IDs filtered by the relay.
    CHECK(messages.count() == 0);
}

TEST_CASE("an occluded present succeeds", "[d3d12]")
{
    CHECK(d3d12::presentSucceeded(S_OK));
    CHECK(d3d12::presentSucceeded(DXGI_STATUS_OCCLUDED));
    CHECK_FALSE(d3d12::presentSucceeded(DXGI_STATUS_MODE_CHANGE_IN_PROGRESS));
    CHECK_FALSE(d3d12::presentSucceeded(DXGI_ERROR_INVALID_CALL));
    CHECK_FALSE(d3d12::presentSucceeded(DXGI_ERROR_DEVICE_REMOVED));
    const MessageCollection messages;
    const HWND window = static_cast<HWND>(test::surface(7));
    Device device = makeDevice();
    Swapchain swapchain = makeSwapchain(device, SwapchainDesc{ .nativeSurface = window, .label = "test.swapchain" });
    // A minimised window is not shown, which DXGI may report as DXGI_STATUS_OCCLUDED.
    ShowWindow(window, SW_SHOWMINNOACTIVE);
    std::vector<HRESULT> results;
    for (int frame = 0; frame < 3; ++frame)
    {
        device.beginFrame();
        // A frame whose acquire finds no image within its deadline presents nothing.
        if (swapchain.acquire().bits != 0)
        {
            device.queue(QueueType::Graphics).present(swapchain);
            results.push_back(nativeOf(swapchain).presented);
        }
        device.endFrame();
    }
    device.destroy(swapchain);
    destroyDevice(device);
    // The surface goes back to a hidden window of its first extent for the cases that follow.
    ShowWindow(window, SW_SHOWNOACTIVATE);
    ShowWindow(window, SW_HIDE);
    // The first acquire always finds the frame-latency object signalled.
    REQUIRE_FALSE(results.empty());
    bool occluded = false;
    for (const HRESULT result : results)
    {
        CHECK(d3d12::presentSucceeded(result));
        occluded = occluded || result == DXGI_STATUS_OCCLUDED;
    }
    WARN("presents on a minimised window: " << results.size() << ", DXGI_STATUS_OCCLUDED " << (occluded ? "returned" : "not returned"));
    CHECK(messages.count() == 0);
}

TEST_CASE("resize drops every back-buffer reference before ResizeBuffers", "[d3d12]")
{
    const MessageCollection messages;
    Device device = makeDevice();
    const uint32_t framesInFlight = DeviceImpl::of(device).core.framesInFlight();
    Swapchain swapchain = makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(4), .label = "test.swapchain" });
    d3d12::SwapchainNative& native = nativeOf(swapchain);
    constexpr std::array<Extent2D, 3> kExtents = { { { 320, 200 }, { 64, 48 }, { 200, 320 } } };
    for (const Extent2D extent : kExtents)
    {
        // More than framesInFlight frames each round, so every frame slot holds presents of the images resized away.
        for (uint32_t frame = 0; frame <= framesInFlight; ++frame)
        {
            presentFrame(device, swapchain);
        }
        const Counters before = device.counters();
        swapchain.resize(extent);
        // The wait for the last ended frame reads the frame fence at least once.
        CHECK(device.counters().nativeHostCalls > before.nativeHostCalls);
        DXGI_SWAP_CHAIN_DESC1 desc = {};
        REQUIRE(SUCCEEDED(native.swapchain->GetDesc1(&desc)));
        CHECK(desc.Width == extent.width);
        CHECK(desc.Height == extent.height);
        CHECK(desc.BufferCount == 3);
        CHECK((desc.Flags & static_cast<UINT>(DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)) != 0);
        CHECK(SwapchainImpl::of(swapchain).core.extent.width == extent.width);
        checkBackBuffers(swapchain, L"test.swapchain");
    }
    // The swapchain is destroyed with an image acquired, inside the frame, and freed once a later beginFrame waits for it.
    device.beginFrame();
    REQUIRE(swapchain.acquire().bits != 0);
    const uint64_t retired = device.counters().deferredDestructionsRetired;
    device.destroy(swapchain);
    device.endFrame();
    for (uint32_t frame = 0; frame <= framesInFlight; ++frame)
    {
        device.beginFrame();
        device.endFrame();
    }
    CHECK(device.counters().deferredDestructionsRetired > retired);
    {
        d3d12::Presentation& presentation = DeviceImpl::of(device).presentation;
        const std::lock_guard lock(presentation.mutex);
        CHECK(presentation.swapchains.empty());
        CHECK(presentation.retired.empty());
    }
    // In a Debug build destroyDevice aborts when any reference to the device, a back buffer's among them, outlives it.
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("an oversized swapchain resize makes no DXGI resize call", "[d3d12]")
{
    Device device = makeDevice();
    Swapchain swapchain = makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(4), .label = "test.oversizedResize" });
    const uint32_t overLimit = device.capabilities().limits.maxTextureDimension2D + 1;
    constexpr Extent2D kExtent{ 320, 200 };
    {
        const test::D3D12SwapchainProxy proxy(nativeOf(swapchain));
        swapchain.resize({ overLimit, kExtent.height });
        CHECK(proxy.resizeCalls() == 0);
        swapchain.resize({ kExtent.width, overLimit });
        CHECK(proxy.resizeCalls() == 0);

        swapchain.resize(kExtent);
        CHECK(proxy.resizeCalls() == 1);
        checkPresentAtExtent(device, swapchain, kExtent);
    }
    device.destroy(swapchain);
    destroyDevice(device);
}

TEST_CASE("a DXGI resize or back-buffer fetch failure warns once and the next resize recovers", "[d3d12]")
{
    using Failure = test::D3D12SwapchainProxy::Failure;
    const Failure failure = GENERATE(Failure::ResizeBuffers, Failure::GetBuffer);
    const bool partialFetch = failure == Failure::GetBuffer;
    const std::string_view failedCall = partialFetch ? "GetBuffer for image 1" : "ResizeBuffers";
    CAPTURE(failedCall);

    MessageCollection messages;
    Device device = makeDevice();
    Swapchain swapchain = makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(4), .label = "test.refusedResize" });
    constexpr Extent2D kExtent{ 320, 200 };
    {
        d3d12::SwapchainNative& native = nativeOf(swapchain);
        test::D3D12SwapchainProxy proxy(native);
        presentFrame(device, swapchain);
        proxy.setFailure(failure);
        messages.clear();
        swapchain.resize(kExtent);
        const std::vector<Message> reported = messages.entries();
        CHECK(proxy.resizeCalls() == 1);
        if (partialFetch)
        {
            CHECK(native.images.front()->resource == nullptr);
        }

        device.beginFrame();
        const uint64_t before = device.counters().nativeHostCalls;
        const Texture refused = swapchain.acquire();
        CHECK(refused.bits == 0);
        CHECK(device.counters().nativeHostCalls == before);
        if (refused.bits != 0)
        {
            device.queue(QueueType::Graphics).present(swapchain);
        }
        device.endFrame();

        CHECK(reported.size() == 1);
        if (!reported.empty())
        {
            const Message& warning = reported.front();
            INFO(warning.text);
            CHECK(warning.severity == MessageSeverity::Warning);
            CHECK(warning.text.find(failedCall) != std::string::npos);
            CHECK(warning.text.find("0x887A0001") != std::string::npos);
            CHECK(warning.text.find("320 x 200") != std::string::npos);
            CHECK(warning.text.find("test.refusedResize") != std::string::npos);
        }

        proxy.setFailure(Failure::None);
        swapchain.resize(kExtent);
        CHECK(proxy.resizeCalls() == 2);
        checkPresentAtExtent(device, swapchain, kExtent);
    }
    device.destroy(swapchain);
    destroyDevice(device);
}

TEST_CASE("a swapchain destroyed between frames stays until its last frame is waited for", "[d3d12]")
{
    const MessageCollection messages;
    Result<Device> created = createDevice(DeviceDesc{ .framesInFlight = 2 });
    REQUIRE(created.has_value());
    Device device = *created;
    Swapchain swapchain = makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(6), .label = "test.swapchain" });
    presentFrame(device, swapchain);
    presentFrame(device, swapchain);
    // Frame 2 has ended, and its presents may still run while frame 3 begins.
    device.destroy(swapchain);
    const auto retiredCount = [&] {
        d3d12::Presentation& presentation = DeviceImpl::of(device).presentation;
        const std::lock_guard lock(presentation.mutex);
        return presentation.retired.size();
    };
    // Filed with frame 2. Frame 3 waits for frame 1, not for frame 2.
    device.beginFrame();
    CHECK(retiredCount() == 1);
    device.endFrame();
    // Frame 4 waits for frame 2.
    device.beginFrame();
    CHECK(retiredCount() == 0);
    device.endFrame();
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("a swapchain destroyed while beginFrame opens a frame outlives that call's free", "[d3d12]")
{
    const MessageCollection messages;
    Result<Device> created = createDevice(DeviceDesc{ .framesInFlight = 2 });
    REQUIRE(created.has_value());
    Device device = *created;
    DeviceImpl& impl = DeviceImpl::of(device);
    Swapchain swapchain = makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(6), .label = "test.swapchain" });
    presentFrame(device, swapchain);
    presentFrame(device, swapchain);
    const auto retiredCount = [&] {
        const std::lock_guard lock(impl.presentation.mutex);
        return impl.presentation.retired.size();
    };
    // Frame 3 opens before beginFrame frees, so a destruction racing that call sees frame 3, presents in it, and is filed
    // with it. The free that call runs, after waiting for frame 1, is replayed here and must keep the swapchain.
    device.beginFrame();
    REQUIRE(swapchain.acquire().bits != 0);
    device.queue(QueueType::Graphics).present(swapchain);
    device.destroy(swapchain);
    d3d12::freePassedSwapchains(impl, impl.core.frameNumber() - impl.core.framesInFlight());
    CHECK(retiredCount() == 1);
    device.endFrame();
    // Frame 4 waits for frame 2, and frame 5 for frame 3, which frees it.
    device.beginFrame();
    CHECK(retiredCount() == 1);
    device.endFrame();
    device.beginFrame();
    CHECK(retiredCount() == 0);
    device.endFrame();
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("a destroyed swapchain's window takes a new swapchain before the old one retires", "[d3d12]")
{
    const MessageCollection messages;
    Device device = makeDevice();
    Swapchain first = makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(5), .label = "test.first" });
    presentFrame(device, first);
    presentFrame(device, first);
    // Destroyed outside a frame: its frame is waited for only frames later, so the new swapchain frees it first.
    device.destroy(first);
    const Counters before = device.counters();
    Swapchain second = makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(5), .label = "test.second" });
    CHECK(device.counters().deferredDestructionsRetired - before.deferredDestructionsRetired == 1);
    presentFrame(device, second);
    // Destroyed and replaced inside one open frame, after a present: the wait does not need the frame to end.
    device.beginFrame();
    REQUIRE(second.acquire().bits != 0);
    device.queue(QueueType::Graphics).present(second);
    device.destroy(second);
    Swapchain third = makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(5), .label = "test.third" });
    device.endFrame();
    presentFrame(device, third);
    checkBackBuffers(third, L"test.third");
    device.destroy(third);
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("two swapchains acquire and present in one frame", "[d3d12]")
{
    const MessageCollection messages;
    Device device = makeDevice();
    Swapchain a = makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(2), .label = "test.a" });
    Swapchain b = makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(3), .imageCount = 2, .label = "test.b" });
    Queue graphics = device.queue(QueueType::Graphics);
    for (int frame = 0; frame < 4; ++frame)
    {
        device.beginFrame();
        const Texture imageA = a.acquire();
        const Texture imageB = b.acquire();
        REQUIRE(imageA.bits != 0);
        REQUIRE(imageB.bits != 0);
        CHECK(imageA != imageB);
        const Counters before = device.counters();
        graphics.present(a);
        graphics.present(b);
        CHECK(device.counters().nativeSubmitCalls - before.nativeSubmitCalls == 2);
        device.endFrame();
    }
    device.destroy(a);
    device.destroy(b);
    destroyDevice(device);
    CHECK(messages.count() == 0);
}
