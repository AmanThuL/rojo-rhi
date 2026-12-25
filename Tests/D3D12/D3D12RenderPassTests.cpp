//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12RenderPassTests.cpp
/// @brief Tests D3D12 render passes: their native calls, load, store and resolve operations, the resolve barriers and counts.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "D3D12Common.h"
#include "D3D12Device.h"
#include "D3D12Recording.h"
#include "D3D12Resources.h"
#include "Support/D3D12/D3D12Readback.h"
#include "Support/D3D12/D3D12Waits.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kSize = 4;

    constexpr uint32_t kSamples = 4;

    // The message callback may fill `g_messages` from any thread.
    std::mutex g_messagesMutex;

    std::vector<std::string> g_messages;

    void collectMessage(MessageSeverity severity, std::string_view message, void*)
    {
        if (severity == MessageSeverity::Info)
        {
            return;
        }
        const std::lock_guard lock(g_messagesMutex);
        g_messages.emplace_back(message);
    }

    // Collects warnings and errors, the debug layer's included, into `g_messages`, emptied first, while it lives.
    class MessageCollection
    {
      public:
        MessageCollection();
        ~MessageCollection();

        MessageCollection(const MessageCollection&) = delete;

        MessageCollection& operator=(const MessageCollection&) = delete;

        size_t count() const;
    };

    MessageCollection::MessageCollection()
    {
        {
            const std::lock_guard lock(g_messagesMutex);
            g_messages.clear();
        }
        setMessageCallback(collectMessage, nullptr);
    }

    MessageCollection::~MessageCollection()
    {
        setMessageCallback(nullptr, nullptr);
    }

    size_t MessageCollection::count() const
    {
        const std::lock_guard lock(g_messagesMutex);
        for (const std::string& message : g_messages)
        {
            UNSCOPED_INFO("message: " << message);
        }
        return g_messages.size();
    }

    // Times scopes and emits their events, so a pass's counts include its two queries and its event pair.
    Device makeDevice()
    {
        Result<Device> created = createDevice({ .scopeTimings = true, .debugMarkers = true });
        REQUIRE(created.has_value());
        return *created;
    }

    Fence makeFence(Device device, std::string_view label)
    {
        Result<Fence> created = device.createFence(0, label);
        REQUIRE(created.has_value());
        return *created;
    }

    Texture makeTexture(Device device, Format format, uint32_t samples, TextureUsage usage, std::string_view label)
    {
        Result<Texture> created = device.createTexture({ .format = format, .extent = { kSize, kSize, 1 }, .samples = samples, .usage = usage, .label = label });
        REQUIRE(created.has_value());
        return *created;
    }

    Texture makeColor(Device device, std::string_view label)
    {
        return makeTexture(device, Format::RGBA8Unorm, 1, TextureUsage::RenderTarget, label);
    }

    Texture makeMultisample(Device device, std::string_view label)
    {
        return makeTexture(device, Format::RGBA8Unorm, kSamples, TextureUsage::RenderTarget, label);
    }

    const d3d12::TexturePayload& payloadOf(Device device, Texture texture)
    {
        const auto* payload = static_cast<const d3d12::TexturePayload*>(DeviceImpl::of(device).core.pool<Texture>().native(texture));
        REQUIRE(payload != nullptr);
        REQUIRE(payload->resource != nullptr);
        return *payload;
    }

    d3d12::ListState& stateOf(CommandList list)
    {
        return CommandListImpl::of(list).state;
    }

    uint64_t recordCalls(CommandList list)
    {
        return core::coreOf(list).counts.nativeRecordCalls;
    }

    uint64_t nativeBarriers(CommandList list)
    {
        return core::coreOf(list).counts.nativeBarriers;
    }

    uint64_t passesBegun(CommandList list)
    {
        return core::coreOf(list).counts.encodersOpened;
    }

    struct Use
    {
        Stage stage = Stage::None;
        Access access = Access::None;
    };

    // The use a barrier into `layout` names as its destination and one out of it as its source: `ColorAttachment` names
    // the color-attachment and resolve stages with color-attachment reads and writes and resolve writes,
    // `DepthStencilWrite` depth-stencil reads and writes, and `CopySrc` copy reads.
    Use useOf(Layout layout)
    {
        switch (layout)
        {
        case Layout::ColorAttachment:
            return { Stage::ColorAttachment | Stage::Resolve, Access::ColorAttachmentRead | Access::ColorAttachmentWrite | Access::Resolve };
        case Layout::DepthStencilWrite: return { Stage::DepthStencil, Access::DepthStencilRead | Access::DepthStencilWrite };
        case Layout::CopySrc: return { Stage::Copy, Access::CopyRead };
        default: return {};
        }
    }

    // Waits for the use `from` permits and holds back the use `to` permits; from `Undefined` it waits for nothing.
    TextureBarrier transition(Texture texture, Layout from, Layout to)
    {
        const Use before = useOf(from);
        const Use after = useOf(to);
        return { .texture = texture,
                 .srcStage = before.stage,
                 .srcAccess = before.access,
                 .dstStage = after.stage,
                 .dstAccess = after.access,
                 .oldLayout = from,
                 .newLayout = to };
    }

    void transitionAll(CommandList list, std::span<const Texture> textures, Layout from, Layout to)
    {
        std::vector<TextureBarrier> barriers;
        for (const Texture texture : textures)
        {
            barriers.push_back(transition(texture, from, to));
        }
        list.barrier({}, {}, barriers);
    }

    RenderPassDesc passOf(std::span<const ColorAttachment> colors, const DepthAttachment& depth = {})
    {
        return RenderPassDesc{ .colors = colors, .depth = depth, .area = { 0, 0, kSize, kSize }, .label = "test.pass" };
    }

    void submitAndWait(Device device, CommandList list, Fence done, uint64_t value)
    {
        list.end();
        const std::array<FenceValue, 1> signal{ FenceValue{ done, value } };
        device.queue(QueueType::Graphics).submit(std::span(&list, 1), {}, signal);
        REQUIRE(device.wait({ done, value }, test::kCaseWaitNs));
    }

    std::vector<std::byte> filled(const std::array<uint8_t, 4>& texel)
    {
        std::vector<std::byte> bytes;
        for (uint32_t i = 0; i < kSize * kSize; ++i)
        {
            for (const uint8_t channel : texel)
            {
                bytes.push_back(static_cast<std::byte>(channel));
            }
        }
        return bytes;
    }
} // namespace

