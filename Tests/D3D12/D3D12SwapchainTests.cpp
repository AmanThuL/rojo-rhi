//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12SwapchainTests.cpp
/// @brief Tests D3D12 swapchains against the DXGI flip-model swapchains, back buffers and presents they make.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "D3D12Common.h"
#include "D3D12Device.h"
#include "D3D12Presentation.h"
#include "D3D12QueueGate.h"
#include "D3D12Resources.h"
#include "Support/Backend.h"
#include "Support/D3D12/D3D12Readback.h"
#include "Support/D3D12/D3D12SwapchainProxy.h"
#include "Support/D3D12/D3D12Waits.h"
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
            // Submission folds the list's barrier only; the backend's direct clear list counts neither its barriers nor its clear.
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

TEST_CASE("a compute barrier from Undefined on an acquired image clears and waits on Graphics", "[d3d12]")
{
    // Shows that a first Compute barrier from Undefined records one direct clear, one signal and one wait, and gates Compute behind Graphics.
    const MessageCollection messages;
    Device device = makeDevice(DeviceDesc{ .framesInFlight = 2 });
    const Result<Fence> done = device.createFence(0, "test.done");
    REQUIRE(done.has_value());
    Swapchain swapchain =
        makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(0), .imageCount = 2, .maxLatency = 1, .label = "test.swapchain" });
    Queue compute = device.queue(QueueType::Compute);
    Queue graphics = device.queue(QueueType::Graphics);

    device.beginFrame();
    const Texture image = swapchain.acquire();
    REQUIRE(image.bits != 0);
    CommandList barrier = device.acquireCommandList(QueueType::Compute, "test.compute");
    barrier.barrier({}, {}, std::array{ TextureBarrier{ .texture = image, .oldLayout = Layout::Undefined, .newLayout = Layout::General } });
    barrier.end();
    const uint64_t listRecords = core::coreOf(barrier).counts.nativeRecordCalls;
    const uint64_t listBarriers = core::coreOf(barrier).counts.nativeBarriers;

    d3d12::Com<ID3D12Fence> gate = test::makeGate(device);
    test::holdQueue(device, QueueType::Graphics, gate.get());
    const Counters before = device.counters();
    const std::array doneValue{ FenceValue{ *done, 1 } };
    compute.submit(std::array{ barrier }, {}, doneValue);
    const Counters after = device.counters();
    // Compute ExecuteCommandLists + caller signal + direct ExecuteCommandLists + present-order signal + Compute wait.
    CHECK(after.nativeSubmitCalls - before.nativeSubmitCalls == 5u);
    // The backend's direct clear list counts neither its barriers nor its clear.
    CHECK(after.nativeBarriers - before.nativeBarriers == listBarriers);
    CHECK(after.nativeRecordCalls - before.nativeRecordCalls == listRecords);
    CHECK(after.nativeCreateCalls - before.nativeCreateCalls == 2u);

    CHECK(device.completedValue(*done) == 0u);
    CHECK_FALSE(device.wait({ *done, 1 }, 20'000'000));
    REQUIRE(SUCCEEDED(gate->Signal(1)));
    REQUIRE(device.wait({ *done, 1 }, test::kCaseWaitNs));

    CommandList present = device.acquireCommandList(QueueType::Graphics, "test.present");
    test::transition(present, image, Layout::General, Layout::Present);
    present.end();
    graphics.submit(std::array{ present }, doneValue);
    graphics.present(swapchain);
    device.endFrame();

    gate.reset();
    device.destroy(swapchain);
    device.destroy(*done);
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("a compute barrier from Undefined after an unrelated Graphics submit still clears and waits on Graphics", "[d3d12]")
{
    // Shows that an unrelated Graphics submit does not suppress the backend's clear, signal or wait for the Compute barrier.
    constexpr uint64_t kFillSize = 256;
    const MessageCollection messages;
    Device device = makeDevice(DeviceDesc{ .framesInFlight = 2 });
    const Result<Fence> done = device.createFence(0, "test.done");
    REQUIRE(done.has_value());
    const Result<Buffer> scratch = device.createBuffer(BufferDesc{ .size = kFillSize, .usage = BufferUsage::ShaderWrite, .label = "test.scratch" });
    REQUIRE(scratch.has_value());
    Swapchain swapchain =
        makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(0), .imageCount = 2, .maxLatency = 1, .label = "test.swapchain" });
    Queue compute = device.queue(QueueType::Compute);
    Queue graphics = device.queue(QueueType::Graphics);

    device.beginFrame();
    const Texture image = swapchain.acquire();
    REQUIRE(image.bits != 0);
    CommandList fill = device.acquireCommandList(QueueType::Graphics, "test.fill");
    fill.fillBuffer(*scratch, 0, kFillSize, 0);
    fill.end();
    graphics.submit(std::array{ fill });

    CommandList barrier = device.acquireCommandList(QueueType::Compute, "test.compute");
    barrier.barrier({}, {}, std::array{ TextureBarrier{ .texture = image, .oldLayout = Layout::Undefined, .newLayout = Layout::General } });
    barrier.end();
    const uint64_t listRecords = core::coreOf(barrier).counts.nativeRecordCalls;
    const uint64_t listBarriers = core::coreOf(barrier).counts.nativeBarriers;

    d3d12::Com<ID3D12Fence> gate = test::makeGate(device);
    test::holdQueue(device, QueueType::Graphics, gate.get());
    const Counters before = device.counters();
    const std::array doneValue{ FenceValue{ *done, 1 } };
    compute.submit(std::array{ barrier }, {}, doneValue);
    const Counters after = device.counters();
    CHECK(after.nativeSubmitCalls - before.nativeSubmitCalls == 5u);
    CHECK(after.nativeBarriers - before.nativeBarriers == listBarriers);
    CHECK(after.nativeRecordCalls - before.nativeRecordCalls == listRecords);
    CHECK(after.nativeCreateCalls - before.nativeCreateCalls == 2u);

    CHECK(device.completedValue(*done) == 0u);
    CHECK_FALSE(device.wait({ *done, 1 }, 20'000'000));
    REQUIRE(SUCCEEDED(gate->Signal(1)));
    REQUIRE(device.wait({ *done, 1 }, test::kCaseWaitNs));

    CommandList present = device.acquireCommandList(QueueType::Graphics, "test.present");
    test::transition(present, image, Layout::General, Layout::Present);
    present.end();
    graphics.submit(std::array{ present }, doneValue);
    graphics.present(swapchain);
    device.endFrame();

    gate.reset();
    device.destroy(*scratch);
    device.destroy(swapchain);
    device.destroy(*done);
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("a second compute barrier from Undefined after the same acquire adds no clear, signal or wait", "[d3d12]")
{
    // Shows that the acquire flag is cleared on the first Compute submit so a later Compute discard from Undefined adds nothing.
    const MessageCollection messages;
    Device device = makeDevice(DeviceDesc{ .framesInFlight = 2 });
    const Result<Fence> done = device.createFence(0, "test.done");
    REQUIRE(done.has_value());
    Swapchain swapchain =
        makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(0), .imageCount = 2, .maxLatency = 1, .label = "test.swapchain" });
    Queue compute = device.queue(QueueType::Compute);
    Queue graphics = device.queue(QueueType::Graphics);

    device.beginFrame();
    const Texture image = swapchain.acquire();
    REQUIRE(image.bits != 0);

    CommandList first = device.acquireCommandList(QueueType::Compute, "test.first");
    first.barrier(
        {}, {}, std::array{ TextureBarrier{ .texture = image, .dstStage = Stage::ComputeShader, .oldLayout = Layout::Undefined, .newLayout = Layout::General } }
    );
    first.end();
    const uint64_t firstRecords = core::coreOf(first).counts.nativeRecordCalls;
    const uint64_t firstBarriers = core::coreOf(first).counts.nativeBarriers;
    const Counters beforeFirst = device.counters();
    compute.submit(std::array{ first }, {}, std::array{ FenceValue{ *done, 1 } });
    const Counters afterFirst = device.counters();
    CHECK(afterFirst.nativeSubmitCalls - beforeFirst.nativeSubmitCalls == 5u);
    CHECK(afterFirst.nativeBarriers - beforeFirst.nativeBarriers == firstBarriers);
    CHECK(afterFirst.nativeRecordCalls - beforeFirst.nativeRecordCalls == firstRecords);
    CHECK(afterFirst.nativeCreateCalls - beforeFirst.nativeCreateCalls == 2u);

    CommandList second = device.acquireCommandList(QueueType::Compute, "test.second");
    second.barrier(
        {},
        {},
        std::array{ TextureBarrier{ .texture = image,
                                    .srcStage = Stage::ComputeShader,
                                    .dstStage = Stage::ComputeShader,
                                    .oldLayout = Layout::Undefined,
                                    .newLayout = Layout::General } }
    );
    second.end();
    const uint64_t secondRecords = core::coreOf(second).counts.nativeRecordCalls;
    const uint64_t secondBarriers = core::coreOf(second).counts.nativeBarriers;
    const Counters beforeSecond = device.counters();
    const std::array secondDone{ FenceValue{ *done, 2 } };
    compute.submit(std::array{ second }, {}, secondDone);
    const Counters afterSecond = device.counters();
    CHECK(afterSecond.nativeSubmitCalls - beforeSecond.nativeSubmitCalls == 2u);
    CHECK(afterSecond.nativeBarriers - beforeSecond.nativeBarriers == secondBarriers);
    CHECK(afterSecond.nativeRecordCalls - beforeSecond.nativeRecordCalls == secondRecords);
    CHECK(afterSecond.nativeCreateCalls == beforeSecond.nativeCreateCalls);

    CommandList present = device.acquireCommandList(QueueType::Graphics, "test.present");
    test::transition(present, image, Layout::General, Layout::Present);
    present.end();
    graphics.submit(std::array{ present }, secondDone);
    graphics.present(swapchain);
    device.endFrame();

    REQUIRE(device.wait({ *done, 2 }, test::kCaseWaitNs));
    device.destroy(swapchain);
    device.destroy(*done);
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("a compute barrier not from Undefined after a Graphics write adds nothing and preserves the image", "[d3d12]")
{
    // Shows that a non-Undefined Compute barrier ordered after a render pass or resolve clears nothing and leaves the rendered texels intact.
    const bool resolve = GENERATE(false, true);
    CAPTURE(resolve);
    const MessageCollection messages;
    Device device = makeDevice(DeviceDesc{ .framesInFlight = 2 });
    if (resolve)
    {
        const FormatCapabilities caps = device.formatCapabilities(Format::RGBA8Unorm);
        if (!caps.resolve || (caps.sampleCounts & 4u) == 0)
        {
            destroyDevice(device);
            SKIP("device does not support 4x multisampled resolve for RGBA8Unorm");
        }
    }
    const Result<Fence> graphicsDone = device.createFence(0, "test.graphicsDone");
    const Result<Fence> computeDone = device.createFence(0, "test.computeDone");
    REQUIRE((graphicsDone.has_value() && computeDone.has_value()));
    Swapchain swapchain = makeSwapchain(
        device, SwapchainDesc{ .nativeSurface = test::surface(0), .format = Format::RGBA8Unorm, .imageCount = 2, .maxLatency = 1, .label = "test.swapchain" }
    );
    const Extent2D extent = SwapchainImpl::of(swapchain).core.extent;
    Texture multisample = {};
    if (resolve)
    {
        Result<Texture> created = device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm,
                         .extent = { extent.width, extent.height, 1 },
                         .samples = 4,
                         .usage = TextureUsage::RenderTarget,
                         .label = "test.msaa" }
        );
        REQUIRE(created.has_value());
        multisample = *created;
    }
    Queue graphics = device.queue(QueueType::Graphics);
    Queue compute = device.queue(QueueType::Compute);

    // Exact RGBA8 bytes: 51, 102, 153, 204.
    constexpr ClearColor kClear{ 0.2f, 0.4f, 0.6f, 0.8f };
    constexpr std::array<std::byte, 4> kExpected = { std::byte{ 51 }, std::byte{ 102 }, std::byte{ 153 }, std::byte{ 204 } };

    device.beginFrame();
    const Texture image = swapchain.acquire();
    REQUIRE(image.bits != 0);
    CommandList render = device.acquireCommandList(QueueType::Graphics, "test.render");
    if (resolve)
    {
        test::transition(render, multisample, Layout::Undefined, Layout::ColorAttachment);
        test::transition(render, image, Layout::Undefined, Layout::ColorAttachment);
        const std::array colors{ ColorAttachment{
            .texture = multisample, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clear = kClear, .resolve = image } };
        render.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, extent.width, extent.height }, .label = "test.resolve" });
    }
    else
    {
        test::transition(render, image, Layout::Undefined, Layout::ColorAttachment);
        const std::array colors{ ColorAttachment{ .texture = image, .load = LoadOp::Clear, .store = StoreOp::Store, .clear = kClear } };
        render.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, extent.width, extent.height }, .label = "test.render" });
    }
    render.endRenderPass();
    test::transition(render, image, Layout::ColorAttachment, Layout::General);
    render.end();
    const std::array graphicsValue{ FenceValue{ *graphicsDone, 1 } };
    graphics.submit(std::array{ render }, {}, graphicsValue);

    CommandList barrier = device.acquireCommandList(QueueType::Compute, "test.compute");
    barrier.barrier({}, {}, std::array{ TextureBarrier{ .texture = image, .oldLayout = Layout::General, .newLayout = Layout::General } });
    barrier.end();
    const uint64_t listRecords = core::coreOf(barrier).counts.nativeRecordCalls;
    const uint64_t listBarriers = core::coreOf(barrier).counts.nativeBarriers;
    const Counters before = device.counters();
    const std::array computeValue{ FenceValue{ *computeDone, 1 } };
    compute.submit(std::array{ barrier }, graphicsValue, computeValue);
    const Counters after = device.counters();
    // Caller wait + Compute ExecuteCommandLists + caller signal; no backend clear, signal or wait.
    CHECK(after.nativeSubmitCalls - before.nativeSubmitCalls == 3u);
    CHECK(after.nativeBarriers - before.nativeBarriers == listBarriers);
    CHECK(after.nativeRecordCalls - before.nativeRecordCalls == listRecords);
    CHECK(after.nativeCreateCalls == before.nativeCreateCalls);

    REQUIRE(device.wait({ *computeDone, 1 }, test::kCaseWaitNs));
    const auto* payload = static_cast<const d3d12::TexturePayload*>(DeviceImpl::of(device).core.pool<Texture>().native(image));
    REQUIRE(payload != nullptr);
    // VU-rojo-present-0012 forbids public copies from a swapchain image, so read the idle back buffer natively.
    const std::vector<std::byte> pixels = test::readNativeTexture(DeviceImpl::of(device), payload->resource, 0, D3D12_BARRIER_LAYOUT_COMMON);
    const size_t texelCount = size_t{ extent.width } * extent.height;
    REQUIRE(pixels.size() == texelCount * 4);
    size_t mismatches = 0;
    for (size_t i = 0; i < texelCount; ++i)
    {
        if (pixels[i * 4] != kExpected[0] || pixels[i * 4 + 1] != kExpected[1] || pixels[i * 4 + 2] != kExpected[2] || pixels[i * 4 + 3] != kExpected[3])
        {
            ++mismatches;
        }
    }
    CHECK(mismatches == 0u);

    CommandList present = device.acquireCommandList(QueueType::Graphics, "test.present");
    test::transition(present, image, Layout::General, Layout::Present);
    present.end();
    graphics.submit(std::array{ present }, computeValue);
    graphics.present(swapchain);
    device.endFrame();

    if (multisample.bits != 0)
    {
        device.destroy(multisample);
    }
    device.destroy(swapchain);
    device.destroy(*computeDone);
    device.destroy(*graphicsDone);
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("three swapchains in one compute list record three clears with one signal and one wait", "[d3d12]")
{
    // Shows that spilling past the two inline swapchain notes drops no image and still orders the submission with one signal and one wait.
    const MessageCollection messages;
    Device device = makeDevice(DeviceDesc{ .framesInFlight = 2 });
    const Result<Fence> done = device.createFence(0, "test.done");
    REQUIRE(done.has_value());
    std::array<Swapchain, 3> swapchains = {};
    for (uint32_t i = 0; i < swapchains.size(); ++i)
    {
        swapchains[i] = makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(i), .imageCount = 2, .maxLatency = 1, .label = "test.swapchain" });
    }
    Queue compute = device.queue(QueueType::Compute);
    Queue graphics = device.queue(QueueType::Graphics);

    device.beginFrame();
    std::array<Texture, 3> images = {};
    std::array<TextureBarrier, 3> barriers = {};
    for (size_t i = 0; i < swapchains.size(); ++i)
    {
        images[i] = swapchains[i].acquire();
        REQUIRE(images[i].bits != 0);
        barriers[i] = TextureBarrier{ .texture = images[i], .oldLayout = Layout::Undefined, .newLayout = Layout::General };
    }
    CommandList list = device.acquireCommandList(QueueType::Compute, "test.compute");
    list.barrier({}, {}, barriers);
    list.end();
    const uint64_t listRecords = core::coreOf(list).counts.nativeRecordCalls;
    const uint64_t listBarriers = core::coreOf(list).counts.nativeBarriers;
    const Counters before = device.counters();
    const std::array doneValue{ FenceValue{ *done, 1 } };
    compute.submit(std::array{ list }, {}, doneValue);
    const Counters after = device.counters();
    // One direct ExecuteCommandLists, one signal and one wait across all three cleared back buffers.
    CHECK(after.nativeSubmitCalls - before.nativeSubmitCalls == 5u);
    CHECK(after.nativeBarriers - before.nativeBarriers == listBarriers);
    CHECK(after.nativeRecordCalls - before.nativeRecordCalls == listRecords);
    CHECK(after.nativeCreateCalls - before.nativeCreateCalls == 2u);

    CommandList present = device.acquireCommandList(QueueType::Graphics, "test.present");
    for (const Texture image : images)
    {
        test::transition(present, image, Layout::General, Layout::Present);
    }
    present.end();
    graphics.submit(std::array{ present }, doneValue);
    for (const Swapchain swapchain : swapchains)
    {
        graphics.present(swapchain);
    }
    device.endFrame();

    REQUIRE(device.wait({ *done, 1 }, test::kCaseWaitNs));
    for (const Swapchain swapchain : swapchains)
    {
        device.destroy(swapchain);
    }
    device.destroy(*done);
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("an unflagged compute list, including a reused list on an ordinary texture, adds no clear, signal or wait", "[d3d12]")
{
    // Shows that acquiring a pooled Compute list resets its swapchain notes and ordinary barriers trigger no present-order work.
    const MessageCollection messages;
    Device device = makeDevice(DeviceDesc{ .framesInFlight = 2 });
    const Result<Fence> done = device.createFence(0, "test.done");
    REQUIRE(done.has_value());
    const Result<Texture> ordinary = device.createTexture(
        TextureDesc{ .format = Format::RGBA8Unorm, .extent = { 64, 64, 1 }, .usage = TextureUsage::Storage | TextureUsage::Sampled, .label = "test.ordinary" }
    );
    REQUIRE(ordinary.has_value());
    Swapchain swapchain =
        makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(0), .imageCount = 2, .maxLatency = 1, .label = "test.swapchain" });
    Queue compute = device.queue(QueueType::Compute);
    Queue graphics = device.queue(QueueType::Graphics);

    // Frame 1 populates slot 1's Compute list with a swapchain note.
    device.beginFrame();
    const Texture image = swapchain.acquire();
    REQUIRE(image.bits != 0);
    CommandList flagged = device.acquireCommandList(QueueType::Compute, "test.flagged");
    ID3D12GraphicsCommandList9* const firstNative = CommandListImpl::of(flagged).state.list.get();
    flagged.barrier({}, {}, std::array{ TextureBarrier{ .texture = image, .oldLayout = Layout::Undefined, .newLayout = Layout::General } });
    flagged.end();
    const uint64_t flaggedRecords = core::coreOf(flagged).counts.nativeRecordCalls;
    const uint64_t flaggedBarriers = core::coreOf(flagged).counts.nativeBarriers;
    const Counters beforeFlagged = device.counters();
    const std::array firstDone{ FenceValue{ *done, 1 } };
    compute.submit(std::array{ flagged }, {}, firstDone);
    const Counters afterFlagged = device.counters();
    CHECK(afterFlagged.nativeSubmitCalls - beforeFlagged.nativeSubmitCalls == 5u);
    CHECK(afterFlagged.nativeBarriers - beforeFlagged.nativeBarriers == flaggedBarriers);
    CHECK(afterFlagged.nativeRecordCalls - beforeFlagged.nativeRecordCalls == flaggedRecords);
    CommandList present = device.acquireCommandList(QueueType::Graphics, "test.present");
    test::transition(present, image, Layout::General, Layout::Present);
    present.end();
    graphics.submit(std::array{ present }, firstDone);
    graphics.present(swapchain);
    device.endFrame();

    // Frame 2 runs a fresh unflagged Compute list on slot 0 barriering an ordinary texture.
    device.beginFrame();
    CommandList plain = device.acquireCommandList(QueueType::Compute, "test.plain");
    test::transition(plain, *ordinary, Layout::Undefined, Layout::General);
    plain.end();
    const uint64_t plainRecords = core::coreOf(plain).counts.nativeRecordCalls;
    const uint64_t plainBarriers = core::coreOf(plain).counts.nativeBarriers;
    const Counters beforePlain = device.counters();
    const std::array secondDone{ FenceValue{ *done, 2 } };
    compute.submit(std::array{ plain }, {}, secondDone);
    const Counters afterPlain = device.counters();
    CHECK(afterPlain.nativeSubmitCalls - beforePlain.nativeSubmitCalls == 2u);
    CHECK(afterPlain.nativeBarriers - beforePlain.nativeBarriers == plainBarriers);
    CHECK(afterPlain.nativeRecordCalls - beforePlain.nativeRecordCalls == plainRecords);
    CHECK(afterPlain.nativeCreateCalls == beforePlain.nativeCreateCalls);
    graphics.submit({}, secondDone);
    device.endFrame();

    // Frame 3 reuses frame 1's Compute list from slot 1 for an ordinary texture barrier.
    device.beginFrame();
    CommandList reused = device.acquireCommandList(QueueType::Compute, "test.reused");
    CHECK(CommandListImpl::of(reused).state.list.get() == firstNative);
    CHECK(CommandListImpl::of(reused).state.swapchainInlineCount == 0u);
    CHECK(CommandListImpl::of(reused).state.swapchainBarriers.overflow.empty());
    test::transition(reused, *ordinary, Layout::General, Layout::General);
    reused.end();
    const uint64_t reusedRecords = core::coreOf(reused).counts.nativeRecordCalls;
    const uint64_t reusedBarriers = core::coreOf(reused).counts.nativeBarriers;
    const Counters beforeReused = device.counters();
    const std::array thirdDone{ FenceValue{ *done, 3 } };
    compute.submit(std::array{ reused }, {}, thirdDone);
    const Counters afterReused = device.counters();
    CHECK(afterReused.nativeSubmitCalls - beforeReused.nativeSubmitCalls == 2u);
    CHECK(afterReused.nativeBarriers - beforeReused.nativeBarriers == reusedBarriers);
    CHECK(afterReused.nativeRecordCalls - beforeReused.nativeRecordCalls == reusedRecords);
    CHECK(afterReused.nativeCreateCalls == beforeReused.nativeCreateCalls);
    graphics.submit({}, thirdDone);
    device.endFrame();

    REQUIRE(device.wait({ *done, 3 }, test::kCaseWaitNs));
    device.destroy(*ordinary);
    device.destroy(swapchain);
    device.destroy(*done);
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("two flagged compute submits in one frame reuse the slot allocator and wait on Graphics", "[d3d12]")
{
    // Shows that a second flagged Compute submit in the same frame re-records the slot's one list and allocator while the first is still blocked.
    const MessageCollection messages;
    Device device = makeDevice(DeviceDesc{ .framesInFlight = 2 });
    const Result<Fence> done = device.createFence(0, "test.done");
    REQUIRE(done.has_value());
    Swapchain swapchainX =
        makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(0), .imageCount = 2, .maxLatency = 1, .label = "test.swapchainX" });
    Swapchain swapchainY =
        makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(1), .imageCount = 2, .maxLatency = 1, .label = "test.swapchainY" });
    Queue compute = device.queue(QueueType::Compute);
    Queue graphics = device.queue(QueueType::Graphics);

    device.beginFrame();
    const uint32_t frameSlot = static_cast<uint32_t>(DeviceImpl::of(device).core.frameNumber() % DeviceImpl::of(device).core.framesInFlight());
    d3d12::PresentOrder& presentOrder = DeviceImpl::of(device).presentOrder;
    const Texture imageX = swapchainX.acquire();
    const Texture imageY = swapchainY.acquire();
    REQUIRE((imageX.bits != 0 && imageY.bits != 0));

    CommandList listX = device.acquireCommandList(QueueType::Compute, "test.computeX");
    listX.barrier({}, {}, std::array{ TextureBarrier{ .texture = imageX, .oldLayout = Layout::Undefined, .newLayout = Layout::General } });
    listX.end();
    CommandList listY = device.acquireCommandList(QueueType::Compute, "test.computeY");
    listY.barrier({}, {}, std::array{ TextureBarrier{ .texture = imageY, .oldLayout = Layout::Undefined, .newLayout = Layout::General } });
    listY.end();

    d3d12::Com<ID3D12Fence> gate = test::makeGate(device);
    test::holdQueue(device, QueueType::Graphics, gate.get());

    const uint64_t listXRecords = core::coreOf(listX).counts.nativeRecordCalls;
    const uint64_t listXBarriers = core::coreOf(listX).counts.nativeBarriers;
    const Counters beforeX = device.counters();
    const std::array firstDone{ FenceValue{ *done, 1 } };
    compute.submit(std::array{ listX }, {}, firstDone);
    const Counters afterX = device.counters();
    // Compute ExecuteCommandLists + caller signal + direct ExecuteCommandLists + present-order signal + Compute wait.
    CHECK(afterX.nativeSubmitCalls - beforeX.nativeSubmitCalls == 5u);
    CHECK(afterX.nativeBarriers - beforeX.nativeBarriers == listXBarriers);
    CHECK(afterX.nativeRecordCalls - beforeX.nativeRecordCalls == listXRecords);
    CHECK(afterX.nativeCreateCalls - beforeX.nativeCreateCalls == 2u);
    CHECK(presentOrder.value == 1u);
    CHECK(presentOrder.slots[frameSlot].used);
    ID3D12CommandAllocator* const slotAllocator = presentOrder.slots[frameSlot].allocator.get();
    ID3D12GraphicsCommandList9* const slotList = presentOrder.slots[frameSlot].list.get();
    CHECK((slotAllocator != nullptr && slotList != nullptr));

    const uint64_t listYRecords = core::coreOf(listY).counts.nativeRecordCalls;
    const uint64_t listYBarriers = core::coreOf(listY).counts.nativeBarriers;
    const Counters beforeY = device.counters();
    const std::array secondDone{ FenceValue{ *done, 2 } };
    compute.submit(std::array{ listY }, {}, secondDone);
    const Counters afterY = device.counters();
    // Reuses the slot's allocator and list: 3 extra queue calls again, no new native object.
    CHECK(afterY.nativeSubmitCalls - beforeY.nativeSubmitCalls == 5u);
    CHECK(afterY.nativeBarriers - beforeY.nativeBarriers == listYBarriers);
    CHECK(afterY.nativeRecordCalls - beforeY.nativeRecordCalls == listYRecords);
    CHECK(afterY.nativeCreateCalls == beforeY.nativeCreateCalls);
    CHECK(presentOrder.value == 2u);
    CHECK(presentOrder.slots[frameSlot].used);
    CHECK(presentOrder.slots[frameSlot].allocator.get() == slotAllocator);
    CHECK(presentOrder.slots[frameSlot].list.get() == slotList);

    CHECK(device.completedValue(*done) == 0u);
    CHECK_FALSE(device.wait({ *done, 1 }, 20'000'000));
    CHECK_FALSE(device.wait({ *done, 2 }, 20'000'000));
    REQUIRE(SUCCEEDED(gate->Signal(1)));
    REQUIRE(device.wait({ *done, 2 }, test::kCaseWaitNs));
    CHECK(device.completedValue(*done) == 2u);

    CommandList present = device.acquireCommandList(QueueType::Graphics, "test.present");
    test::transition(present, imageX, Layout::General, Layout::Present);
    test::transition(present, imageY, Layout::General, Layout::Present);
    present.end();
    graphics.submit(std::array{ present }, secondDone);
    graphics.present(swapchainX);
    graphics.present(swapchainY);
    device.endFrame();

    gate.reset();
    device.destroy(swapchainY);
    device.destroy(swapchainX);
    device.destroy(*done);
    destroyDevice(device);
    CHECK(messages.count() == 0);
}

