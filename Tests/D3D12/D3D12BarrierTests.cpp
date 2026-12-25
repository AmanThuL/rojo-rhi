//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12BarrierTests.cpp
/// @brief Tests the lowering of barrier batches to D3D12 enhanced barriers: sync, access, layout, ranges and the native call.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "D3D12Common.h"
#include "D3D12Device.h"
#include "D3D12Recording.h"
#include "D3D12Resources.h"
#include "Support/Conformance.h"
#include "Support/D3D12/D3D12Readback.h"
#include "Support/D3D12/D3D12Waits.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    // Copies, the fill kernel and clears through every view kind run in the `Copy` stage of a Graphics list.
    constexpr D3D12_BARRIER_SYNC kGraphicsCopySync = D3D12_BARRIER_SYNC_COPY | D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_RENDER_TARGET |
                                                     D3D12_BARRIER_SYNC_DEPTH_STENCIL | D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW;

    // A Compute list has no render-target or depth-stencil work.
    constexpr D3D12_BARRIER_SYNC kComputeCopySync =
        D3D12_BARRIER_SYNC_COPY | D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW;

    // A side with no access drops the unordered-access clear.
    constexpr D3D12_BARRIER_SYNC kGraphicsCopyNoAccess =
        D3D12_BARRIER_SYNC_COPY | D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_RENDER_TARGET | D3D12_BARRIER_SYNC_DEPTH_STENCIL;

    // The message callback may fill `g_messages` from any thread.
    std::mutex g_messagesMutex;

    std::vector<std::string> g_messages;

    void collectMessage(MessageSeverity severity, std::string_view message, void*)
    {
        if (severity == MessageSeverity::Info)
        {
            return;
        }
        if (severity == MessageSeverity::Error)
        {
            // A debug-layer error aborts the process right after this callback, before the case lists what it collected.
            std::fprintf(stderr, "error: %.*s\n", static_cast<int>(message.size()), message.data());
            std::fflush(stderr);
        }
        const std::lock_guard lock(g_messagesMutex);
        g_messages.emplace_back(message);
    }

    // Collects the library's warnings and errors, the debug layer's included, into `g_messages` (emptied first) while it
    // lives, and removes the callback however the case ends.
    class MessageCollection
    {
      public:
        MessageCollection();
        ~MessageCollection();

        MessageCollection(const MessageCollection&) = delete;

        MessageCollection& operator=(const MessageCollection&) = delete;

        // Also lists the messages for the log.
        size_t count() const;

        // Leaves out the validation tracker's advice, for a case that records redundant barriers to see them lowered.
        size_t countBesidesAdvice() const;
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

    size_t MessageCollection::countBesidesAdvice() const
    {
        const std::lock_guard lock(g_messagesMutex);
        size_t others = 0;
        for (const std::string& message : g_messages)
        {
            if (!message.starts_with("tracker advice:"))
            {
                UNSCOPED_INFO("message: " << message);
                ++others;
            }
        }
        return others;
    }

    Device makeDevice()
    {
        Result<Device> created = createDevice();
        REQUIRE(created.has_value());
        return *created;
    }

    Fence makeFence(Device device, std::string_view label)
    {
        Result<Fence> created = device.createFence(0, label);
        REQUIRE(created.has_value());
        return *created;
    }

    Buffer makeBuffer(Device device, const BufferDesc& desc)
    {
        Result<Buffer> created = device.createBuffer(desc);
        REQUIRE(created.has_value());
        return *created;
    }

    Texture makeTexture(Device device, const TextureDesc& desc, std::span<const TextureData> initial = {})
    {
        Result<Texture> created = device.createTexture(desc, initial);
        REQUIRE(created.has_value());
        return *created;
    }

    Texture makeColor(Device device, TextureUsage usage, std::string_view label)
    {
        return makeTexture(device, { .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = usage, .label = label });
    }

    ID3D12Resource* resourceOf(Device device, Buffer buffer)
    {
        const auto* payload = static_cast<const d3d12::BufferPayload*>(DeviceImpl::of(device).core.pool<Buffer>().native(buffer));
        REQUIRE(payload != nullptr);
        return payload->resource;
    }

    const d3d12::TexturePayload& payloadOf(Device device, Texture texture)
    {
        const auto* payload = static_cast<const d3d12::TexturePayload*>(DeviceImpl::of(device).core.pool<Texture>().native(texture));
        REQUIRE(payload != nullptr);
        REQUIRE(payload->resource != nullptr);
        return *payload;
    }

    // Holds the batch `list` lowered last.
    const d3d12::BarrierScratch& scratchOf(CommandList list)
    {
        return CommandListImpl::of(list).state.barriers;
    }

    // From the batch `list` lowered last; fails the case when it has fewer.
    const D3D12_TEXTURE_BARRIER& loweredTexture(CommandList list, size_t index)
    {
        const d3d12::BarrierScratch& scratch = scratchOf(list);
        REQUIRE(scratch.textures.size() > index);
        return scratch.textures[index];
    }

    uint64_t recordCalls(CommandList list)
    {
        return core::coreOf(list).counts.nativeRecordCalls;
    }

    uint64_t nativeBarriers(CommandList list)
    {
        return core::coreOf(list).counts.nativeBarriers;
    }

    // So two ranges compare and print as arrays.
    std::array<UINT, 6> fieldsOf(const D3D12_BARRIER_SUBRESOURCE_RANGE& range)
    {
        return { range.IndexOrFirstMipLevel, range.NumMipLevels, range.FirstArraySlice, range.NumArraySlices, range.FirstPlane, range.NumPlanes };
    }

    struct Use
    {
        Stage stage = Stage::None;
        Access access = Access::None;
    };

    // The accesses `layout` permits on a list of `type`: a barrier into the layout names them as its destination and a
    // barrier out of it as its source.
    Use useOf(Layout layout, QueueType type)
    {
        const Stage shader = type == QueueType::Graphics ? Stage::FragmentShader | Stage::ComputeShader : Stage::ComputeShader;
        switch (layout)
        {
        case Layout::General: return { Stage::Copy | Stage::ComputeShader, Access::CopyRead | Access::CopyWrite | Access::ShaderRead };
        case Layout::ShaderRead: return { shader, Access::ShaderRead };
        case Layout::ShaderWrite: return { Stage::ComputeShader, Access::ShaderRead | Access::ShaderWrite };
        case Layout::ColorAttachment: return { Stage::ColorAttachment, Access::ColorAttachmentRead | Access::ColorAttachmentWrite };
        case Layout::DepthStencilWrite: return { Stage::DepthStencil, Access::DepthStencilRead | Access::DepthStencilWrite };
        case Layout::DepthStencilRead: return { Stage::FragmentShader, Access::ShaderRead };
        case Layout::CopySrc: return { Stage::Copy, Access::CopyRead };
        case Layout::CopyDst: return { Stage::Copy, Access::CopyWrite };
        default: return {};
        }
    }

    // Waits for the uses `from` permits and holds back those `to` permits; a barrier from `Undefined` waits for nothing.
    TextureBarrier transition(Texture texture, Layout from, Layout to, QueueType type, SubresourceRange range = {})
    {
        const Use before = useOf(from, type);
        const Use after = useOf(to, type);
        return { .texture = texture,
                 .range = range,
                 .srcStage = before.stage,
                 .srcAccess = before.access,
                 .dstStage = after.stage,
                 .dstAccess = after.access,
                 .oldLayout = from,
                 .newLayout = to };
    }

    void submitAndWait(Device device, CommandList list, Fence done, uint64_t value)
    {
        list.end();
        const std::array<FenceValue, 1> signal{ FenceValue{ done, value } };
        device.queue(QueueType::Graphics).submit(std::span(&list, 1), {}, signal);
        REQUIRE(device.wait({ done, value }, test::kCaseWaitNs));
    }

    // One batch, submitted and waited for: the debug layer then checks each barrier's layout before against the layout the
    // subresources are in.
    void leave(Device device, std::span<const TextureBarrier> barriers, Fence done, uint64_t value)
    {
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.leave");
        list.barrier({}, {}, barriers);
        submitAndWait(device, list, done, value);
    }
} // namespace