TEST_CASE("a pass without a resolve costs BeginRenderPass, EndRenderPass and the scope; its starting values wait for a draw that reads them", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture color = makeColor(device, "test.color");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.passes");
    d3d12::ListState& state = stateOf(list);
    // The native list's dynamic state is unknown after its Reset.
    CHECK(!state.dynamic.stencilReference.has_value());
    CHECK(!state.dynamic.blendFactor.has_value());
    transitionAll(list, std::array{ color }, Layout::Undefined, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = color, .load = LoadOp::Clear, .clear = { 0.0f, 1.0f, 0.0f, 1.0f } } };
    uint64_t before = recordCalls(list);
    const uint64_t barriers = nativeBarriers(list);
    // BeginEvent and EndQuery for the pass's scope, and BeginRenderPass. The starting stencil reference and blend factor are
    // owed to the first draw whose pipeline reads them; no draw here does.
    list.beginRenderPass(passOf(colors));
    CHECK(recordCalls(list) - before == 3u);
    CHECK(!state.dynamic.stencilReference.has_value());
    CHECK(!state.dynamic.blendFactor.has_value());
    CHECK(state.dynamic.stencilReferenceOwed);
    CHECK(state.dynamic.blendFactorOwed);
    const core::ScopeRecord& scope = core::coreOf(list).scopeLog.back();
    CHECK(scope.label == "test.pass");
    CHECK(scope.timestamp == ((state.ordinal << 16) | 0u));
    CHECK(state.timestamps.open == std::vector<uint32_t>{ 0 });
    REQUIRE(state.pass.targetCount == 1u);
    const D3D12_RENDER_PASS_RENDER_TARGET_DESC& target = state.pass.targets[0];
    CHECK(target.cpuDescriptor.ptr == d3d12::targetView(payloadOf(device, color), 0, 0).ptr);
    CHECK(target.BeginningAccess.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR);
    CHECK(target.BeginningAccess.Clear.ClearValue.Format == DXGI_FORMAT_R8G8B8A8_UNORM);
    CHECK(target.BeginningAccess.Clear.ClearValue.Color[1] == 1.0f);
    CHECK(target.EndingAccess.Type == D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE);
    // EndRenderPass, then EndQuery and EndEvent for the pass's scope.
    before = recordCalls(list);
    list.endRenderPass();
    CHECK(recordCalls(list) - before == 3u);
    CHECK(state.timestamps.open.empty());
    // Orders the second pass's load after the first pass's store. It lowers to nothing on D3D12.
    transitionAll(list, std::array{ color }, Layout::ColorAttachment, Layout::ColorAttachment);
    // The second pass owes the starting values again; its recorded depth bias returns to zero without a native call.
    state.dynamic.depthBias = { 1.0f, 2.0f, 3.0f };
    const std::array again{ ColorAttachment{ .texture = color, .load = LoadOp::Load, .store = StoreOp::DontCare } };
    before = recordCalls(list);
    list.beginRenderPass(passOf(again));
    CHECK(recordCalls(list) - before == 3u);
    CHECK(state.dynamic.stencilReferenceOwed);
    CHECK(state.dynamic.depthBias == std::array<float, 3>{});
    CHECK(state.pass.targets[0].BeginningAccess.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_PRESERVE);
    CHECK(state.pass.targets[0].EndingAccess.Type == D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_DISCARD);
    list.endRenderPass();
    // A pass without a resolve target records no barrier.
    CHECK(nativeBarriers(list) == barriers);
    submitAndWait(device, list, done, 1);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(color);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a pass with a resolve target adds one barrier before and one after, and keeps its parameters alive until EndRenderPass", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture multisample = makeMultisample(device, "test.multisample");
    const Texture resolve = makeColor(device, "test.resolve");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.resolve");
    d3d12::ListState& state = stateOf(list);
    transitionAll(list, std::array{ multisample, resolve }, Layout::Undefined, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = multisample, .load = LoadOp::Clear, .resolve = resolve } };
    uint64_t before = recordCalls(list);
    uint64_t barriers = nativeBarriers(list);
    // BeginEvent, EndQuery, the resolve barrier and BeginRenderPass; the starting values wait for a draw that reads them.
    list.beginRenderPass(passOf(colors));
    CHECK(recordCalls(list) - before == 4u);
    CHECK(nativeBarriers(list) - barriers == 1u);
    REQUIRE(state.pass.resolveCount == 1u);
    const D3D12_TEXTURE_BARRIER& barrier = state.pass.resolveBarriers[0];
    CHECK(barrier.pResource == payloadOf(device, resolve).resource);
    CHECK(barrier.SyncBefore == D3D12_BARRIER_SYNC_RENDER_TARGET);
    CHECK(barrier.SyncAfter == D3D12_BARRIER_SYNC_RESOLVE);
    CHECK(barrier.AccessBefore == D3D12_BARRIER_ACCESS_RENDER_TARGET);
    CHECK(barrier.AccessAfter == D3D12_BARRIER_ACCESS_RESOLVE_DEST);
    CHECK(barrier.LayoutBefore == D3D12_BARRIER_LAYOUT_RENDER_TARGET);
    CHECK(barrier.LayoutAfter == D3D12_BARRIER_LAYOUT_RESOLVE_DEST);
    CHECK(barrier.Subresources.IndexOrFirstMipLevel == 0u);
    CHECK(barrier.Subresources.NumMipLevels == 1u);
    CHECK(barrier.Subresources.FirstArraySlice == 0u);
    CHECK(barrier.Subresources.NumArraySlices == 1u);
    const D3D12_RENDER_PASS_ENDING_ACCESS& ending = state.pass.targets[0].EndingAccess;
    REQUIRE(ending.Type == D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_RESOLVE);
    CHECK(ending.Resolve.pSrcResource == payloadOf(device, multisample).resource);
    CHECK(ending.Resolve.pDstResource == payloadOf(device, resolve).resource);
    CHECK(ending.Resolve.Format == DXGI_FORMAT_R8G8B8A8_UNORM);
    CHECK(ending.Resolve.ResolveMode == D3D12_RESOLVE_MODE_AVERAGE);
    CHECK(ending.Resolve.PreserveResolveSource == TRUE);
    REQUIRE(ending.Resolve.SubresourceCount == 1u);
    // The parameters the native pass points at are the list's own and stay where they are until EndRenderPass.
    const D3D12_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS* parameters = ending.Resolve.pSubresourceParameters;
    CHECK(parameters == &state.pass.resolves[0]);
    CHECK(parameters->SrcSubresource == 0u);
    CHECK(parameters->DstSubresource == 0u);
    CHECK(parameters->DstX == 0u);
    CHECK(parameters->DstY == 0u);
    CHECK(parameters->SrcRect.left == 0);
    CHECK(parameters->SrcRect.top == 0);
    CHECK(parameters->SrcRect.right == static_cast<LONG>(kSize));
    CHECK(parameters->SrcRect.bottom == static_cast<LONG>(kSize));
    before = recordCalls(list);
    barriers = nativeBarriers(list);
    // EndRenderPass, the barrier back, EndQuery and EndEvent.
    list.endRenderPass();
    CHECK(recordCalls(list) - before == 4u);
    CHECK(nativeBarriers(list) - barriers == 1u);
    CHECK(state.pass.targets[0].EndingAccess.Resolve.pSubresourceParameters == parameters);
    CHECK(barrier.SyncBefore == D3D12_BARRIER_SYNC_RESOLVE);
    CHECK(barrier.SyncAfter == D3D12_BARRIER_SYNC_RENDER_TARGET);
    CHECK(barrier.AccessBefore == D3D12_BARRIER_ACCESS_RESOLVE_DEST);
    CHECK(barrier.AccessAfter == D3D12_BARRIER_ACCESS_RENDER_TARGET);
    CHECK(barrier.LayoutBefore == D3D12_BARRIER_LAYOUT_RESOLVE_DEST);
    CHECK(barrier.LayoutAfter == D3D12_BARRIER_LAYOUT_RENDER_TARGET);
    submitAndWait(device, list, done, 1);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(multisample);
    device.destroy(resolve);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a pass whose resolve store is DontCare resolves without preserving the source", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture multisample = makeMultisample(device, "test.multisample");
    const Texture resolve = makeColor(device, "test.resolve");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.resolve");
    const d3d12::ListState& state = stateOf(list);
    transitionAll(list, std::array{ multisample, resolve }, Layout::Undefined, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = multisample, .load = LoadOp::Clear, .store = StoreOp::DontCare, .resolve = resolve } };
    list.beginRenderPass(passOf(colors));
    CHECK(state.pass.targets[0].BeginningAccess.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR);
    const D3D12_RENDER_PASS_ENDING_ACCESS& ending = state.pass.targets[0].EndingAccess;
    CHECK(ending.Type == D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_RESOLVE);
    CHECK(ending.Resolve.PreserveResolveSource == FALSE);
    list.endRenderPass();
    submitAndWait(device, list, done, 1);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(multisample);
    device.destroy(resolve);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a D32Float attachment uses NO_ACCESS for stencil; a D32FloatS8 attachment uses its stencil ops", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture depth = makeTexture(device, Format::D32Float, 1, TextureUsage::DepthStencil, "test.depth");
    const Texture stencil = makeTexture(device, Format::D32FloatS8, 1, TextureUsage::DepthStencil, "test.stencil");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.depth");
    const d3d12::ListState& state = stateOf(list);
    transitionAll(list, std::array{ depth, stencil }, Layout::Undefined, Layout::DepthStencilWrite);
    // A depth-only pass: no render target.
    list.beginRenderPass(passOf({}, DepthAttachment{ .texture = depth, .load = LoadOp::Clear, .clearDepth = 0.375f, .stencilLoad = LoadOp::Clear }));
    CHECK(state.pass.targetCount == 0u);
    REQUIRE(state.pass.hasDepth);
    const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC& plain = state.pass.depth;
    CHECK(plain.cpuDescriptor.ptr == d3d12::targetView(payloadOf(device, depth), 0, 0).ptr);
    CHECK(plain.DepthBeginningAccess.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR);
    CHECK(plain.DepthBeginningAccess.Clear.ClearValue.Format == DXGI_FORMAT_D32_FLOAT);
    CHECK(plain.DepthBeginningAccess.Clear.ClearValue.DepthStencil.Depth == 0.375f);
    CHECK(plain.DepthEndingAccess.Type == D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE);
    // The format has no stencil, so the stencil operations are ignored.
    CHECK(plain.StencilBeginningAccess.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_NO_ACCESS);
    CHECK(plain.StencilEndingAccess.Type == D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_NO_ACCESS);
    list.endRenderPass();
    list.beginRenderPass(passOf(
        {},
        DepthAttachment{ .texture = stencil,
                         .load = LoadOp::Clear,
                         .store = StoreOp::DontCare,
                         .clearDepth = 1.0f,
                         .stencilLoad = LoadOp::Clear,
                         .stencilStore = StoreOp::Store,
                         .clearStencil = 7 }
    ));
    REQUIRE(state.pass.hasDepth);
    const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC& combined = state.pass.depth;
    CHECK(combined.cpuDescriptor.ptr == d3d12::targetView(payloadOf(device, stencil), 0, 0).ptr);
    CHECK(combined.DepthBeginningAccess.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR);
    CHECK(combined.DepthBeginningAccess.Clear.ClearValue.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT);
    CHECK(combined.DepthBeginningAccess.Clear.ClearValue.DepthStencil.Depth == 1.0f);
    CHECK(combined.DepthEndingAccess.Type == D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_DISCARD);
    CHECK(combined.StencilBeginningAccess.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR);
    CHECK(combined.StencilBeginningAccess.Clear.ClearValue.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT);
    CHECK(combined.StencilBeginningAccess.Clear.ClearValue.DepthStencil.Stencil == uint8_t{ 7 });
    CHECK(combined.StencilEndingAccess.Type == D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE);
    list.endRenderPass();
    transitionAll(list, std::array{ stencil }, Layout::DepthStencilWrite, Layout::DepthStencilWrite);
    // Stencil loaded and depth not cleared: preserve both.
    list.beginRenderPass(passOf({}, DepthAttachment{ .texture = stencil, .stencilLoad = LoadOp::Load, .stencilStore = StoreOp::Store }));
    CHECK(state.pass.depth.DepthBeginningAccess.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_PRESERVE);
    CHECK(state.pass.depth.StencilBeginningAccess.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_PRESERVE);
    list.endRenderPass();
    submitAndWait(device, list, done, 1);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(depth);
    device.destroy(stencil);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("encodersOpened counts passes begun", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture color = makeColor(device, "test.color");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.count");
    transitionAll(list, std::array{ color }, Layout::Undefined, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = color, .load = LoadOp::Clear } };
    CHECK(passesBegun(list) == 0u);
    list.beginRenderPass(passOf(colors));
    // The pass counts when it begins.
    CHECK(passesBegun(list) == 1u);
    list.endRenderPass();
    CHECK(passesBegun(list) == 1u);
    transitionAll(list, std::array{ color }, Layout::ColorAttachment, Layout::ColorAttachment);
    list.beginRenderPass(passOf(colors));
    list.endRenderPass();
    CHECK(passesBegun(list) == 2u);
    const Counters before = device.counters();
    submitAndWait(device, list, done, 1);
    // The list's counts fold into the device's at submission.
    CHECK(device.counters().encodersOpened - before.encodersOpened == 2u);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(color);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a resolve target resolved by two consecutive passes and then read raises no GBV message and holds the second clear", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture multisample = makeMultisample(device, "test.multisample");
    const Texture resolve = makeColor(device, "test.resolve");
    const std::array targets{ multisample, resolve };
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.twice");
    transitionAll(list, targets, Layout::Undefined, Layout::ColorAttachment);
    const std::array first{ ColorAttachment{ .texture = multisample, .load = LoadOp::Clear, .clear = { 0.0f, 1.0f, 0.0f, 1.0f }, .resolve = resolve } };
    list.beginRenderPass(passOf(first));
    list.endRenderPass();
    // Each pass's hidden transitions leave the resolve target in ColorAttachment, the layout this barrier names.
    transitionAll(list, targets, Layout::ColorAttachment, Layout::ColorAttachment);
    const std::array second{ ColorAttachment{
        .texture = multisample, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clear = { 1.0f, 0.0f, 0.2f, 0.6f }, .resolve = resolve } };
    list.beginRenderPass(passOf(second));
    list.endRenderPass();
    transitionAll(list, std::array{ resolve }, Layout::ColorAttachment, Layout::CopySrc);
    submitAndWait(device, list, done, 1);
    // Four equal samples average exactly: 0.2 and 0.6 are 51 and 153 out of 255.
    CHECK(
        test::readNativeTexture(DeviceImpl::of(device), payloadOf(device, resolve).resource, 0, D3D12_BARRIER_LAYOUT_COPY_SOURCE) == filled({ 255, 0, 51, 153 })
    );
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(multisample);
    device.destroy(resolve);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a pass description kept into the list's next recording serves an equal pass; a pass on another texture binds its own", "[d3d12]")
{
    constexpr ClearColor kGreen{ 0.0f, 1.0f, 0.0f, 1.0f };
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture first = makeColor(device, "test.first");
    const Texture second = makeColor(device, "test.second");
    const uint32_t framesInFlight = core::coreOf(device).framesInFlight();
    // Each recording is its slot's one list, so the pool hands the same list out again; the frames between leave it alone.
    const d3d12::ListState* kept = nullptr;
    // One pass that clears `texture`, the texture read back after it; `beforePass` and `afterBegin` see the list's state.
    const auto record = [&](Texture texture, Layout from, ClearColor clear, uint64_t value, auto&& beforePass, auto&& afterBegin) {
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.kept");
        d3d12::ListState& state = stateOf(list);
        CHECK((kept == nullptr || kept == &state));
        kept = &state;
        transitionAll(list, std::array{ texture }, from, Layout::ColorAttachment);
        beforePass(state);
        const std::array colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .clear = clear } };
        list.beginRenderPass(passOf(colors));
        afterBegin(state);
        list.endRenderPass();
        transitionAll(list, std::array{ texture }, Layout::ColorAttachment, Layout::CopySrc);
        submitAndWait(device, list, done, value);
        std::vector<std::byte> texels =
            test::readNativeTexture(DeviceImpl::of(device), payloadOf(device, texture).resource, 0, D3D12_BARRIER_LAYOUT_COPY_SOURCE);
        device.endFrame();
        for (uint32_t frame = 1; frame < framesInFlight; ++frame)
        {
            device.beginFrame();
            device.endFrame();
        }
        return texels;
    };
    const auto nothing = [](d3d12::ListState&) {};
    // The first recording describes its pass on the first texture.
    CHECK(record(first, Layout::Undefined, ClearColor{ 1.0f, 0.0f, 0.0f, 1.0f }, 1, nothing, nothing) == filled({ 255, 0, 0, 255 }));
    // The next recording finds that description still reusable, and a pass on the second texture describes its own: the
    // second texture's render-target view and clear value, and the second texture is what the GPU clears.
    const std::vector<std::byte> described = record(
        second,
        Layout::Undefined,
        kGreen,
        2,
        [](d3d12::ListState& state) { CHECK(state.pass.reusable); },
        [&](d3d12::ListState& state) {
            REQUIRE(state.pass.targetCount == 1u);
            CHECK(state.pass.colors[0].texture == second);
            CHECK(state.pass.targets[0].cpuDescriptor.ptr == d3d12::targetView(payloadOf(device, second), 0, 0).ptr);
            CHECK(state.pass.targets[0].BeginningAccess.Clear.ClearValue.Color[1] == 1.0f);
        }
    );
    CHECK(described == filled({ 0, 255, 0, 255 }));
    // A third recording repeats the second's pass, so it begins the kept description without describing it again: a clear
    // value planted in that description after acquisition is the one the GPU clears with.
    const std::vector<std::byte> reused = record(
        second,
        Layout::CopySrc,
        kGreen,
        3,
        [](d3d12::ListState& state) {
            CHECK(state.pass.reusable);
            float* color = state.pass.targets[0].BeginningAccess.Clear.ClearValue.Color;
            color[0] = 0.0f;
            color[1] = 0.0f;
            color[2] = 1.0f;
            color[3] = 1.0f;
        },
        [](d3d12::ListState& state) { CHECK(state.pass.targets[0].BeginningAccess.Clear.ClearValue.Color[2] == 1.0f); }
    );
    CHECK(reused == filled({ 0, 0, 255, 255 }));
    CHECK(messages.count() == 0u);
    device.destroy(first);
    device.destroy(second);
    device.destroy(done);
    destroyDevice(device);
}