TEST_CASE("several compute lists in one submission share one direct execute, signal and wait", "[d3d12]")
{
    // Shows that [A, B] where A barriers X and B barriers X and Y runs one present-order batch and clears both acquire flags, and a repeat adds nothing.
    const MessageCollection messages;
    Device device = makeDevice(DeviceDesc{ .framesInFlight = 2 });
    const Result<Fence> done = device.createFence(0, "test.done");
    REQUIRE(done.has_value());
    Swapchain swapchainX =
        makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(0), .imageCount = 2, .maxLatency = 1, .label = "test.swapchainX" });
    Swapchain swapchainY =
        makeSwapchain(device, SwapchainDesc{ .nativeSurface = test::surface(1), .imageCount = 2, .maxLatency = 1, .label = "test.swapchainY" });
    Queue compute = device.queue(QueueType::Compute);
    Queue graphics = device.queue(QueueType::Graphics);

    device.beginFrame();
    const uint32_t frameSlot = static_cast<uint32_t>(DeviceImpl::of(device).core.frameNumber() % DeviceImpl::of(device).core.framesInFlight());
    d3d12::PresentOrder& presentOrder = DeviceImpl::of(device).presentOrder;
    const Texture imageX = swapchainX.acquire();
    const Texture imageY = swapchainY.acquire();
    REQUIRE((imageX.bits != 0 && imageY.bits != 0));
    const auto* payloadX = static_cast<const d3d12::TexturePayload*>(DeviceImpl::of(device).core.pool<Texture>().native(imageX));
    const auto* payloadY = static_cast<const d3d12::TexturePayload*>(DeviceImpl::of(device).core.pool<Texture>().native(imageY));
    REQUIRE((payloadX != nullptr && payloadY != nullptr));
    CHECK(payloadX->pendingAcquire.load());
    CHECK(payloadY->pendingAcquire.load());
    CHECK(presentOrder.value == 0u);
    CHECK_FALSE(presentOrder.slots[frameSlot].used);

    CommandList listA = device.acquireCommandList(QueueType::Compute, "test.listA");
    listA.barrier(
        {},
        {},
        std::array{ TextureBarrier{ .texture = imageX, .dstStage = Stage::ComputeShader, .oldLayout = Layout::Undefined, .newLayout = Layout::General } }
    );
    listA.end();
    CommandList listB = device.acquireCommandList(QueueType::Compute, "test.listB");
    listB.barrier(
        {},
        {},
        std::array{ TextureBarrier{ .texture = imageX,
                                    .srcStage = Stage::ComputeShader,
                                    .dstStage = Stage::ComputeShader,
                                    .oldLayout = Layout::Undefined,
                                    .newLayout = Layout::General },
                    TextureBarrier{ .texture = imageY, .dstStage = Stage::ComputeShader, .oldLayout = Layout::Undefined, .newLayout = Layout::General } }
    );
    listB.end();

    const uint64_t firstRecords = core::coreOf(listA).counts.nativeRecordCalls + core::coreOf(listB).counts.nativeRecordCalls;
    const uint64_t firstBarriers = core::coreOf(listA).counts.nativeBarriers + core::coreOf(listB).counts.nativeBarriers;
    const Counters beforeFirst = device.counters();
    const std::array firstDone{ FenceValue{ *done, 1 } };
    compute.submit(std::array{ listA, listB }, {}, firstDone);
    const Counters afterFirst = device.counters();
    // Compute ExecuteCommandLists + caller signal + one direct ExecuteCommandLists + one present-order signal + one Compute wait.
    CHECK(afterFirst.nativeSubmitCalls - beforeFirst.nativeSubmitCalls == 5u);
    CHECK(afterFirst.nativeBarriers - beforeFirst.nativeBarriers == firstBarriers);
    CHECK(afterFirst.nativeRecordCalls - beforeFirst.nativeRecordCalls == firstRecords);
    CHECK(afterFirst.nativeCreateCalls - beforeFirst.nativeCreateCalls == 2u);
    CHECK_FALSE(payloadX->pendingAcquire.load());
    CHECK_FALSE(payloadY->pendingAcquire.load());
    CHECK(presentOrder.value == 1u);
    CHECK(presentOrder.slots[frameSlot].used);

    CommandList listC = device.acquireCommandList(QueueType::Compute, "test.listC");
    listC.barrier(
        {},
        {},
        std::array{ TextureBarrier{ .texture = imageX,
                                    .srcStage = Stage::ComputeShader,
                                    .dstStage = Stage::ComputeShader,
                                    .oldLayout = Layout::Undefined,
                                    .newLayout = Layout::General } }
    );
    listC.end();
    CommandList listD = device.acquireCommandList(QueueType::Compute, "test.listD");
    listD.barrier(
        {},
        {},
        std::array{ TextureBarrier{ .texture = imageX,
                                    .srcStage = Stage::ComputeShader,
                                    .dstStage = Stage::ComputeShader,
                                    .oldLayout = Layout::Undefined,
                                    .newLayout = Layout::General },
                    TextureBarrier{ .texture = imageY,
                                    .srcStage = Stage::ComputeShader,
                                    .dstStage = Stage::ComputeShader,
                                    .oldLayout = Layout::Undefined,
                                    .newLayout = Layout::General } }
    );
    listD.end();

    const uint64_t secondRecords = core::coreOf(listC).counts.nativeRecordCalls + core::coreOf(listD).counts.nativeRecordCalls;
    const uint64_t secondBarriers = core::coreOf(listC).counts.nativeBarriers + core::coreOf(listD).counts.nativeBarriers;
    const Counters beforeSecond = device.counters();
    const std::array secondDone{ FenceValue{ *done, 2 } };
    compute.submit(std::array{ listC, listD }, {}, secondDone);
    const Counters afterSecond = device.counters();
    CHECK(afterSecond.nativeSubmitCalls - beforeSecond.nativeSubmitCalls == 2u);
    CHECK(afterSecond.nativeBarriers - beforeSecond.nativeBarriers == secondBarriers);
    CHECK(afterSecond.nativeRecordCalls - beforeSecond.nativeRecordCalls == secondRecords);
    CHECK(afterSecond.nativeCreateCalls == beforeSecond.nativeCreateCalls);
    CHECK(presentOrder.value == 1u);

    CommandList present = device.acquireCommandList(QueueType::Graphics, "test.present");
    test::transition(present, imageX, Layout::General, Layout::Present);
    test::transition(present, imageY, Layout::General, Layout::Present);
    present.end();
    graphics.submit(std::array{ present }, secondDone);
    graphics.present(swapchainX);
    graphics.present(swapchainY);
    device.endFrame();

    REQUIRE(device.wait({ *done, 2 }, test::kCaseWaitNs));
    device.destroy(swapchainY);
    device.destroy(swapchainX);
    device.destroy(*done);
    destroyDevice(device);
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