TEST_CASE("a batch of one global, two buffer and three texture barriers is one native Barrier", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Buffer plain = makeBuffer(device, { .size = 256, .label = "test.plain" });
    const Buffer writable = makeBuffer(device, { .size = 256, .usage = BufferUsage::ShaderWrite, .label = "test.writable" });
    const std::array<Texture, 3> textures = { makeColor(device, TextureUsage::Sampled | TextureUsage::Storage, "test.copied"),
                                              makeColor(device, TextureUsage::Sampled | TextureUsage::Storage, "test.sampled"),
                                              makeColor(device, TextureUsage::Sampled | TextureUsage::Storage, "test.stored") };
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.batch");
    const uint64_t calls = recordCalls(list);
    const std::array<GlobalBarrier, 1> globals = { GlobalBarrier{ Stage::Copy, Access::CopyWrite, Stage::ComputeShader, Access::ShaderRead } };
    const std::array<BufferBarrier, 2> buffers = {
        BufferBarrier{
            .buffer = plain, .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::ComputeShader, .dstAccess = Access::ShaderRead },
        BufferBarrier{ .buffer = writable,
                       .offset = 64,
                       .size = 128,
                       .srcStage = Stage::ComputeShader,
                       .srcAccess = Access::ShaderWrite,
                       .dstStage = Stage::Copy,
                       .dstAccess = Access::CopyRead },
    };
    const std::array<TextureBarrier, 3> entering = { transition(textures[0], Layout::Undefined, Layout::CopyDst, QueueType::Graphics),
                                                     transition(textures[1], Layout::Undefined, Layout::ShaderRead, QueueType::Graphics),
                                                     transition(textures[2], Layout::Undefined, Layout::ShaderWrite, QueueType::Graphics) };
    list.barrier(globals, buffers, entering);
    CHECK(recordCalls(list) - calls == 1u);
    CHECK(nativeBarriers(list) == 1u);
    const d3d12::BarrierScratch& scratch = scratchOf(list);
    REQUIRE(scratch.globals.size() == 1u);
    REQUIRE(scratch.buffers.size() == 2u);
    REQUIRE(scratch.textures.size() == 3u);
    CHECK(scratch.buffers[0].pResource == resourceOf(device, plain));
    CHECK(scratch.buffers[1].pResource == resourceOf(device, writable));
    // The range of the second buffer barrier is widened to the whole buffer.
    CHECK(scratch.buffers[1].Offset == 0u);
    CHECK(scratch.buffers[1].Size == UINT64_MAX);
    for (size_t i = 0; i < textures.size(); ++i)
    {
        CHECK(scratch.textures[i].pResource == payloadOf(device, textures[i]).resource);
        CHECK(scratch.textures[i].LayoutAfter == d3d12::layoutOf(entering[i].newLayout));
    }
    submitAndWait(device, list, done, 1);
    const std::array<TextureBarrier, 3> leaving = { transition(textures[0], Layout::CopyDst, Layout::CopySrc, QueueType::Graphics),
                                                    transition(textures[1], Layout::ShaderRead, Layout::CopySrc, QueueType::Graphics),
                                                    transition(textures[2], Layout::ShaderWrite, Layout::CopySrc, QueueType::Graphics) };
    leave(device, leaving, done, 2);
    device.endFrame();
    CHECK(messages.count() == 0u);
    for (const Texture texture : textures)
    {
        device.destroy(texture);
    }
    device.destroy(plain);
    device.destroy(writable);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("an empty batch records nothing", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.empty");
    const uint64_t calls = recordCalls(list);
    list.barrier({}, {}, {});
    CHECK(recordCalls(list) == calls);
    CHECK(nativeBarriers(list) == 0u);
    submitAndWait(device, list, done, 1);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a texture barrier that keeps ColorAttachment with only render-target access and scope lowers to nothing, alone or batched", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture target = makeColor(device, TextureUsage::RenderTarget, "test.target");
    const Texture sampled = makeColor(device, TextureUsage::Sampled | TextureUsage::Storage, "test.sampled");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.elided");
    // The native calls and the Barrier calls `record` adds.
    using Sent = std::array<uint64_t, 2>;
    constexpr Sent kNothing{ 0, 0 };
    constexpr Sent kOneBarrier{ 1, 1 };
    const auto sent = [&](auto&& record) {
        const uint64_t calls = recordCalls(list);
        const uint64_t barriers = nativeBarriers(list);
        record();
        return Sent{ recordCalls(list) - calls, nativeBarriers(list) - barriers };
    };
    // A discard from Undefined is a real transition, however its sides read.
    const TextureBarrier discard{ .texture = target,
                                  .srcStage = Stage::ColorAttachment,
                                  .dstStage = Stage::ColorAttachment,
                                  .dstAccess = Access::ColorAttachmentRead | Access::ColorAttachmentWrite,
                                  .oldLayout = Layout::Undefined,
                                  .newLayout = Layout::ColorAttachment };
    CHECK(sent([&] { list.barrier({}, {}, std::array{ discard }); }) == kOneBarrier);
    CHECK(loweredTexture(list, 0).Flags == D3D12_TEXTURE_BARRIER_FLAG_DISCARD);

    const TextureBarrier keep{ .texture = target,
                               .srcStage = Stage::ColorAttachment,
                               .srcAccess = Access::ColorAttachmentWrite,
                               .dstStage = Stage::ColorAttachment,
                               .dstAccess = Access::ColorAttachmentWrite,
                               .oldLayout = Layout::ColorAttachment,
                               .newLayout = Layout::ColorAttachment };
    CHECK(sent([&] { list.barrier({}, {}, std::array{ keep }); }) == kNothing);
    CHECK(scratchOf(list).textures.empty());
    CHECK(scratchOf(list).globals.empty());
    // A repeat sends the kept lowering, which is empty.
    CHECK(sent([&] { list.barrier({}, {}, std::array{ keep }); }) == kNothing);
    // A color-attachment read lowers to the same render-target access, as the barrier between C8's passes does.
    TextureBarrier readWrite = keep;
    readWrite.dstAccess = Access::ColorAttachmentRead | Access::ColorAttachmentWrite;
    CHECK(sent([&] { list.barrier({}, {}, std::array{ readWrite }); }) == kNothing);
    // Elided on purpose: an execution-only barrier in the color stage lowers to the same record as one naming its writes,
    // since the layout's render-target access fills both sides, and the queue orders render-target work without one.
    TextureBarrier executionOnly = keep;
    executionOnly.srcAccess = Access::None;
    executionOnly.dstAccess = Access::None;
    CHECK(sent([&] { list.barrier({}, {}, std::array{ executionOnly }); }) == kNothing);

    // Batched with another barrier, the batch sends one Barrier holding only the other record.
    const std::array<GlobalBarrier, 1> globals = { GlobalBarrier{ Stage::Copy, Access::CopyWrite, Stage::ComputeShader, Access::ShaderRead } };
    CHECK(sent([&] { list.barrier(globals, {}, std::array{ keep }); }) == kOneBarrier);
    CHECK(scratchOf(list).globals.size() == 1u);
    CHECK(scratchOf(list).textures.empty());
    const std::array<TextureBarrier, 2> batch = { keep, transition(sampled, Layout::Undefined, Layout::ShaderRead, QueueType::Graphics) };
    CHECK(sent([&] { list.barrier({}, {}, batch); }) == kOneBarrier);
    REQUIRE(scratchOf(list).textures.size() == 1u);
    CHECK(scratchOf(list).textures[0].pResource == payloadOf(device, sampled).resource);

    // A source in every scope names more than render-target sync, so the barrier is sent.
    TextureBarrier fromAll = keep;
    fromAll.srcStage = Stage::All;
    CHECK(sent([&] { list.barrier({}, {}, std::array{ fromAll }); }) == kOneBarrier);
    CHECK(loweredTexture(list, 0).SyncBefore == D3D12_BARRIER_SYNC_ALL);
    const std::array<TextureBarrier, 1> toCopy = { transition(target, Layout::ColorAttachment, Layout::CopySrc, QueueType::Graphics) };
    CHECK(sent([&] { list.barrier({}, {}, toCopy); }) == kOneBarrier);
    submitAndWait(device, list, done, 1);
    device.endFrame();
    CHECK(messages.countBesidesAdvice() == 0u);
    device.destroy(target);
    device.destroy(sampled);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("the stage table lowers each Stage as chapter 09 says on a Graphics list", "[d3d12]")
{
    constexpr QueueType kGraphics = QueueType::Graphics;
    CHECK(d3d12::syncOf(Stage::None, kGraphics) == D3D12_BARRIER_SYNC_NONE);
    CHECK(d3d12::syncOf(Stage::IndirectArgs, kGraphics) == D3D12_BARRIER_SYNC_EXECUTE_INDIRECT);
    CHECK(d3d12::syncOf(Stage::IndexInput, kGraphics) == D3D12_BARRIER_SYNC_INDEX_INPUT);
    CHECK(d3d12::syncOf(Stage::VertexShader, kGraphics) == D3D12_BARRIER_SYNC_VERTEX_SHADING);
    CHECK(d3d12::syncOf(Stage::TaskShader, kGraphics) == D3D12_BARRIER_SYNC_VERTEX_SHADING);
    CHECK(d3d12::syncOf(Stage::MeshShader, kGraphics) == D3D12_BARRIER_SYNC_VERTEX_SHADING);
    CHECK(d3d12::syncOf(Stage::FragmentShader, kGraphics) == D3D12_BARRIER_SYNC_PIXEL_SHADING);
    CHECK(d3d12::syncOf(Stage::ComputeShader, kGraphics) == D3D12_BARRIER_SYNC_COMPUTE_SHADING);
    CHECK(d3d12::syncOf(Stage::ColorAttachment, kGraphics) == D3D12_BARRIER_SYNC_RENDER_TARGET);
    CHECK(d3d12::syncOf(Stage::DepthStencil, kGraphics) == D3D12_BARRIER_SYNC_DEPTH_STENCIL);
    CHECK(d3d12::syncOf(Stage::Copy, kGraphics) == kGraphicsCopySync);
    CHECK(d3d12::syncOf(Stage::Resolve, kGraphics) == (D3D12_BARRIER_SYNC_RENDER_TARGET | D3D12_BARRIER_SYNC_RESOLVE));
    CHECK(d3d12::syncOf(Stage::AllGraphics, kGraphics) == (D3D12_BARRIER_SYNC_DRAW | D3D12_BARRIER_SYNC_EXECUTE_INDIRECT | D3D12_BARRIER_SYNC_RESOLVE));
    CHECK(d3d12::syncOf(Stage::All, kGraphics) == D3D12_BARRIER_SYNC_ALL);
    // A combination lowers to the union of its bits' rows.
    CHECK(d3d12::syncOf(Stage::FragmentShader | Stage::ComputeShader, kGraphics) == (D3D12_BARRIER_SYNC_PIXEL_SHADING | D3D12_BARRIER_SYNC_COMPUTE_SHADING));
    CHECK(
        d3d12::syncOf(Stage::AllGraphics | Stage::ComputeShader, kGraphics) ==
        (D3D12_BARRIER_SYNC_DRAW | D3D12_BARRIER_SYNC_EXECUTE_INDIRECT | D3D12_BARRIER_SYNC_RESOLVE | D3D12_BARRIER_SYNC_COMPUTE_SHADING)
    );
    CHECK(d3d12::copyStageSync(kGraphics) == kGraphicsCopySync);
}

TEST_CASE("Copy drops render-target and depth-stencil sync on a Compute list and is SYNC_COPY alone on a Copy list", "[d3d12]")
{
    CHECK(d3d12::syncOf(Stage::Copy, QueueType::Compute) == kComputeCopySync);
    CHECK(d3d12::copyStageSync(QueueType::Compute) == kComputeCopySync);
    CHECK(d3d12::syncOf(Stage::Copy, QueueType::Copy) == D3D12_BARRIER_SYNC_COPY);
    CHECK(d3d12::copyStageSync(QueueType::Copy) == D3D12_BARRIER_SYNC_COPY);
    // The other stages a Compute or Copy list may name lower as on a Graphics list.
    CHECK(
        d3d12::syncOf(Stage::IndirectArgs | Stage::ComputeShader, QueueType::Compute) ==
        (D3D12_BARRIER_SYNC_EXECUTE_INDIRECT | D3D12_BARRIER_SYNC_COMPUTE_SHADING)
    );
    CHECK(d3d12::syncOf(Stage::All, QueueType::Compute) == D3D12_BARRIER_SYNC_ALL);
    CHECK(d3d12::syncOf(Stage::All, QueueType::Copy) == D3D12_BARRIER_SYNC_ALL);
    CHECK(d3d12::syncOf(Stage::None, QueueType::Copy) == D3D12_BARRIER_SYNC_NONE);
}

TEST_CASE("CopyWrite adds unordered access only on global barriers and ShaderWrite buffers", "[d3d12]")
{
    using d3d12::AccessTarget;
    constexpr D3D12_BARRIER_ACCESS kFill = D3D12_BARRIER_ACCESS_COPY_DEST | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
    CHECK(d3d12::accessOf(Access::CopyWrite, AccessTarget::Global, Layout::Undefined) == kFill);
    CHECK(d3d12::accessOf(Access::CopyWrite, AccessTarget::WritableBuffer, Layout::Undefined) == kFill);
    CHECK(d3d12::accessOf(Access::CopyWrite, AccessTarget::Buffer, Layout::Undefined) == D3D12_BARRIER_ACCESS_COPY_DEST);
    CHECK(d3d12::accessOf(Access::CopyWrite, AccessTarget::Texture, Layout::CopyDst) == D3D12_BARRIER_ACCESS_COPY_DEST);
    CHECK(d3d12::accessOf(Access::CopyWrite, AccessTarget::Texture, Layout::General) == D3D12_BARRIER_ACCESS_COPY_DEST);
    CHECK(d3d12::accessOf(Access::None, AccessTarget::Global, Layout::Undefined) == D3D12_BARRIER_ACCESS_NO_ACCESS);
    CHECK(d3d12::accessOf(Access::IndirectArgs, AccessTarget::Buffer, Layout::Undefined) == D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT);
    CHECK(d3d12::accessOf(Access::IndexRead, AccessTarget::Buffer, Layout::Undefined) == D3D12_BARRIER_ACCESS_INDEX_BUFFER);
    CHECK(d3d12::accessOf(Access::ShaderWrite, AccessTarget::WritableBuffer, Layout::Undefined) == D3D12_BARRIER_ACCESS_UNORDERED_ACCESS);
    CHECK(d3d12::accessOf(Access::CopyRead, AccessTarget::Global, Layout::Undefined) == D3D12_BARRIER_ACCESS_COPY_SOURCE);
    CHECK(
        d3d12::accessOf(Access::ColorAttachmentRead | Access::ColorAttachmentWrite, AccessTarget::Texture, Layout::ColorAttachment) ==
        D3D12_BARRIER_ACCESS_RENDER_TARGET
    );
    CHECK(
        d3d12::accessOf(Access::DepthStencilRead | Access::DepthStencilWrite, AccessTarget::Texture, Layout::DepthStencilWrite) ==
        (D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE)
    );
    // A resolve target is a ColorAttachment texture, which admits render-target access alone.
    CHECK(d3d12::accessOf(Access::Resolve, AccessTarget::Texture, Layout::ColorAttachment) == D3D12_BARRIER_ACCESS_RENDER_TARGET);

    // Recorded on a Graphics list and on a Copy list, where no fill runs.
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Fence copied = makeFence(device, "test.copied");
    const std::array<Buffer, 2> graphicsBuffers = { makeBuffer(device, { .size = 256, .usage = BufferUsage::ShaderWrite, .label = "test.writable" }),
                                                    makeBuffer(device, { .size = 256, .label = "test.plain" }) };
    const std::array<Buffer, 2> copyBuffers = { makeBuffer(device, { .size = 256, .usage = BufferUsage::ShaderWrite, .label = "test.copyWritable" }),
                                                makeBuffer(device, { .size = 256, .label = "test.copyPlain" }) };
    const std::array<GlobalBarrier, 1> globals = { GlobalBarrier{ Stage::Copy, Access::CopyWrite, Stage::Copy, Access::CopyRead } };
    auto buffersFor = [](const std::array<Buffer, 2>& targets) {
        std::array<BufferBarrier, 2> barriers = {};
        for (size_t i = 0; i < targets.size(); ++i)
        {
            barriers[i] = {
                .buffer = targets[i], .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyRead
            };
        }
        return barriers;
    };
    device.beginFrame();
    CommandList graphics = device.acquireCommandList(QueueType::Graphics, "test.graphics");
    graphics.barrier(globals, buffersFor(graphicsBuffers), {});
    {
        const d3d12::BarrierScratch& scratch = scratchOf(graphics);
        REQUIRE(scratch.globals.size() == 1u);
        REQUIRE(scratch.buffers.size() == 2u);
        CHECK(scratch.globals[0].AccessBefore == kFill);
        CHECK(scratch.globals[0].AccessAfter == D3D12_BARRIER_ACCESS_COPY_SOURCE);
        CHECK(scratch.buffers[0].AccessBefore == kFill);
        CHECK(scratch.buffers[1].AccessBefore == D3D12_BARRIER_ACCESS_COPY_DEST);
    }
    submitAndWait(device, graphics, done, 1);
    CommandList copy = device.acquireCommandList(QueueType::Copy, "test.copy");
    copy.barrier(globals, buffersFor(copyBuffers), {});
    {
        const d3d12::BarrierScratch& scratch = scratchOf(copy);
        REQUIRE(scratch.globals.size() == 1u);
        REQUIRE(scratch.buffers.size() == 2u);
        CHECK(scratch.globals[0].SyncBefore == D3D12_BARRIER_SYNC_COPY);
        CHECK(scratch.globals[0].AccessBefore == D3D12_BARRIER_ACCESS_COPY_DEST);
        CHECK(scratch.buffers[0].AccessBefore == D3D12_BARRIER_ACCESS_COPY_DEST);
        CHECK(scratch.buffers[1].AccessBefore == D3D12_BARRIER_ACCESS_COPY_DEST);
    }
    copy.end();
    const std::array<FenceValue, 1> signal{ FenceValue{ copied, 1 } };
    device.queue(QueueType::Copy).submit(std::span(&copy, 1), {}, signal);
    device.queue(QueueType::Graphics).submit({}, signal, {});
    device.endFrame();
    REQUIRE(device.wait({ copied, 1 }, UINT64_MAX));
    CHECK(messages.count() == 0u);
    for (const Buffer buffer : graphicsBuffers)
    {
        device.destroy(buffer);
    }
    for (const Buffer buffer : copyBuffers)
    {
        device.destroy(buffer);
    }
    device.destroy(copied);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("ShaderRead of a texture in ShaderWrite is unordered access", "[d3d12]")
{
    using d3d12::AccessTarget;
    CHECK(d3d12::accessOf(Access::ShaderRead, AccessTarget::Texture, Layout::ShaderWrite) == D3D12_BARRIER_ACCESS_UNORDERED_ACCESS);
    CHECK(d3d12::accessOf(Access::ShaderRead | Access::ShaderWrite, AccessTarget::Texture, Layout::ShaderWrite) == D3D12_BARRIER_ACCESS_UNORDERED_ACCESS);
    CHECK(d3d12::accessOf(Access::ShaderRead, AccessTarget::Texture, Layout::ShaderRead) == D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
    CHECK(d3d12::accessOf(Access::ShaderRead, AccessTarget::Texture, Layout::General) == D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
    CHECK(d3d12::accessOf(Access::ShaderRead, AccessTarget::Texture, Layout::DepthStencilRead) == D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
    // No shader read goes through a constant-buffer view, so a global or buffer side names the shader resource alone.
    constexpr D3D12_BARRIER_ACCESS kRead = D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
    CHECK(d3d12::accessOf(Access::ShaderRead, AccessTarget::Global, Layout::Undefined) == kRead);
    CHECK(d3d12::accessOf(Access::ShaderRead, AccessTarget::Buffer, Layout::Undefined) == kRead);
    CHECK(d3d12::accessOf(Access::ShaderRead, AccessTarget::WritableBuffer, Layout::Undefined) == kRead);

    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture texture = makeColor(device, TextureUsage::Sampled | TextureUsage::Storage, "test.stored");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.storage");
    const std::array<TextureBarrier, 1> into = { transition(texture, Layout::Undefined, Layout::ShaderWrite, QueueType::Graphics) };
    list.barrier({}, {}, into);
    CHECK(loweredTexture(list, 0).AccessAfter == D3D12_BARRIER_ACCESS_UNORDERED_ACCESS);
    const std::array<TextureBarrier, 1> out = { transition(texture, Layout::ShaderWrite, Layout::ShaderRead, QueueType::Graphics) };
    list.barrier({}, {}, out);
    CHECK(loweredTexture(list, 0).AccessBefore == D3D12_BARRIER_ACCESS_UNORDERED_ACCESS);
    CHECK(loweredTexture(list, 0).AccessAfter == D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
    submitAndWait(device, list, done, 1);
    // The native readback starts from the layout the walk claims to end in.
    CHECK(test::readNativeTexture(DeviceImpl::of(device), payloadOf(device, texture).resource, 0, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE).size() == 4u * 4u * 4u);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(texture);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a texture walks Undefined, CopyDst, CopySrc, ShaderRead, ShaderWrite, General and back on a Graphics list", "[d3d12]")
{
    constexpr std::array<Layout, 10> kWalk = { Layout::Undefined, Layout::CopyDst,     Layout::CopySrc,    Layout::ShaderRead, Layout::ShaderWrite,
                                               Layout::General,   Layout::ShaderWrite, Layout::ShaderRead, Layout::CopySrc,    Layout::CopyDst };
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture texture = makeColor(device, TextureUsage::Sampled | TextureUsage::Storage, "test.walker");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.walk");
    const uint64_t calls = recordCalls(list);
    // Back-to-back batches, the first the list's first command and the last its last.
    for (size_t i = 1; i < kWalk.size(); ++i)
    {
        INFO("from layout " << static_cast<int>(kWalk[i - 1]) << " to " << static_cast<int>(kWalk[i]));
        const std::array<TextureBarrier, 1> step = { transition(texture, kWalk[i - 1], kWalk[i], QueueType::Graphics) };
        list.barrier({}, {}, step);
        const D3D12_TEXTURE_BARRIER& lowered = loweredTexture(list, 0);
        CHECK(lowered.LayoutBefore == d3d12::layoutOf(kWalk[i - 1]));
        CHECK(lowered.LayoutAfter == d3d12::layoutOf(kWalk[i]));
        CHECK(lowered.Flags == (i == 1 ? D3D12_TEXTURE_BARRIER_FLAG_DISCARD : D3D12_TEXTURE_BARRIER_FLAG_NONE));
    }
    CHECK(recordCalls(list) - calls == kWalk.size() - 1);
    CHECK(nativeBarriers(list) == kWalk.size() - 1);
    submitAndWait(device, list, done, 1);
    CHECK(test::readNativeTexture(DeviceImpl::of(device), payloadOf(device, texture).resource, 0, D3D12_BARRIER_LAYOUT_COPY_DEST).size() == 4u * 4u * 4u);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(texture);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a render target walks ColorAttachment and CopyDst, a depth texture DepthStencilWrite and DepthStencilRead", "[d3d12]")
{
    constexpr std::array<Layout, 5> kColorWalk = { Layout::Undefined, Layout::ColorAttachment, Layout::CopyDst, Layout::ColorAttachment, Layout::CopyDst };
    constexpr std::array<Layout, 5> kDepthWalk = {
        Layout::Undefined, Layout::DepthStencilWrite, Layout::DepthStencilRead, Layout::DepthStencilWrite, Layout::DepthStencilRead
    };
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture color = makeColor(device, TextureUsage::RenderTarget, "test.color");
    const Texture depth = makeTexture(
        device, { .format = Format::D32Float, .extent = { 4, 4, 1 }, .usage = TextureUsage::DepthStencil | TextureUsage::Sampled, .label = "test.depth" }
    );
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.targets");
    for (size_t i = 1; i < kColorWalk.size(); ++i)
    {
        INFO("color step " << i);
        const std::array<TextureBarrier, 2> step = { transition(color, kColorWalk[i - 1], kColorWalk[i], QueueType::Graphics),
                                                     transition(depth, kDepthWalk[i - 1], kDepthWalk[i], QueueType::Graphics) };
        list.barrier({}, {}, step);
        CHECK(loweredTexture(list, 0).LayoutAfter == d3d12::layoutOf(kColorWalk[i]));
        CHECK(loweredTexture(list, 1).LayoutAfter == d3d12::layoutOf(kDepthWalk[i]));
        CHECK(loweredTexture(list, 1).Subresources.NumPlanes == 1u);
    }
    // DepthStencilRead permits sampling, which the generic shader-resource layout serves.
    CHECK(loweredTexture(list, 1).LayoutAfter == D3D12_BARRIER_LAYOUT_SHADER_RESOURCE);
    CHECK(loweredTexture(list, 1).AccessAfter == D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
    CHECK(loweredTexture(list, 1).SyncAfter == D3D12_BARRIER_SYNC_PIXEL_SHADING);
    submitAndWait(device, list, done, 1);
    CHECK(test::readNativeTexture(DeviceImpl::of(device), payloadOf(device, color).resource, 0, D3D12_BARRIER_LAYOUT_COPY_DEST).size() == 4u * 4u * 4u);
    const std::array<TextureBarrier, 1> leaving = { transition(depth, Layout::DepthStencilRead, Layout::DepthStencilWrite, QueueType::Graphics) };
    leave(device, leaving, done, 2);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(color);
    device.destroy(depth);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a D32FloatS8 texture's barriers cover both planes", "[d3d12]")
{
    constexpr std::array<Layout, 4> kWalk = { Layout::Undefined, Layout::DepthStencilWrite, Layout::DepthStencilRead, Layout::CopyDst };
    Device device = makeDevice();
    const FormatCapabilities caps = device.formatCapabilities(Format::D32FloatS8);
    REQUIRE(caps.depthAttachment);
    REQUIRE(caps.sampled);
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture texture = makeTexture(
        device,
        { .format = Format::D32FloatS8, .extent = { 4, 4, 1 }, .mips = 2, .usage = TextureUsage::DepthStencil | TextureUsage::Sampled, .label = "test.stencil" }
    );
    const Texture depth = makeTexture(
        device, { .format = Format::D32Float, .extent = { 4, 4, 1 }, .usage = TextureUsage::DepthStencil | TextureUsage::Sampled, .label = "test.depth" }
    );
    CHECK(fieldsOf(d3d12::rangeOf(payloadOf(device, texture), {})) == std::array<UINT, 6>{ 0, 2, 0, 1, 0, 2 });
    CHECK(fieldsOf(d3d12::rangeOf(payloadOf(device, texture), { .baseMip = 1 })) == std::array<UINT, 6>{ 1, 1, 0, 1, 0, 2 });
    CHECK(fieldsOf(d3d12::rangeOf(payloadOf(device, depth), {})) == std::array<UINT, 6>{ 0, 1, 0, 1, 0, 1 });
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.planes");
    for (size_t i = 1; i < kWalk.size(); ++i)
    {
        INFO("step " << i);
        const std::array<TextureBarrier, 1> step = { transition(texture, kWalk[i - 1], kWalk[i], QueueType::Graphics) };
        list.barrier({}, {}, step);
        CHECK(loweredTexture(list, 0).Subresources.FirstPlane == 0u);
        CHECK(loweredTexture(list, 0).Subresources.NumPlanes == 2u);
    }
    submitAndWait(device, list, done, 1);
    // A later barrier out of CopyDst on both planes: the stencil plane is in that layout too.
    const std::array<TextureBarrier, 1> leaving = { transition(texture, Layout::CopyDst, Layout::DepthStencilWrite, QueueType::Graphics) };
    leave(device, leaving, done, 2);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(texture);
    device.destroy(depth);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a Compute list records every stage and layout VU-rojo-sync-0001 and 0007 allow", "[d3d12]")
{
    constexpr std::array<Layout, 6> kWalk = { Layout::Undefined, Layout::CopyDst, Layout::CopySrc, Layout::ShaderRead, Layout::ShaderWrite, Layout::General };
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Fence computed = makeFence(device, "test.computed");
    const Texture texture = makeColor(device, TextureUsage::Sampled | TextureUsage::Storage, "test.walker");
    const Buffer args = makeBuffer(device, { .size = 256, .usage = BufferUsage::IndirectArgs | BufferUsage::ShaderWrite, .label = "test.args" });
    const Buffer writable = makeBuffer(device, { .size = 256, .usage = BufferUsage::ShaderWrite, .label = "test.writable" });
    const std::array<GlobalBarrier, 4> globals = {
        GlobalBarrier{ Stage::Copy, Access::CopyWrite, Stage::IndirectArgs, Access::IndirectArgs },
        GlobalBarrier{ Stage::ComputeShader, Access::ShaderWrite, Stage::Copy, Access::CopyRead },
        GlobalBarrier{ Stage::All, Access::ShaderWrite, Stage::All, Access::ShaderRead },
        GlobalBarrier{ Stage::IndirectArgs | Stage::ComputeShader, Access::None, Stage::Copy, Access::None },
    };
    const std::array<BufferBarrier, 2> buffers = {
        BufferBarrier{
            .buffer = args, .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::IndirectArgs, .dstAccess = Access::IndirectArgs },
        BufferBarrier{
            .buffer = writable, .srcStage = Stage::ComputeShader, .srcAccess = Access::ShaderWrite, .dstStage = Stage::All, .dstAccess = Access::CopyRead },
    };
    device.beginFrame();
    CommandList compute = device.acquireCommandList(QueueType::Compute, "test.compute");
    compute.barrier(globals, buffers, {});
    {
        const d3d12::BarrierScratch& scratch = scratchOf(compute);
        REQUIRE(scratch.globals.size() == 4u);
        REQUIRE(scratch.buffers.size() == 2u);
        CHECK(scratch.globals[0].SyncBefore == kComputeCopySync);
        CHECK(scratch.globals[0].AccessBefore == (D3D12_BARRIER_ACCESS_COPY_DEST | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS));
        CHECK(scratch.globals[0].SyncAfter == D3D12_BARRIER_SYNC_EXECUTE_INDIRECT);
        CHECK(scratch.globals[0].AccessAfter == D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT);
        CHECK(scratch.globals[2].SyncBefore == D3D12_BARRIER_SYNC_ALL);
        CHECK(scratch.globals[3].AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS);
        CHECK(scratch.globals[3].AccessAfter == D3D12_BARRIER_ACCESS_NO_ACCESS);
        CHECK(scratch.buffers[0].AccessBefore == (D3D12_BARRIER_ACCESS_COPY_DEST | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS));
        CHECK(scratch.buffers[1].SyncAfter == D3D12_BARRIER_SYNC_ALL);
    }
    for (size_t i = 1; i < kWalk.size(); ++i)
    {
        INFO("step " << i);
        const std::array<TextureBarrier, 1> step = { transition(texture, kWalk[i - 1], kWalk[i], QueueType::Compute) };
        compute.barrier({}, {}, step);
        CHECK(loweredTexture(compute, 0).LayoutAfter == d3d12::layoutOf(kWalk[i]));
    }
    compute.end();
    const std::array<FenceValue, 1> signal{ FenceValue{ computed, 1 } };
    device.queue(QueueType::Compute).submit(std::span(&compute, 1), {}, signal);
    // The graphics queue joins the compute work, then takes the texture out of General, the layout of the handoff.
    CommandList graphics = device.acquireCommandList(QueueType::Graphics, "test.graphics");
    const std::array<TextureBarrier, 1> leaving = { transition(texture, Layout::General, Layout::CopySrc, QueueType::Graphics) };
    graphics.barrier({}, {}, leaving);
    graphics.end();
    const std::array<FenceValue, 1> doneSignal{ FenceValue{ done, 1 } };
    device.queue(QueueType::Graphics).submit(std::span(&graphics, 1), signal, doneSignal);
    REQUIRE(device.wait({ done, 1 }, UINT64_MAX));
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(texture);
    device.destroy(args);
    device.destroy(writable);
    device.destroy(computed);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a Copy list records Copy and All on General textures and on buffers", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Fence copied = makeFence(device, "test.copied");
    const std::array<Texture, 2> textures = { makeColor(device, TextureUsage::Sampled, "test.first"), makeColor(device, TextureUsage::Sampled, "test.second") };
    const Buffer plain = makeBuffer(device, { .size = 256, .label = "test.plain" });
    const Buffer writable = makeBuffer(device, { .size = 256, .usage = BufferUsage::ShaderWrite, .label = "test.writable" });
    device.beginFrame();
    // A Copy list uses textures in General only, so the graphics queue moves them there first.
    CommandList setup = device.acquireCommandList(QueueType::Graphics, "test.setup");
    const std::array<TextureBarrier, 2> entering = { transition(textures[0], Layout::Undefined, Layout::General, QueueType::Graphics),
                                                     transition(textures[1], Layout::Undefined, Layout::General, QueueType::Graphics) };
    setup.barrier({}, {}, entering);
    submitAndWait(device, setup, done, 1);
    CommandList copy = device.acquireCommandList(QueueType::Copy, "test.copy");
    const std::array<GlobalBarrier, 1> globals = { GlobalBarrier{ Stage::Copy, Access::CopyWrite, Stage::All, Access::CopyRead } };
    const std::array<BufferBarrier, 2> buffers = {
        BufferBarrier{ .buffer = plain, .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyRead },
        BufferBarrier{ .buffer = writable, .srcStage = Stage::All, .srcAccess = Access::CopyRead, .dstStage = Stage::All, .dstAccess = Access::CopyWrite },
    };
    const std::array<TextureBarrier, 2> general = {
        TextureBarrier{ .texture = textures[0],
                        .srcStage = Stage::Copy,
                        .srcAccess = Access::CopyWrite,
                        .dstStage = Stage::Copy,
                        .dstAccess = Access::CopyRead,
                        .oldLayout = Layout::General,
                        .newLayout = Layout::General },
        TextureBarrier{ .texture = textures[1],
                        .srcStage = Stage::All,
                        .srcAccess = Access::CopyRead,
                        .dstStage = Stage::All,
                        .dstAccess = Access::CopyWrite,
                        .oldLayout = Layout::General,
                        .newLayout = Layout::General },
    };
    copy.barrier(globals, buffers, general);
    {
        const d3d12::BarrierScratch& scratch = scratchOf(copy);
        // A copy queue takes no layout barrier, so each texture barrier joins the global group.
        REQUIRE(scratch.globals.size() == 3u);
        REQUIRE(scratch.buffers.size() == 2u);
        CHECK(scratch.textures.empty());
        CHECK(scratch.globals[0].SyncBefore == D3D12_BARRIER_SYNC_COPY);
        CHECK(scratch.globals[0].SyncAfter == D3D12_BARRIER_SYNC_ALL);
        CHECK(scratch.globals[0].AccessBefore == D3D12_BARRIER_ACCESS_COPY_DEST);
        CHECK(scratch.buffers[1].AccessAfter == D3D12_BARRIER_ACCESS_COPY_DEST);
        CHECK(scratch.globals[1].SyncBefore == D3D12_BARRIER_SYNC_COPY);
        CHECK(scratch.globals[1].AccessBefore == D3D12_BARRIER_ACCESS_COPY_DEST);
        CHECK(scratch.globals[1].AccessAfter == D3D12_BARRIER_ACCESS_COPY_SOURCE);
        CHECK(scratch.globals[2].SyncBefore == D3D12_BARRIER_SYNC_ALL);
        CHECK(scratch.globals[2].AccessBefore == D3D12_BARRIER_ACCESS_COPY_SOURCE);
        CHECK(scratch.globals[2].AccessAfter == D3D12_BARRIER_ACCESS_COPY_DEST);
    }
    copy.end();
    const std::array<FenceValue, 1> setupDone{ FenceValue{ done, 1 } };
    const std::array<FenceValue, 1> signal{ FenceValue{ copied, 1 } };
    device.queue(QueueType::Copy).submit(std::span(&copy, 1), setupDone, signal);
    CommandList graphics = device.acquireCommandList(QueueType::Graphics, "test.graphics");
    const std::array<TextureBarrier, 2> leaving = { transition(textures[0], Layout::General, Layout::CopySrc, QueueType::Graphics),
                                                    transition(textures[1], Layout::General, Layout::CopySrc, QueueType::Graphics) };
    graphics.barrier({}, {}, leaving);
    graphics.end();
    const std::array<FenceValue, 1> doneSignal{ FenceValue{ done, 2 } };
    device.queue(QueueType::Graphics).submit(std::span(&graphics, 1), signal, doneSignal);
    REQUIRE(device.wait({ done, 2 }, UINT64_MAX));
    device.endFrame();
    CHECK(messages.count() == 0u);
    for (const Texture texture : textures)
    {
        device.destroy(texture);
    }
    device.destroy(plain);
    device.destroy(writable);
    device.destroy(copied);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a barrier from Undefined discards and names no earlier access", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture texture = makeColor(device, TextureUsage::RenderTarget | TextureUsage::Sampled, "test.target");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.discard");
    // The source stage still orders earlier copies before the layout changes; the source names no access.
    const std::array<TextureBarrier, 1> discard = { TextureBarrier{ .texture = texture,
                                                                    .srcStage = Stage::Copy,
                                                                    .srcAccess = Access::None,
                                                                    .dstStage = Stage::ColorAttachment,
                                                                    .dstAccess = Access::ColorAttachmentWrite,
                                                                    .oldLayout = Layout::Undefined,
                                                                    .newLayout = Layout::ColorAttachment } };
    list.barrier({}, {}, discard);
    {
        const D3D12_TEXTURE_BARRIER& lowered = loweredTexture(list, 0);
        CHECK(lowered.SyncBefore == kGraphicsCopyNoAccess);
        CHECK(lowered.AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS);
        CHECK(lowered.LayoutBefore == D3D12_BARRIER_LAYOUT_UNDEFINED);
        CHECK(lowered.Flags == D3D12_TEXTURE_BARRIER_FLAG_DISCARD);
        CHECK(lowered.AccessAfter == D3D12_BARRIER_ACCESS_RENDER_TARGET);
    }
    CHECK(d3d12::accessOf(Access::CopyWrite, d3d12::AccessTarget::Texture, Layout::Undefined) == D3D12_BARRIER_ACCESS_NO_ACCESS);
    const std::array<TextureBarrier, 1> next = { transition(texture, Layout::ColorAttachment, Layout::CopyDst, QueueType::Graphics) };
    list.barrier({}, {}, next);
    CHECK(loweredTexture(list, 0).Flags == D3D12_TEXTURE_BARRIER_FLAG_NONE);
    CHECK(loweredTexture(list, 0).AccessBefore == D3D12_BARRIER_ACCESS_RENDER_TARGET);
    submitAndWait(device, list, done, 1);
    CHECK(test::readNativeTexture(DeviceImpl::of(device), payloadOf(device, texture).resource, 0, D3D12_BARRIER_LAYOUT_COPY_DEST).size() == 4u * 4u * 4u);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(texture);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a texture created with initial data leaves ShaderRead without a debug-layer message", "[d3d12]")
{
    Device device = makeDevice();
    std::vector<std::byte> texels(4 * 4 * 4);
    for (size_t i = 0; i < texels.size(); ++i)
    {
        texels[i] = static_cast<std::byte>((i * 7 + 3) & 0xFF);
    }
    const TextureData initial{ .bytes = texels, .bytesPerRow = 16, .bytesPerImage = 0 };
    const Texture texture = makeTexture(
        device, { .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Sampled, .label = "test.initial" }, std::span(&initial, 1)
    );
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.initial");
    const std::array<TextureBarrier, 1> leaving = { transition(texture, Layout::ShaderRead, Layout::CopySrc, QueueType::Graphics) };
    list.barrier({}, {}, leaving);
    CHECK(loweredTexture(list, 0).LayoutBefore == D3D12_BARRIER_LAYOUT_SHADER_RESOURCE);
    CHECK(loweredTexture(list, 0).AccessBefore == D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
    CHECK(loweredTexture(list, 0).Flags == D3D12_TEXTURE_BARRIER_FLAG_NONE);
    submitAndWait(device, list, done, 1);
    // The texels survive the transition, which does not discard.
    CHECK(test::readNativeTexture(DeviceImpl::of(device), payloadOf(device, texture).resource, 0, D3D12_BARRIER_LAYOUT_COPY_SOURCE) == texels);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(texture);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a cube array's layer range and a mip range reach exactly those subresources", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture cubes = makeTexture(
        device,
        { .type = TextureType::CubeArray,
          .format = Format::RGBA8Unorm,
          .extent = { 8, 8, 1 },
          .mips = 3,
          .layers = 12,
          .usage = TextureUsage::Sampled,
          .label = "test.cubes" }
    );
    const Texture volume = makeTexture(
        device,
        { .type = TextureType::Tex3D, .format = Format::RGBA8Unorm, .extent = { 8, 8, 4 }, .mips = 2, .usage = TextureUsage::Sampled, .label = "test.volume" }
    );
    const d3d12::TexturePayload& cubePayload = payloadOf(device, cubes);
    const d3d12::TexturePayload& volumePayload = payloadOf(device, volume);
    // kAllMips and kAllLayers resolve against a non-zero base.
    const SubresourceRange upper = { .baseMip = 1, .mipCount = kAllMips, .baseLayer = 6, .layerCount = kAllLayers };
    const SubresourceRange lower = { .baseMip = 0, .mipCount = 1, .baseLayer = 3, .layerCount = 2 };
    CHECK(fieldsOf(d3d12::rangeOf(cubePayload, upper)) == std::array<UINT, 6>{ 1, 2, 6, 6, 0, 1 });
    CHECK(fieldsOf(d3d12::rangeOf(cubePayload, lower)) == std::array<UINT, 6>{ 0, 1, 3, 2, 0, 1 });
    CHECK(fieldsOf(d3d12::rangeOf(cubePayload, {})) == std::array<UINT, 6>{ 0, 3, 0, 12, 0, 1 });
    // A 3D texture's depth slices are one array slice.
    const SubresourceRange volumeUpper = { .baseMip = 1 };
    CHECK(fieldsOf(d3d12::rangeOf(volumePayload, volumeUpper)) == std::array<UINT, 6>{ 1, 1, 0, 1, 0, 1 });
    CHECK(fieldsOf(d3d12::rangeOf(volumePayload, {})) == std::array<UINT, 6>{ 0, 2, 0, 1, 0, 1 });
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.ranges");
    const std::array<TextureBarrier, 3> entering = { transition(cubes, Layout::Undefined, Layout::CopySrc, QueueType::Graphics, upper),
                                                     transition(cubes, Layout::Undefined, Layout::ShaderRead, QueueType::Graphics, lower),
                                                     transition(volume, Layout::Undefined, Layout::CopyDst, QueueType::Graphics, volumeUpper) };
    list.barrier({}, {}, entering);
    CHECK(fieldsOf(loweredTexture(list, 0).Subresources) == fieldsOf(d3d12::rangeOf(cubePayload, upper)));
    CHECK(fieldsOf(loweredTexture(list, 1).Subresources) == fieldsOf(d3d12::rangeOf(cubePayload, lower)));
    CHECK(fieldsOf(loweredTexture(list, 2).Subresources) == fieldsOf(d3d12::rangeOf(volumePayload, volumeUpper)));
    submitAndWait(device, list, done, 1);
    // Each subresource read back starts from the layout its range reached: mip 1 of layer 6, mip 0 of layer 4, and mip 1
    // of the volume, whose two depth slices it returns.
    DeviceImpl& impl = DeviceImpl::of(device);
    CHECK(test::readNativeTexture(impl, cubePayload.resource, 1 + 6 * 3, D3D12_BARRIER_LAYOUT_COPY_SOURCE).size() == 4u * 4u * 4u);
    CHECK(test::readNativeTexture(impl, cubePayload.resource, 0 + 4 * 3, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE).size() == 8u * 8u * 4u);
    CHECK(test::readNativeTexture(impl, volumePayload.resource, 1, D3D12_BARRIER_LAYOUT_COPY_DEST).size() == 4u * 4u * 2u * 4u);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(cubes);
    device.destroy(volume);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("buffers in Upload and Readback memory take buffer barriers", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Buffer upload = makeBuffer(device, { .size = 256, .memory = Memory::Upload, .label = "test.upload" });
    const Buffer readback = makeBuffer(device, { .size = 256, .memory = Memory::Readback, .label = "test.readback" });
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.host");
    const uint64_t calls = recordCalls(list);
    // Each buffer keeps to the accesses its memory serves: reads of upload memory, copy writes into readback memory.
    const std::array<BufferBarrier, 2> buffers = {
        BufferBarrier{
            .buffer = upload, .srcStage = Stage::Copy, .srcAccess = Access::CopyRead, .dstStage = Stage::ComputeShader, .dstAccess = Access::ShaderRead },
        BufferBarrier{ .buffer = readback, .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyWrite },
    };
    list.barrier({}, buffers, {});
    CHECK(recordCalls(list) - calls == 1u);
    REQUIRE(scratchOf(list).buffers.size() == 2u);
    CHECK(scratchOf(list).buffers[0].pResource == resourceOf(device, upload));
    CHECK(scratchOf(list).buffers[1].AccessAfter == D3D12_BARRIER_ACCESS_COPY_DEST);
    submitAndWait(device, list, done, 1);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(upload);
    device.destroy(readback);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a Copy list drops the accesses of Stage::All its queue never performs", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence copied = makeFence(device, "test.copied");
    const Buffer writable = makeBuffer(device, { .size = 256, .usage = BufferUsage::ShaderWrite, .label = "test.writable" });
    device.beginFrame();
    CommandList copy = device.acquireCommandList(QueueType::Copy, "test.copy");
    // Stage::All performs every access, so these sides are valid, but a copy queue performs only copy accesses.
    const std::array<GlobalBarrier, 1> globals = { GlobalBarrier{ Stage::All, Access::ShaderRead, Stage::All, Access::CopyRead } };
    const std::array<BufferBarrier, 1> buffers = { BufferBarrier{ .buffer = writable,
                                                                  .srcStage = Stage::All,
                                                                  .srcAccess = Access::ShaderRead | Access::CopyWrite,
                                                                  .dstStage = Stage::All,
                                                                  .dstAccess = Access::IndexRead } };
    copy.barrier(globals, buffers, {});
    {
        const d3d12::BarrierScratch& scratch = scratchOf(copy);
        REQUIRE(scratch.globals.size() == 1u);
        REQUIRE(scratch.buffers.size() == 1u);
        CHECK(scratch.globals[0].SyncBefore == D3D12_BARRIER_SYNC_ALL);
        CHECK(scratch.globals[0].AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS);
        CHECK(scratch.globals[0].AccessAfter == D3D12_BARRIER_ACCESS_COPY_SOURCE);
        CHECK(scratch.buffers[0].AccessBefore == D3D12_BARRIER_ACCESS_COPY_DEST);
        CHECK(scratch.buffers[0].AccessAfter == D3D12_BARRIER_ACCESS_NO_ACCESS);
    }
    copy.end();
    const std::array<FenceValue, 1> signal{ FenceValue{ copied, 1 } };
    device.queue(QueueType::Copy).submit(std::span(&copy, 1), {}, signal);
    device.queue(QueueType::Graphics).submit({}, signal, {});
    device.endFrame();
    REQUIRE(device.wait({ copied, 1 }, UINT64_MAX));
    CHECK(messages.count() == 0u);
    device.destroy(writable);
    device.destroy(copied);
    destroyDevice(device);
}

TEST_CASE("a Compute list drops the accesses of Stage::All its queue never performs", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence computed = makeFence(device, "test.computed");
    const Buffer args = makeBuffer(device, { .size = 256, .usage = BufferUsage::IndirectArgs | BufferUsage::Index, .label = "test.args" });
    device.beginFrame();
    CommandList compute = device.acquireCommandList(QueueType::Compute, "test.compute");
    // A compute queue performs no render-target, depth-stencil, resolve or index access.
    const std::array<GlobalBarrier, 2> globals = {
        GlobalBarrier{ Stage::All, Access::ColorAttachmentWrite | Access::ShaderWrite, Stage::All, Access::IndexRead | Access::ShaderRead },
        GlobalBarrier{ Stage::All, Access::Resolve, Stage::All, Access::DepthStencilRead },
    };
    const std::array<BufferBarrier, 1> buffers = { BufferBarrier{
        .buffer = args, .srcStage = Stage::All, .srcAccess = Access::IndexRead, .dstStage = Stage::All, .dstAccess = Access::IndirectArgs } };
    compute.barrier(globals, buffers, {});
    {
        const d3d12::BarrierScratch& scratch = scratchOf(compute);
        REQUIRE(scratch.globals.size() == 2u);
        REQUIRE(scratch.buffers.size() == 1u);
        CHECK(scratch.globals[0].AccessBefore == D3D12_BARRIER_ACCESS_UNORDERED_ACCESS);
        CHECK(scratch.globals[0].AccessAfter == D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
        CHECK(scratch.globals[1].SyncBefore == D3D12_BARRIER_SYNC_ALL);
        CHECK(scratch.globals[1].AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS);
        CHECK(scratch.globals[1].AccessAfter == D3D12_BARRIER_ACCESS_NO_ACCESS);
        CHECK(scratch.buffers[0].AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS);
        CHECK(scratch.buffers[0].AccessAfter == D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT);
    }
    compute.end();
    const std::array<FenceValue, 1> signal{ FenceValue{ computed, 1 } };
    device.queue(QueueType::Compute).submit(std::span(&compute, 1), {}, signal);
    device.queue(QueueType::Graphics).submit({}, signal, {});
    device.endFrame();
    REQUIRE(device.wait({ computed, 1 }, UINT64_MAX));
    CHECK(messages.count() == 0u);
    device.destroy(args);
    device.destroy(computed);
    destroyDevice(device);
}

TEST_CASE("a side's sync keeps only the scopes its accesses run in", "[d3d12]")
{
    constexpr D3D12_BARRIER_SYNC kFillSync = D3D12_BARRIER_SYNC_COPY | D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW;
    CHECK(d3d12::narrowSync(kGraphicsCopySync, D3D12_BARRIER_ACCESS_COPY_DEST) == D3D12_BARRIER_SYNC_COPY);
    CHECK(d3d12::narrowSync(kGraphicsCopySync, D3D12_BARRIER_ACCESS_COPY_DEST | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) == kFillSync);
    // A side with no access keeps every scope but the unordered-access clear's, which the layer rejects without one.
    CHECK(d3d12::narrowSync(kGraphicsCopySync, D3D12_BARRIER_ACCESS_NO_ACCESS) == kGraphicsCopyNoAccess);
    CHECK(d3d12::narrowSync(D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW, D3D12_BARRIER_ACCESS_NO_ACCESS) == D3D12_BARRIER_SYNC_ALL);
    CHECK(
        d3d12::narrowSync(kGraphicsCopySync | D3D12_BARRIER_SYNC_COMPUTE_SHADING, D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_COPY_SOURCE) ==
        (D3D12_BARRIER_SYNC_COPY | D3D12_BARRIER_SYNC_COMPUTE_SHADING)
    );
    CHECK(
        d3d12::narrowSync(D3D12_BARRIER_SYNC_RENDER_TARGET | D3D12_BARRIER_SYNC_RESOLVE, D3D12_BARRIER_ACCESS_RENDER_TARGET) == D3D12_BARRIER_SYNC_RENDER_TARGET
    );
    CHECK(
        d3d12::narrowSync(D3D12_BARRIER_SYNC_DRAW | D3D12_BARRIER_SYNC_EXECUTE_INDIRECT | D3D12_BARRIER_SYNC_RESOLVE, D3D12_BARRIER_ACCESS_INDEX_BUFFER) ==
        D3D12_BARRIER_SYNC_DRAW
    );
    CHECK(d3d12::narrowSync(D3D12_BARRIER_SYNC_ALL, D3D12_BARRIER_ACCESS_COPY_DEST) == D3D12_BARRIER_SYNC_ALL);
    CHECK(d3d12::narrowSync(D3D12_BARRIER_SYNC_PIXEL_SHADING, D3D12_BARRIER_ACCESS_SHADER_RESOURCE) == D3D12_BARRIER_SYNC_PIXEL_SHADING);
    // No scope of the sync runs the access: the side widens to every scope rather than name an incompatible one.
    CHECK(d3d12::narrowSync(D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_SHADER_RESOURCE) == D3D12_BARRIER_SYNC_ALL);

    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture texture = makeColor(device, TextureUsage::Sampled | TextureUsage::Storage, "test.copied");
    const Buffer plain = makeBuffer(device, { .size = 256, .label = "test.plain" });
    const Buffer writable = makeBuffer(device, { .size = 256, .usage = BufferUsage::ShaderWrite, .label = "test.writable" });
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.narrow");
    const std::array<BufferBarrier, 2> buffers = {
        BufferBarrier{ .buffer = plain, .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyRead },
        BufferBarrier{ .buffer = writable, .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyRead },
    };
    const std::array<TextureBarrier, 1> entering = { transition(texture, Layout::Undefined, Layout::CopyDst, QueueType::Graphics) };
    list.barrier({}, buffers, entering);
    {
        const d3d12::BarrierScratch& scratch = scratchOf(list);
        REQUIRE(scratch.buffers.size() == 2u);
        CHECK(scratch.buffers[0].SyncBefore == D3D12_BARRIER_SYNC_COPY);
        CHECK(scratch.buffers[0].SyncAfter == D3D12_BARRIER_SYNC_COPY);
        // The fill kernel writes a ShaderWrite buffer, so its compute and clear scopes stay.
        CHECK(scratch.buffers[1].SyncBefore == kFillSync);
        CHECK(scratch.buffers[1].SyncAfter == D3D12_BARRIER_SYNC_COPY);
    }
    // From Undefined with no source stage the source takes the destination's scope, a copy write alone.
    CHECK(loweredTexture(list, 0).SyncBefore == D3D12_BARRIER_SYNC_COPY);
    CHECK(loweredTexture(list, 0).SyncAfter == D3D12_BARRIER_SYNC_COPY);
    const std::array<TextureBarrier, 1> leaving = { transition(texture, Layout::CopyDst, Layout::General, QueueType::Graphics) };
    list.barrier({}, {}, leaving);
    CHECK(loweredTexture(list, 0).SyncBefore == D3D12_BARRIER_SYNC_COPY);
    CHECK(loweredTexture(list, 0).SyncAfter == (D3D12_BARRIER_SYNC_COPY | D3D12_BARRIER_SYNC_COMPUTE_SHADING));
    submitAndWait(device, list, done, 1);
    const std::array<TextureBarrier, 1> out = { transition(texture, Layout::General, Layout::CopySrc, QueueType::Graphics) };
    leave(device, out, done, 2);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(texture);
    device.destroy(plain);
    device.destroy(writable);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a barrier from Undefined after copies keeps the whole Copy scope on a Compute list", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Fence computed = makeFence(device, "test.computed");
    const Texture texture = makeColor(device, TextureUsage::Sampled | TextureUsage::Storage, "test.discarded");
    device.beginFrame();
    CommandList compute = device.acquireCommandList(QueueType::Compute, "test.compute");
    // The source names the Copy stage but no access: it waits for earlier copies, fills and clears with the wide scope.
    const std::array<TextureBarrier, 1> discard = { TextureBarrier{ .texture = texture,
                                                                    .srcStage = Stage::Copy,
                                                                    .srcAccess = Access::None,
                                                                    .dstStage = Stage::Copy,
                                                                    .dstAccess = Access::CopyWrite,
                                                                    .oldLayout = Layout::Undefined,
                                                                    .newLayout = Layout::CopyDst } };
    compute.barrier({}, {}, discard);
    {
        const D3D12_TEXTURE_BARRIER& lowered = loweredTexture(compute, 0);
        CHECK(lowered.SyncBefore == (D3D12_BARRIER_SYNC_COPY | D3D12_BARRIER_SYNC_COMPUTE_SHADING));
        CHECK(lowered.AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS);
        CHECK(lowered.LayoutBefore == D3D12_BARRIER_LAYOUT_UNDEFINED);
        CHECK(lowered.Flags == D3D12_TEXTURE_BARRIER_FLAG_DISCARD);
        CHECK(lowered.SyncAfter == D3D12_BARRIER_SYNC_COPY);
        CHECK(lowered.AccessAfter == D3D12_BARRIER_ACCESS_COPY_DEST);
    }
    compute.end();
    const std::array<FenceValue, 1> signal{ FenceValue{ computed, 1 } };
    device.queue(QueueType::Compute).submit(std::span(&compute, 1), {}, signal);
    CommandList graphics = device.acquireCommandList(QueueType::Graphics, "test.graphics");
    const std::array<TextureBarrier, 1> leaving = { transition(texture, Layout::CopyDst, Layout::CopySrc, QueueType::Graphics) };
    graphics.barrier({}, {}, leaving);
    graphics.end();
    const std::array<FenceValue, 1> doneSignal{ FenceValue{ done, 1 } };
    device.queue(QueueType::Graphics).submit(std::span(&graphics, 1), signal, doneSignal);
    REQUIRE(device.wait({ done, 1 }, UINT64_MAX));
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(texture);
    device.destroy(computed);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a barrier side with no access waits in a scope the layer accepts", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const std::array<Texture, 3> textures = { makeColor(device, TextureUsage::Sampled | TextureUsage::Storage, "test.used"),
                                              makeColor(device, TextureUsage::Sampled, "test.latched"),
                                              makeColor(device, TextureUsage::Sampled, "test.ordered") };
    const Buffer buffer = makeBuffer(device, { .size = 256, .usage = BufferUsage::ShaderWrite, .label = "test.buffer" });
    device.beginFrame();
    // The textures are touched in an earlier submission first, so each starts in a defined layout.
    CommandList first = device.acquireCommandList(QueueType::Graphics, "test.first");
    const std::array<TextureBarrier, 3> entering = { transition(textures[0], Layout::Undefined, Layout::CopyDst, QueueType::Graphics),
                                                     transition(textures[1], Layout::Undefined, Layout::CopySrc, QueueType::Graphics),
                                                     transition(textures[2], Layout::Undefined, Layout::General, QueueType::Graphics) };
    first.barrier({}, {}, entering);
    submitAndWait(device, first, done, 1);
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.sourceless");
    const std::array<BufferBarrier, 1> buffers = { BufferBarrier{
        .buffer = buffer, .srcStage = Stage::None, .srcAccess = Access::None, .dstStage = Stage::ComputeShader, .dstAccess = Access::ShaderWrite } };
    // A discard with no source stage, a layout change that names no stage on either side, and one that orders every stage
    // before a copy stage with no access on either side.
    const std::array<TextureBarrier, 3> sourceless = {
        TextureBarrier{ .texture = textures[0],
                        .srcStage = Stage::None,
                        .srcAccess = Access::None,
                        .dstStage = Stage::ComputeShader,
                        .dstAccess = Access::ShaderRead | Access::ShaderWrite,
                        .oldLayout = Layout::Undefined,
                        .newLayout = Layout::ShaderWrite },
        TextureBarrier{ .texture = textures[1],
                        .srcStage = Stage::None,
                        .srcAccess = Access::None,
                        .dstStage = Stage::None,
                        .dstAccess = Access::None,
                        .oldLayout = Layout::CopySrc,
                        .newLayout = Layout::ShaderRead },
        TextureBarrier{ .texture = textures[2],
                        .srcStage = Stage::All,
                        .srcAccess = Access::None,
                        .dstStage = Stage::Copy,
                        .dstAccess = Access::None,
                        .oldLayout = Layout::General,
                        .newLayout = Layout::CopySrc },
    };
    list.barrier({}, buffers, sourceless);
    {
        const d3d12::BarrierScratch& scratch = scratchOf(list);
        REQUIRE(scratch.buffers.size() == 1u);
        CHECK(scratch.buffers[0].SyncBefore == D3D12_BARRIER_SYNC_COMPUTE_SHADING);
        CHECK(scratch.buffers[0].AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS);
        CHECK(scratch.buffers[0].SyncAfter == D3D12_BARRIER_SYNC_COMPUTE_SHADING);
    }
    CHECK(loweredTexture(list, 0).SyncBefore == D3D12_BARRIER_SYNC_COMPUTE_SHADING);
    CHECK(loweredTexture(list, 0).AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS);
    CHECK(loweredTexture(list, 0).Flags == D3D12_TEXTURE_BARRIER_FLAG_DISCARD);
    // No access in a defined layout needs SYNC_NONE, which validation rejects as SyncBefore once an earlier command of
    // the same ExecuteCommandLists call touched the subresource: the source names what the layout admits, in the
    // layout's own scope when it names none, while a destination with no stage keeps SYNC_NONE and NO_ACCESS.
    CHECK(loweredTexture(list, 1).SyncBefore == D3D12_BARRIER_SYNC_COPY);
    CHECK(loweredTexture(list, 1).AccessBefore == D3D12_BARRIER_ACCESS_COPY_SOURCE);
    CHECK(loweredTexture(list, 1).SyncAfter == D3D12_BARRIER_SYNC_NONE);
    CHECK(loweredTexture(list, 1).AccessAfter == D3D12_BARRIER_ACCESS_NO_ACCESS);
    // Every scope runs every access General admits; the Copy stage's other scopes run none of CopySrc's, so it waits on all.
    CHECK(loweredTexture(list, 2).SyncBefore == D3D12_BARRIER_SYNC_ALL);
    CHECK(loweredTexture(list, 2).AccessBefore == (D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_COPY_SOURCE | D3D12_BARRIER_ACCESS_COPY_DEST));
    CHECK(loweredTexture(list, 2).SyncAfter == D3D12_BARRIER_SYNC_ALL);
    CHECK(loweredTexture(list, 2).AccessAfter == D3D12_BARRIER_ACCESS_COPY_SOURCE);
    submitAndWait(device, list, done, 2);
    const std::array<TextureBarrier, 3> leaving = { transition(textures[0], Layout::ShaderWrite, Layout::CopySrc, QueueType::Graphics),
                                                    transition(textures[1], Layout::ShaderRead, Layout::CopySrc, QueueType::Graphics),
                                                    transition(textures[2], Layout::CopySrc, Layout::CopyDst, QueueType::Graphics) };
    leave(device, leaving, done, 3);
    device.endFrame();
    CHECK(messages.count() == 0u);
    for (const Texture texture : textures)
    {
        device.destroy(texture);
    }
    device.destroy(buffer);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a global barrier names a layout's accesses only where that layout admits both sides", "[d3d12]")
{
    constexpr D3D12_BARRIER_ACCESS kShaderRead = D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture depth = makeTexture(
        device, { .format = Format::D32Float, .extent = { 4, 4, 1 }, .usage = TextureUsage::DepthStencil | TextureUsage::Sampled, .label = "test.depth" }
    );
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.globals");
    const std::array<TextureBarrier, 1> entering = { transition(depth, Layout::Undefined, Layout::DepthStencilWrite, QueueType::Graphics) };
    list.barrier({}, {}, entering);
    // A depth prepass read by fragment shaders: the depth-stencil write leaves the source, whose depth scope stays, and
    // the texture barrier that takes the depth texture out of DepthStencilWrite orders the write.
    const std::array<GlobalBarrier, 1> prepass = { GlobalBarrier{ Stage::DepthStencil, Access::DepthStencilWrite, Stage::FragmentShader, Access::ShaderRead } };
    list.barrier(prepass, {}, {});
    {
        const d3d12::BarrierScratch& scratch = scratchOf(list);
        REQUIRE(scratch.globals.size() == 1u);
        CHECK(scratch.globals[0].SyncBefore == D3D12_BARRIER_SYNC_DEPTH_STENCIL);
        CHECK(scratch.globals[0].AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS);
        CHECK(scratch.globals[0].SyncAfter == D3D12_BARRIER_SYNC_PIXEL_SHADING);
        CHECK(scratch.globals[0].AccessAfter == kShaderRead);
    }
    // The layout change after it waits for fragment work only, yet its source still names the depth accesses its layout
    // admits, in every scope, so the depth writes the global no longer names finish before the texture moves.
    const std::array<TextureBarrier, 1> reading = { TextureBarrier{ .texture = depth,
                                                                    .srcStage = Stage::FragmentShader,
                                                                    .srcAccess = Access::None,
                                                                    .dstStage = Stage::FragmentShader,
                                                                    .dstAccess = Access::ShaderRead,
                                                                    .oldLayout = Layout::DepthStencilWrite,
                                                                    .newLayout = Layout::DepthStencilRead } };
    list.barrier({}, {}, reading);
    CHECK(loweredTexture(list, 0).SyncBefore == D3D12_BARRIER_SYNC_ALL);
    CHECK(loweredTexture(list, 0).AccessBefore == (D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE));
    // Render-target writes before copies: the destination keeps its copy access alone.
    const std::array<GlobalBarrier, 1> toCopy = { GlobalBarrier{ Stage::ColorAttachment, Access::ColorAttachmentWrite, Stage::Copy, Access::CopyRead } };
    list.barrier(toCopy, {}, {});
    {
        const d3d12::BarrierScratch& scratch = scratchOf(list);
        REQUIRE(scratch.globals.size() == 1u);
        CHECK(scratch.globals[0].SyncBefore == D3D12_BARRIER_SYNC_RENDER_TARGET);
        CHECK(scratch.globals[0].AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS);
        CHECK(scratch.globals[0].SyncAfter == D3D12_BARRIER_SYNC_COPY);
        CHECK(scratch.globals[0].AccessAfter == D3D12_BARRIER_ACCESS_COPY_SOURCE);
    }
    // One layout admits both sides: the barrier lowers as named.
    const std::array<GlobalBarrier, 2> sameLayout = {
        GlobalBarrier{
            Stage::ColorAttachment, Access::ColorAttachmentWrite, Stage::ColorAttachment, Access::ColorAttachmentRead | Access::ColorAttachmentWrite },
        GlobalBarrier{ Stage::DepthStencil, Access::DepthStencilWrite, Stage::DepthStencil, Access::DepthStencilRead },
    };
    list.barrier(sameLayout, {}, {});
    {
        const d3d12::BarrierScratch& scratch = scratchOf(list);
        REQUIRE(scratch.globals.size() == 2u);
        CHECK(scratch.globals[0].SyncBefore == D3D12_BARRIER_SYNC_RENDER_TARGET);
        CHECK(scratch.globals[0].AccessBefore == D3D12_BARRIER_ACCESS_RENDER_TARGET);
        CHECK(scratch.globals[0].SyncAfter == D3D12_BARRIER_SYNC_RENDER_TARGET);
        CHECK(scratch.globals[0].AccessAfter == D3D12_BARRIER_ACCESS_RENDER_TARGET);
        CHECK(scratch.globals[1].SyncBefore == D3D12_BARRIER_SYNC_DEPTH_STENCIL);
        CHECK(scratch.globals[1].AccessBefore == D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE);
        CHECK(scratch.globals[1].SyncAfter == D3D12_BARRIER_SYNC_DEPTH_STENCIL);
        CHECK(scratch.globals[1].AccessAfter == D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ);
    }
    // Depth and shader accesses on both sides: the shader accesses wait in every scope, since their own leave the depth
    // scope out, and the depth accesses get a global barrier of their own.
    const std::array<GlobalBarrier, 1> mixed = { GlobalBarrier{ Stage::DepthStencil | Stage::ComputeShader,
                                                                Access::DepthStencilWrite | Access::ShaderWrite,
                                                                Stage::DepthStencil | Stage::FragmentShader,
                                                                Access::DepthStencilRead | Access::ShaderRead } };
    list.barrier(mixed, {}, {});
    {
        const d3d12::BarrierScratch& scratch = scratchOf(list);
        REQUIRE(scratch.globals.size() == 2u);
        CHECK(scratch.globals[0].SyncBefore == D3D12_BARRIER_SYNC_ALL);
        CHECK(scratch.globals[0].AccessBefore == D3D12_BARRIER_ACCESS_UNORDERED_ACCESS);
        CHECK(scratch.globals[0].SyncAfter == D3D12_BARRIER_SYNC_ALL);
        CHECK(scratch.globals[0].AccessAfter == kShaderRead);
        CHECK(scratch.globals[1].SyncBefore == D3D12_BARRIER_SYNC_DEPTH_STENCIL);
        CHECK(scratch.globals[1].AccessBefore == D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE);
        CHECK(scratch.globals[1].SyncAfter == D3D12_BARRIER_SYNC_DEPTH_STENCIL);
        CHECK(scratch.globals[1].AccessAfter == D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ);
    }
    submitAndWait(device, list, done, 1);
    device.endFrame();
    CHECK(messages.count() == 0u);
    device.destroy(depth);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a discard behind a source stage adds the global barrier chapter 09 lowers it to", "[d3d12]")
{
    // The benchmark's native arm once recorded these global barriers too. Since the native-arm audit it writes its
    // barriers as a native author does and records none, so this case alone pins R's lowering.
    Device device = makeDevice();
    // Each case discards a texture of its own: a second discard of one texture would owe a barrier chain to the first.
    const auto color = [&] {
        return makeTexture(
            device,
            { .format = Format::RGBA8Unorm,
              .extent = { 4, 4, 1 },
              .usage = TextureUsage::RenderTarget | TextureUsage::Sampled | TextureUsage::Storage,
              .label = "test.color" }
        );
    };
    const auto depth = [&] {
        return makeTexture(
            device, { .format = Format::D32Float, .extent = { 4, 4, 1 }, .usage = TextureUsage::DepthStencil | TextureUsage::Sampled, .label = "test.depth" }
        );
    };
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.discards");
    constexpr uint32_t kNoAccess = static_cast<uint32_t>(D3D12_BARRIER_ACCESS_NO_ACCESS);
    constexpr uint32_t kUav = static_cast<uint32_t>(D3D12_BARRIER_ACCESS_UNORDERED_ACCESS);
    constexpr Access kDepthAccess = Access::DepthStencilRead | Access::DepthStencilWrite;
    struct Case
    {
        Texture texture;
        Stage src;
        Stage dst;
        Access dstAccess;
        Layout to;
        std::vector<std::array<uint32_t, 4>> globals; // SyncBefore, SyncAfter, AccessBefore, AccessAfter
    };
    const std::array<Case, 7> cases{ {
        // The composed frame: geometry's color targets and depth, the shadows, the lighting target, the bloom targets, ldr.
        { color(), Stage::ComputeShader, Stage::ColorAttachment, Access::ColorAttachmentWrite, Layout::ColorAttachment, { { 0x80, 0x40, kUav, kNoAccess } } },
        { depth(), Stage::DepthStencil, Stage::DepthStencil, kDepthAccess, Layout::DepthStencilWrite, { { 0x20, 0x20, 0x20, 0x60 } } },
        { depth(), Stage::ComputeShader, Stage::DepthStencil, kDepthAccess, Layout::DepthStencilWrite, { { 0x80, 0x20, kUav, kNoAccess } } },
        { color(), Stage::FragmentShader, Stage::ComputeShader, Access::ShaderWrite, Layout::ShaderWrite, { { 0x10, 0x80, kUav, kUav } } },
        { color(), Stage::FragmentShader, Stage::ColorAttachment, Access::ColorAttachmentWrite, Layout::ColorAttachment, { { 0x10, 0x40, kUav, kNoAccess } } },
        { color(), Stage::Copy, Stage::ColorAttachment, Access::ColorAttachmentWrite, Layout::ColorAttachment, { { 0x8280, 0x40, 0x410, kNoAccess } } },
        // C10's target, behind every stage.
        { color(),
          Stage::All,
          Stage::All,
          Access::ColorAttachmentRead | Access::ColorAttachmentWrite,
          Layout::ColorAttachment,
          { { 0x1, 0x1, 0x410, kNoAccess }, { 0x1, 0x1, 0x8, 0x8 } } },
    } };
    for (size_t index = 0; index < cases.size(); ++index)
    {
        CAPTURE(index);
        const Case& c = cases[index];
        const std::array<TextureBarrier, 1> discard{ TextureBarrier{
            .texture = c.texture, .srcStage = c.src, .dstStage = c.dst, .dstAccess = c.dstAccess, .oldLayout = Layout::Undefined, .newLayout = c.to } };
        list.barrier({}, {}, discard);
        const d3d12::BarrierScratch& scratch = scratchOf(list);
        REQUIRE(scratch.globals.size() == c.globals.size());
        for (size_t g = 0; g < c.globals.size(); ++g)
        {
            CAPTURE(g);
            CHECK(static_cast<uint32_t>(scratch.globals[g].SyncBefore) == c.globals[g][0]);
            CHECK(static_cast<uint32_t>(scratch.globals[g].SyncAfter) == c.globals[g][1]);
            CHECK(static_cast<uint32_t>(scratch.globals[g].AccessBefore) == c.globals[g][2]);
            CHECK(static_cast<uint32_t>(scratch.globals[g].AccessAfter) == c.globals[g][3]);
        }
    }
    const Fence done = makeFence(device, "test.done");
    submitAndWait(device, list, done, 1);
    device.endFrame();
    for (const Case& c : cases)
    {
        device.destroy(c.texture);
    }
    device.destroy(done);
    destroyDevice(device);
}

// Diagnoses whether one Barrier call orders a discard after writes through another resource on the same heap bytes.
// A control round runs the same producer and render path with a host wait between them, and each round draws the other
// half, so stale contents show. A mismatch in a round after a clean control is a difference to investigate, with the
// single Barrier call the first suspect; a clean run shows only that none was observed in 64 rounds.
TEST_CASE("a texture placed over heap bytes a slow dispatch wrote renders after a discard", "[d3d12-diagnostic][.]")
{
    test::requireGpu();
#ifndef NDEBUG
    test::GpuKit kit(2, false, true);
#else
    test::GpuKit kit;
#endif

    constexpr uint32_t kEdge = 512;
    constexpr uint32_t kGroupSize = 64;
    constexpr uint32_t kSlowSpins = 1u << 20;
    constexpr uint32_t kRounds = 64;
    constexpr uint32_t kRed = 0xFF0000FFu;
    const TextureDesc textureDesc{ .type = TextureType::Tex2D,
                                   .format = Format::RGBA8Unorm,
                                   .extent = { kEdge, kEdge, 1 },
                                   .usage = TextureUsage::RenderTarget,
                                   .label = "test.alias.texture" };
    const PlacementRequirements textureReq = kit.device.placementRequirements(textureDesc);
    REQUIRE(textureReq.size != 0);
    REQUIRE(textureReq.alignment != 0);
    const BufferDesc bufferDesc{ .size = textureReq.size, .memory = Memory::Gpu, .usage = BufferUsage::ShaderWrite };
    const PlacementRequirements bufferReq = kit.device.placementRequirements(bufferDesc);
    REQUIRE(bufferReq.size != 0);
    REQUIRE(bufferReq.alignment != 0);
    const Result<Heap> heap =
        kit.device.createHeap(HeapDesc{ .size = std::max(textureReq.size, bufferReq.size), .memory = Memory::Gpu, .label = "test.alias.heap" });
    INFO("createHeap: " << (heap ? "ok" : heap.error().message));
    REQUIRE(heap.has_value());
    const Placement placement{ .heap = *heap, .offset = 0 };
    const Buffer buffer = kit.buffer(bufferDesc.size, bufferDesc.memory, bufferDesc.usage, {}, placement);
    const Result<Texture> createdTexture = kit.device.createTexture(textureDesc, {}, placement);
    INFO("createTexture: " << (createdTexture ? "ok" : createdTexture.error().message));
    REQUIRE(createdTexture.has_value());
    const Texture texture = *createdTexture;

    // The shader sees a runtime mask, so the zero mask preserves the spin loop and leaves every stored word red.
    struct alignas(16) DelayBufferRoot
    {
        Addr target;
        uint32_t spins;
        uint32_t mask = 0;
        uint32_t words;
        uint32_t value;
        uint32_t pad0 = 0;
        uint32_t pad1 = 0;
    };
    static_assert(sizeof(DelayBufferRoot) == 32 && alignof(DelayBufferRoot) == 16 && offsetof(DelayBufferRoot, value) == 20);

    const uint32_t words = static_cast<uint32_t>(bufferDesc.size / sizeof(uint32_t));
    const uint32_t groups = (words + kGroupSize - 1) / kGroupSize;
    const Addr target = kit.device.address(buffer);
    const Result<ShaderLibrary> barrierOracle = kit.device.loadShaderLibrary(test::shaderLibraryFile("BarrierOracle"), "BarrierOracle");
    INFO("load BarrierOracle: " << (barrierOracle ? "ok" : barrierOracle.error().message));
    REQUIRE(barrierOracle.has_value());
    const Result<Pipeline> delayedFill =
        kit.device.createPipeline(ComputePipelineDesc{ .compute = { *barrierOracle, "delayedBufferFillMain" }, .label = "test.delayedBufferFill" });
    INFO("create delayedBufferFillMain pipeline: " << (delayedFill ? "ok" : delayedFill.error().message));
    REQUIRE(delayedFill.has_value());
    const Result<ShaderLibrary> drawOracle = kit.device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle");
    INFO("load DrawOracle: " << (drawOracle ? "ok" : drawOracle.error().message));
    REQUIRE(drawOracle.has_value());
    const std::array targets{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Result<Pipeline> solid = kit.device.createPipeline(
        GraphicsPipelineDesc{
            .vertex = { *drawOracle, "fullscreenVertexMain" }, .fragment = { *drawOracle, "solidFragmentMain" }, .colors = targets, .label = "test.solid" }
    );
    INFO("create solid pipeline: " << (solid ? "ok" : solid.error().message));
    REQUIRE(solid.has_value());

    const std::array writes{ ResourceAccess{ .buffer = buffer, .stage = Stage::ComputeShader, .access = Access::ShaderWrite } };
    const auto recordProducer = [&](CommandList& list, uint32_t spins) {
        const DelayBufferRoot root{ .target = target, .spins = spins, .words = words, .value = kRed };
        list.setPipeline(*delayedFill);
        list.pushRoot(root);
        list.declareAccess(writes);
        list.dispatch(groups, 1, 1);
    };

    const TextureBarrier discard{ .texture = texture,
                                  .srcStage = Stage::ComputeShader,
                                  .srcAccess = Access::None,
                                  .dstStage = Stage::ColorAttachment,
                                  .dstAccess = Access::ColorAttachmentWrite,
                                  .oldLayout = Layout::Undefined,
                                  .newLayout = Layout::ColorAttachment };
    const Rect2D area{ 0, 0, kEdge, kEdge };
    const TextureRegion region{ .extent = textureDesc.extent };
    const std::array colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .clear = { 0.0f, 1.0f, 0.0f, 1.0f } } };
    const auto recordRender = [&](CommandList& list, const TextureBarrier& discardBarrier, bool drawLeft) {
        list.barrier({}, {}, std::array{ discardBarrier });
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = area, .label = "test.pass" });
        list.setPipeline(*solid);
        list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
        list.setScissor(Rect2D{ drawLeft ? 0u : kEdge / 2, 0, kEdge / 2, kEdge });
        list.draw(3);
        list.endRenderPass();
        test::transition(list, texture, Layout::ColorAttachment, Layout::CopySrc);
    };

    const auto countWrongPixels = [](std::span<const std::byte> got, bool drawLeft, const std::array<std::byte, 4>& expectedDrawn, int drawnRgbTolerance = 0) {
        constexpr std::array kClear{ std::byte{ 0 }, std::byte{ 255 }, std::byte{ 0 }, std::byte{ 255 } };
        REQUIRE(got.size() == size_t{ kEdge } * kEdge * 4);
        uint32_t wrong = 0;
        for (uint32_t y = 0; y < kEdge; ++y)
        {
            for (uint32_t x = 0; x < kEdge; ++x)
            {
                const bool drawn = (x < kEdge / 2) == drawLeft;
                const auto& expected = drawn ? expectedDrawn : kClear;
                for (size_t channel = 0; channel < 4; ++channel)
                {
                    const int tolerance = drawn && channel < 3 ? drawnRgbTolerance : 0;
                    const int have = std::to_integer<int>(got[(size_t{ y } * kEdge + x) * 4 + channel]);
                    const int want = std::to_integer<int>(expected[channel]);
                    if (have < want - tolerance || have > want + tolerance)
                    {
                        if (wrong == 0)
                        {
                            UNSCOPED_INFO(std::format("first difference at ({}, {}) channel {}: {}, expected {}", x, y, channel, have, want));
                        }
                        ++wrong;
                        break;
                    }
                }
            }
        }
        return wrong;
    };

    {
        CommandList list = kit.list(QueueType::Graphics, "test.alias.producer");
        recordProducer(list, kSlowSpins);
        kit.run(std::array{ list });
        const std::vector<std::byte> got = kit.readBuffer(buffer);
        REQUIRE(got.size() == size_t{ words } * sizeof(uint32_t));
        uint32_t index = 0;
        for (; index < words; ++index)
        {
            uint32_t word;
            std::memcpy(&word, got.data() + size_t{ index } * sizeof(word), sizeof(word));
            if (word != kRed)
            {
                UNSCOPED_INFO(std::format("first difference at word {}: {:#010x}, expected {:#010x}", index, word, kRed));
                break;
            }
        }
        REQUIRE(index == words);
    }
    kit.nextFrame();
    std::array<std::byte, 4> drawnColor;
    {
        // The buffer readback's copy is the last use of the aliased bytes before the discard.
        TextureBarrier controlDiscard = discard;
        controlDiscard.srcStage = Stage::Copy;
        CommandList list = kit.list(QueueType::Graphics, "test.alias.discard");
        recordRender(list, controlDiscard, true);
        kit.run(std::array{ list });
        const std::vector<std::byte> got = kit.readTexture(texture, region, Format::RGBA8Unorm);
        INFO("Control failed in the render path after the host wait completed.");
        constexpr std::array kNominalDrawn{ std::byte{ 64 }, std::byte{ 128 }, std::byte{ 191 }, std::byte{ 255 } };
        const uint32_t wrong = countWrongPixels(got, true, kNominalDrawn, 1);
        REQUIRE(wrong == 0);
        std::copy_n(got.begin(), drawnColor.size(), drawnColor.begin());
        REQUIRE(countWrongPixels(got, true, drawnColor) == 0);
    }
    kit.nextFrame();

    // The texture readback is the last use of the aliased bytes before each round reuses the buffer.
    const std::array reuse{ GlobalBarrier{
        .srcStage = Stage::Copy, .srcAccess = Access::CopyRead, .dstStage = Stage::ComputeShader, .dstAccess = Access::ShaderWrite } };
    for (uint32_t round = 0; round < kRounds; ++round)
    {
        CAPTURE(round);
        const bool drawLeft = round % 2 != 0;
        CommandList list = kit.list(QueueType::Graphics, "test.alias.discard");
        list.barrier(reuse);
        recordProducer(list, kSlowSpins);
        recordRender(list, discard, drawLeft);
        kit.run(std::array{ list });
        const std::vector<std::byte> got = kit.readTexture(texture, region, Format::RGBA8Unorm);
        const uint32_t wrong = countWrongPixels(got, drawLeft, drawnColor);
        CHECK(wrong == 0);
        kit.nextFrame();
    }
    kit.device.destroy(texture);
    kit.device.destroy(buffer);
    kit.device.destroy(*heap);
}

TEST_CASE("discards that share their stages and destination add one global barrier between them", "[d3d12]")
{
    // The composed frame's geometry batch: three color targets behind the compute shaders and a depth behind the depth
    // tests, in one batch. The colors share one global barrier, the depth has its own, and an equal barrier the batch names
    // itself is not repeated.
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const TextureUsage colorUsage = TextureUsage::RenderTarget | TextureUsage::Sampled;
    const std::array<Texture, 3> colors = {
        makeTexture(device, { .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = colorUsage, .label = "test.albedo" }),
        makeTexture(device, { .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = colorUsage, .label = "test.normal" }),
        makeTexture(device, { .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = colorUsage, .label = "test.material" }),
    };
    // Discarded by the second batch; a second discard of `colors` would owe a barrier chain to the first.
    const std::array<Texture, 2> later = {
        makeTexture(device, { .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = colorUsage, .label = "test.laterNormal" }),
        makeTexture(device, { .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = colorUsage, .label = "test.laterMaterial" }),
    };
    const Texture depth = makeTexture(
        device, { .format = Format::D32Float, .extent = { 4, 4, 1 }, .usage = TextureUsage::DepthStencil | TextureUsage::Sampled, .label = "test.depth" }
    );
    const std::array<Texture, 2> stored = { makeColor(device, TextureUsage::Sampled | TextureUsage::Storage, "test.storedRead"),
                                            makeColor(device, TextureUsage::Sampled | TextureUsage::Storage, "test.storedWrite") };
    constexpr uint32_t kNoAccessBits = static_cast<uint32_t>(D3D12_BARRIER_ACCESS_NO_ACCESS);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.geometry");
    const auto toTarget = [](Texture texture) {
        return TextureBarrier{ .texture = texture,
                               .srcStage = Stage::ComputeShader,
                               .dstStage = Stage::ColorAttachment,
                               .dstAccess = Access::ColorAttachmentWrite,
                               .oldLayout = Layout::Undefined,
                               .newLayout = Layout::ColorAttachment };
    };
    // Interleaved, so the second color discard repeats a barrier that is not the one just before it.
    const std::array<TextureBarrier, 4> geometry = {
        toTarget(colors[0]),
        TextureBarrier{ .texture = depth,
                        .srcStage = Stage::DepthStencil,
                        .dstStage = Stage::DepthStencil,
                        .dstAccess = Access::DepthStencilRead | Access::DepthStencilWrite,
                        .oldLayout = Layout::Undefined,
                        .newLayout = Layout::DepthStencilWrite },
        toTarget(colors[1]),
        toTarget(colors[2]),
    };
    using Fields = std::array<uint32_t, 4>; // SyncBefore, SyncAfter, AccessBefore, AccessAfter
    const auto fieldsOfGlobal = [](const D3D12_GLOBAL_BARRIER& global) {
        return Fields{ static_cast<uint32_t>(global.SyncBefore),
                       static_cast<uint32_t>(global.SyncAfter),
                       static_cast<uint32_t>(global.AccessBefore),
                       static_cast<uint32_t>(global.AccessAfter) };
    };
    const Fields colorWrites{ D3D12_BARRIER_SYNC_COMPUTE_SHADING, D3D12_BARRIER_SYNC_RENDER_TARGET, D3D12_BARRIER_ACCESS_UNORDERED_ACCESS, kNoAccessBits };
    const Fields depthWrites{ D3D12_BARRIER_SYNC_DEPTH_STENCIL,
                              D3D12_BARRIER_SYNC_DEPTH_STENCIL,
                              D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE,
                              D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE };
    const uint64_t calls = recordCalls(list);
    list.barrier({}, {}, geometry);
    CHECK(recordCalls(list) - calls == 1u);
    {
        const d3d12::BarrierScratch& scratch = scratchOf(list);
        CHECK(scratch.textures.size() == 4u);
        REQUIRE(scratch.globals.size() == 2u);
        CHECK(fieldsOfGlobal(scratch.globals[0]) == colorWrites);
        CHECK(fieldsOfGlobal(scratch.globals[1]) == depthWrites);
    }
    // A batch global barrier from the compute shaders' writes to the color targets lowers to the color discards' barrier.
    const std::array<GlobalBarrier, 1> named = { GlobalBarrier{
        .srcStage = Stage::ComputeShader, .srcAccess = Access::ShaderWrite, .dstStage = Stage::ColorAttachment, .dstAccess = Access::ColorAttachmentWrite } };
    const std::array<TextureBarrier, 2> again = { toTarget(later[0]), toTarget(later[1]) };
    list.barrier(named, {}, again);
    {
        const d3d12::BarrierScratch& scratch = scratchOf(list);
        REQUIRE(scratch.globals.size() == 1u);
        CHECK(fieldsOfGlobal(scratch.globals[0]) == colorWrites);
    }
    // The same stages with destination accesses the global barrier keeps, which differ, stay two barriers.
    const auto toStorage = [](Texture texture, Access access) {
        return TextureBarrier{ .texture = texture,
                               .srcStage = Stage::ComputeShader,
                               .dstStage = Stage::ComputeShader,
                               .dstAccess = access,
                               .oldLayout = Layout::Undefined,
                               .newLayout = Layout::ShaderWrite };
    };
    const std::array<TextureBarrier, 2> storages = { toStorage(stored[0], Access::ShaderRead), toStorage(stored[1], Access::ShaderRead | Access::ShaderWrite) };
    list.barrier({}, {}, storages);
    {
        const d3d12::BarrierScratch& scratch = scratchOf(list);
        REQUIRE(scratch.globals.size() == 2u);
        CHECK(fieldsOfGlobal(scratch.globals[0]) != fieldsOfGlobal(scratch.globals[1]));
        CHECK(scratch.globals[0].SyncBefore == scratch.globals[1].SyncBefore);
        CHECK(scratch.globals[0].SyncAfter == scratch.globals[1].SyncAfter);
    }
    submitAndWait(device, list, done, 1);
    device.endFrame();
    CHECK(messages.count() == 0u);
    for (const Texture texture : colors)
    {
        device.destroy(texture);
    }
    for (const Texture texture : later)
    {
        device.destroy(texture);
    }
    for (const Texture texture : stored)
    {
        device.destroy(texture);
    }
    device.destroy(depth);
    device.destroy(done);
    destroyDevice(device);
}

TEST_CASE("a list's one-record lowering is kept into its next recording: a different barrier lowers its own, the same one sends it", "[d3d12]")
{
    Device device = makeDevice();
    const MessageCollection messages;
    const Fence done = makeFence(device, "test.done");
    const Texture first = makeColor(device, TextureUsage::RenderTarget, "test.first");
    const Texture second = makeColor(device, TextureUsage::RenderTarget, "test.second");
    const uint32_t framesInFlight = core::coreOf(device).framesInFlight();
    // A discard into ColorAttachment waits for nothing, so each recording may repeat it whatever layout the texture holds.
    const TextureBarrier toFirst = transition(first, Layout::Undefined, Layout::ColorAttachment, QueueType::Graphics);
    const TextureBarrier toSecond = transition(second, Layout::Undefined, Layout::ColorAttachment, QueueType::Graphics);
    // Each recording is its slot's one list, so the pool hands the same list out again; the frames between leave it alone.
    d3d12::BarrierScratch* kept = nullptr;
    const auto record = [&](const TextureBarrier& barrier, uint64_t value, auto&& afterAcquire) {
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.kept");
        d3d12::BarrierScratch& scratch = CommandListImpl::of(list).state.barriers;
        CHECK((kept == nullptr || kept == &scratch));
        kept = &scratch;
        afterAcquire(scratch);
        const uint64_t calls = recordCalls(list);
        const uint64_t barriers = nativeBarriers(list);
        list.barrier({}, {}, std::array{ barrier });
        // One native Barrier with one texture barrier, whether lowered now or sent again.
        CHECK(recordCalls(list) - calls == 1u);
        CHECK(nativeBarriers(list) - barriers == 1u);
        CHECK(scratch.single == d3d12::SingleBarrier::Texture);
        CHECK(scratch.globals.empty());
        CHECK(scratch.textures.size() == 1u);
        submitAndWait(device, list, done, value);
        device.endFrame();
        for (uint32_t frame = 1; frame < framesInFlight; ++frame)
        {
            device.beginFrame();
            device.endFrame();
        }
    };
    record(toFirst, 1, [](d3d12::BarrierScratch& scratch) { CHECK(scratch.single == d3d12::SingleBarrier::None); });
    CHECK(kept->textures[0].pResource == payloadOf(device, first).resource);
    const D3D12_BARRIER_SYNC lowered = kept->textures[0].SyncAfter;
    CHECK(lowered != D3D12_BARRIER_SYNC_ALL);
    // The next recording finds the first texture's record and lowering kept, and a barrier on the second texture lowers its
    // own: its resource and its record.
    record(toSecond, 2, [&](d3d12::BarrierScratch& scratch) {
        CHECK(scratch.single == d3d12::SingleBarrier::Texture);
        CHECK(scratch.lastTexture.texture == first);
        // Planted after acquisition; a lowering of the new barrier writes its own sync over it.
        scratch.textures[0].SyncAfter = D3D12_BARRIER_SYNC_ALL;
    });
    CHECK(kept->lastTexture.texture == second);
    CHECK(kept->textures[0].pResource == payloadOf(device, second).resource);
    CHECK(kept->textures[0].SyncAfter == lowered);
    // A third recording repeats the second's barrier, so it sends the kept lowering without lowering it again: a wider sync
    // planted after acquisition, which orders more and is still valid, is what the list sends.
    record(toSecond, 3, [](d3d12::BarrierScratch& scratch) { scratch.textures[0].SyncAfter = D3D12_BARRIER_SYNC_ALL; });
    CHECK(kept->lastTexture.texture == second);
    CHECK(kept->textures[0].pResource == payloadOf(device, second).resource);
    CHECK(kept->textures[0].SyncAfter == D3D12_BARRIER_SYNC_ALL);
    CHECK(messages.count() == 0u);
    device.destroy(first);
    device.destroy(second);
    device.destroy(done);
    destroyDevice(device);
}
