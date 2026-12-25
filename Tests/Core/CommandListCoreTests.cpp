//----------------------------------------------------------------------------------------------------------------------
/// @file CommandListCoreTests.cpp
/// @brief Tests the state the core keeps for a command list and how the per-slot pools reuse lists.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Memory.h"
#include "Core/Recording.h"
#include "Support/Death.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

using namespace rojoRHI;

namespace {
    void submit(Device device, CommandList list, QueueType type = QueueType::Graphics)
    {
        list.end();
        const std::array<CommandList, 1> lists{ list };
        device.queue(type).submit(lists);
    }

    struct MisalignedArenaRecording
    {
        static constexpr size_t kHostOffset = 64;

        struct PageStorage
        {
            alignas(256) std::array<std::byte, core::kFrameArenaPageBytes + kHostOffset> bytes;
        };

        const uint64_t pageAddress;
        std::unique_ptr<PageStorage> storage;
        core::DeviceCore device{ DeviceDesc{ .pipelineCacheData = false }, 4 };
        core::CommandListCore list;

        explicit MisalignedArenaRecording(uint64_t address = 0x1100) : pageAddress(address)
        {
            device.capabilities().limits.maxBufferSize = core::kFrameArenaPageBytes;
            device.capabilities().limits.maxAddrOffset = core::kFrameArenaPageBytes;
            device.beginFrame();
            core::beginList(list, device, QueueType::Graphics, "test.frameArena");
        }

        ~MisalignedArenaRecording()
        {
            core::endList(list);
#ifndef NDEBUG
            device.noteListSubmitted();
#endif
            device.endFrame();
            device.beginDestroy();
        }

        static Result<core::ArenaPage> createPage(void* context, uint64_t size)
        {
            auto& recording = *static_cast<MisalignedArenaRecording*>(context);
            test::requireSetup(recording.storage == nullptr, "the arena asked for a second page");
            test::requireSetup(size <= core::kFrameArenaPageBytes, "the arena asked for a page larger than kFrameArenaPageBytes");
            recording.storage = std::make_unique<PageStorage>();
            std::byte* const host = recording.storage->bytes.data() + kHostOffset;
            const Result<Buffer> page = core::addFrameArenaPage(
                recording.device,
                { .label = "rojorhi.frameArena.page", .size = size, .memory = Memory::Upload, .usage = BufferUsage::IndirectArgs, .native = host }
            );
            if (!page)
            {
                return std::unexpected(page.error());
            }
            return core::ArenaPage{ .buffer = *page, .host = host, .size = size, .address = recording.pageAddress };
        }
    };

    struct FrameDataUpload
    {
        size_t size;
        uint32_t alignment;
        uint64_t expectedOffset;
    };

    void checkFrameDataAlignments(std::span<const FrameDataUpload> uploads)
    {
        MisalignedArenaRecording recording;
        const std::array<std::byte, 10> bytes = {};
        uint64_t previousEnd = 0;
        for (const FrameDataUpload& upload : uploads)
        {
            const core::ArenaAllocation place = core::allocateFrameData(
                recording.device, recording.list, std::span{ bytes }.first(upload.size), upload.alignment, MisalignedArenaRecording::createPage, &recording
            );
            CHECK(place.offset == upload.expectedOffset);
            CHECK(place.address % upload.alignment == 0);
            CHECK(place.address == recording.pageAddress + place.offset);
            CHECK(place.offset >= previousEnd);
            REQUIRE(place.offset < recording.list.page.size);
            CHECK(place.memory == recording.list.page.host + place.offset);
            previousEnd = place.offset + upload.size;
        }
    }
} // namespace

TEST_CASE("an acquired list records its type, frame and label and is recording", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Compute, "test.list");
    const core::CommandListCore& state = core::coreOf(list);
    CHECK(state.type == QueueType::Compute);
    CHECK(state.frame == 1);
    CHECK(state.label == "test.list");
    CHECK(state.state == core::ListState::Recording);
    CHECK_FALSE(state.passOpen);
    CHECK(state.scopes.empty());
    submit(device, list, QueueType::Compute);
    // The graphics queue waits for the compute submission before the frame ends (VU-rojo-device-0006).
    const Fence done = test::requireCreated(device.createFence(0, "test.done"), "done fence");
    const std::array<FenceValue, 1> computed{ FenceValue{ done, 1 } };
    device.queue(QueueType::Compute).submit({}, {}, computed);
    device.queue(QueueType::Graphics).submit({}, computed);
    device.destroy(done);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a list without a label is recorded as rojorhi.commandlist.unnamed", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, {});
    CHECK(core::coreOf(list).label == "rojorhi.commandlist.unnamed");
    submit(device, list);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("end and submit move a list through its states", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    list.end();
    CHECK(core::coreOf(list).state == core::ListState::Ended);
    const std::array<CommandList, 1> lists{ list };
    device.queue(QueueType::Graphics).submit(lists);
    CHECK(core::coreOf(list).state == core::ListState::Submitted);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a list is reused when its frame slot is reused and not before", "[core]")
{
    Device device = test::requireCreated(createDevice(DeviceDesc{ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList inFrameOne = device.acquireCommandList(QueueType::Graphics, "frame1");
    const core::CommandListCore* const firstState = &core::coreOf(inFrameOne);
    submit(device, inFrameOne);
    device.endFrame();

    device.beginFrame();
    CommandList inFrameTwo = device.acquireCommandList(QueueType::Graphics, "frame2");
    CHECK(&core::coreOf(inFrameTwo) != firstState);
    CHECK(core::coreOf(inFrameOne).label == "frame1");
    submit(device, inFrameTwo);
    device.endFrame();

    device.beginFrame();
    CommandList inFrameThree = device.acquireCommandList(QueueType::Graphics, "frame3");
    CHECK(&core::coreOf(inFrameThree) == firstState);
    CHECK(core::coreOf(inFrameThree).frame == 3);
    CHECK(core::coreOf(inFrameThree).state == core::ListState::Recording);
    submit(device, inFrameThree);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a reused list starts empty and keeps the capacity of its scope stack", "[core]")
{
    Device device = test::requireCreated(createDevice(DeviceDesc{ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList first = device.acquireCommandList(QueueType::Graphics, "frame1");
    for (int i = 0; i < 8; ++i)
    {
        first.beginScope("scope");
    }
    for (int i = 0; i < 8; ++i)
    {
        first.endScope();
    }
    const std::array<std::byte, 16> bytes = {};
    (void)first.uploadFrameData(bytes);
    const size_t capacity = core::coreOf(first).scopes.capacity();
    submit(device, first);
    device.endFrame();
    for (uint64_t frame = 2; frame <= 3; ++frame)
    {
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "next");
        if (frame == 3)
        {
            const core::CommandListCore& state = core::coreOf(list);
            CHECK(state.scopes.empty());
            CHECK(state.scopes.capacity() == capacity);
            CHECK(state.page.host == nullptr);
            CHECK(core::pageUsedBytes(state) == 0);
            CHECK(state.label == "next");
        }
        submit(device, list);
        device.endFrame();
    }
    destroyDevice(device);
}

TEST_CASE("a reused list resets every field it recorded and keeps its containers' capacity", "[core]")
{
    Device device = test::requireCreated(createDevice(DeviceDesc{ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList first = device.acquireCommandList(QueueType::Graphics, "a list label longer than any short string can hold");
    const std::array<std::byte, 16> bytes = {};
    first.setRoot(first.uploadFrameData(bytes, 16));
    first.beginScope("outer");
    first.beginScope("inner");
    first.endScope();
    first.endScope();
    const core::CommandListCore& recorded = core::coreOf(first);
    REQUIRE(recorded.scopeLog.size() == 2);
    REQUIRE(recorded.counts.frameDataUploads == 1);
    const size_t logCapacity = recorded.scopeLog.capacity();
    const size_t labelCapacity = recorded.label.capacity();
    submit(device, first);
    device.endFrame();
    for (uint64_t frame = 2; frame <= 3; ++frame)
    {
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, frame == 3 ? "a shorter label than the first, still long" : "next");
        if (frame == 3)
        {
            const core::CommandListCore& state = core::coreOf(list);
            REQUIRE(&state == &recorded);
            CHECK(state.device == &core::coreOf(device));
            CHECK(state.frame == 3);
            CHECK(state.type == QueueType::Graphics);
            CHECK(state.state == core::ListState::Recording);
            CHECK(state.label == "a shorter label than the first, still long");
            // The label is copied into the list's own string, which keeps its capacity.
            CHECK(state.label.capacity() == labelCapacity);
            CHECK(state.root.lo == 0);
            CHECK(state.root.hi == 0);
            CHECK(state.rootBuffer.bits == 0);
            CHECK_FALSE(state.passOpen);
#ifndef NDEBUG
            CHECK_FALSE(state.pipeline.bound);
            CHECK(state.pass.area.width == 0);
            CHECK(state.pass.colors.empty());
#endif
            CHECK(state.passScopeBase == 0);
            CHECK(state.page.host == nullptr);
            CHECK(state.pageUsedBytes == 0);
            CHECK(state.limit == 0);
            CHECK(state.scopes.empty());
            CHECK(state.scopeLog.empty());
            CHECK(state.scopeLog.capacity() == logCapacity);
            CHECK(state.pendingAccesses.empty());
            CHECK(state.trackerLog.events.empty());
            CHECK(state.trackerLog.command == 0);
            CHECK(state.counts.frameDataUploads == 0);
            CHECK(state.counts.frameArenaBytes == 0);
            CHECK(state.counts.nativeRecordCalls == 0);
        }
        submit(device, list);
        device.endFrame();
    }
    destroyDevice(device);
}

TEST_CASE("a slot hands out distinct lists within one frame", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    device.beginFrame();
    CommandList a = device.acquireCommandList(QueueType::Graphics, "a");
    CommandList b = device.acquireCommandList(QueueType::Graphics, "b");
    CHECK(&core::coreOf(a) != &core::coreOf(b));
    submit(device, a);
    submit(device, b);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("the frame arena counts its pages", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    core::DeviceCore& core = core::coreOf(device);
    CHECK(core.arena().growths() == 0);
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const std::array<std::byte, 8> bytes = {};
    (void)list.uploadFrameData(bytes);
    (void)list.uploadFrameData(bytes);
    CHECK(core.arena().growths() == 1);
    submit(device, list);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("frame data aligns within a page whose host mapping is off the page boundary", "[core]")
{
    constexpr std::array<FrameDataUpload, 5> uploads{ { { 3, 1, 0 }, { 10, 256, 256 }, { 5, 16, 272 }, { 7, 64, 320 }, { 1, 256, 512 } } };
    checkFrameDataAlignments(uploads);
}

TEST_CASE("frame data rounds offsets beyond the page alignment in the slow path", "[core]")
{
    constexpr std::array<FrameDataUpload, 3> uploads{ { { 3, 1, 0 }, { 5, 1024, 768 }, { 1, 256, 1024 } } };
    checkFrameDataAlignments(uploads);
}

TEST_CASE("the first frame data upload on a new page can request alignment beyond the page alignment", "[core]")
{
    constexpr std::array<FrameDataUpload, 2> uploads{ { { 5, 1024, 768 }, { 3, 16, 784 } } };
    checkFrameDataAlignments(uploads);
}

TEST_CASE("a frame data upload at maxBufferSize fits on a fresh page at address zero with alignment 512", "[core]")
{
    MisalignedArenaRecording recording(0);
    const std::vector<std::byte> bytes(core::kFrameArenaPageBytes);
    const core::ArenaAllocation place = core::allocateFrameData(recording.device, recording.list, bytes, 512, MisalignedArenaRecording::createPage, &recording);
    CHECK(place.offset == 0);
    CHECK(place.address == 0);
}

TEST_CASE("a list bumps an arena page only as far as maxAddrOffset and claims a new page beyond it", "[core]")
{
    // The reach is lowered below the standard 1 MiB page, so every page is larger than the reach, as a page made for an
    // upload above 512 MiB is at the portable floor, and the test allocates no such page.
    constexpr uint64_t kReach = 64 * 1024;
    constexpr size_t kChunk = 4 * 1024;
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    core::DeviceCore& core = core::coreOf(device);
    core.capabilities().limits.maxAddrOffset = kReach;
    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
    const std::vector<std::byte> chunk(kChunk);
    std::vector<Addr> addrs;
    for (uint64_t i = 0; i < 2 * kReach / kChunk + 1; ++i)
    {
        addrs.push_back(list.uploadFrameData(chunk));
    }
    for (const Addr& addr : addrs)
    {
        // Every byte of every upload lies below maxAddrOffset (VU-rojo-buffer-0011).
        CHECK(addr.hi + kChunk <= kReach);
    }
    // The page holds exactly the uploads that end at the reach; the next one starts a page at offset zero.
    constexpr size_t kPerPage = kReach / kChunk;
    CHECK(addrs[kPerPage - 1].lo == addrs[0].lo);
    CHECK(addrs[kPerPage - 1].hi == kReach - kChunk);
    CHECK(addrs[kPerPage].lo != addrs[0].lo);
    CHECK(addrs[kPerPage].hi == 0);
    CHECK(addrs[2 * kPerPage].hi == 0);
    CHECK(core.arena().growths() == 3);

    // An upload above the reach still lands at offset zero of a page of its own, and the next upload claims another page.
    const std::vector<std::byte> large(kReach + kChunk);
    const Addr above = list.uploadFrameData(large);
    const Addr after = list.uploadFrameData(chunk);
    CHECK(above.hi == 0);
    CHECK(after.lo != above.lo);
    CHECK(after.hi == 0);
    submit(device, list);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("a frame data upload whose alignment padding does not fit maxBufferSize on a fresh page is fatal", "[core][death]")
{
    test::expectAbort("cannot hold 1048576 bytes aligned to 1024", [] {
        MisalignedArenaRecording recording;
        const std::vector<std::byte> bytes(core::kFrameArenaPageBytes);
        (void)core::allocateFrameData(recording.device, recording.list, bytes, 1024, MisalignedArenaRecording::createPage, &recording);
    });
}

TEST_CASE("a frame data upload whose alignment padding puts its end beyond maxAddrOffset on a fresh page is fatal", "[core][death]")
{
    test::expectAbort("beyond its address's reach", [] {
        constexpr uint64_t kReach = 4096;
        MisalignedArenaRecording recording;
        recording.device.capabilities().limits.maxAddrOffset = kReach;
        const std::vector<std::byte> bytes(kReach - 100);
        (void)core::allocateFrameData(recording.device, recording.list, bytes, 1024, MisalignedArenaRecording::createPage, &recording);
    });
}

TEST_CASE("a frame data upload larger than maxAddrOffset at alignment 1024 lands on a page of its own", "[core]")
{
    constexpr uint64_t kReach = 4096;
    MisalignedArenaRecording recording;
    recording.device.capabilities().limits.maxAddrOffset = kReach;
    const std::vector<std::byte> bytes(kReach + 100);
    const core::ArenaAllocation place =
        core::allocateFrameData(recording.device, recording.list, bytes, 1024, MisalignedArenaRecording::createPage, &recording);
    CHECK(place.offset == 768);
    CHECK(place.address == recording.pageAddress + place.offset);
    CHECK(place.address % 1024 == 0);
    CHECK(place.memory == recording.list.page.host + place.offset);
    CHECK(recording.list.limit == kReach);
    CHECK(recording.list.pageUsedBytes == place.offset + bytes.size());
    CHECK(recording.list.pageUsedBytes > recording.list.limit);
    CHECK(recording.device.arena().growths() == 1);
}

TEST_CASE("a render pass records its state and a pipeline its fields in Debug, and both clear when the pass ends", "[core]")
{
    test::PassKit kit;
    const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = kit.target(Format::RGBA16Float, 4) } };
    kit.list.beginRenderPass(test::fullPass(colors));
    const core::CommandListCore& state = core::coreOf(kit.list);
    CHECK(state.passOpen);
    constexpr std::array<Format, 1> formats = { Format::RGBA16Float };
#ifndef NDEBUG
    // The pass and pipeline state feed the Debug-tier checks only; a Release list holds neither.
    CHECK(state.pass.area.width == test::PassKit::kSize);
    CHECK(state.pass.colors == std::vector<Format>{ Format::RGBA16Float });
    CHECK(state.pass.samples == 4);
    CHECK(state.pass.depthFormat == Format::Undefined);
    CHECK_FALSE(state.pipeline.bound);
    kit.list.setViewport({ .width = 1.0f, .height = 1.0f });
    CHECK(state.pass.viewportSet);
    CHECK_FALSE(state.pass.scissorSet);
    kit.list.setPipeline(kit.graphics(formats, Format::Undefined, 4, PrimitiveClass::Line, true));
    CHECK(state.pipeline.bound);
    CHECK(state.pipeline.primitive == PrimitiveClass::Line);
    CHECK(state.pipeline.depthBias);
#else
    kit.list.setViewport({ .width = 1.0f, .height = 1.0f });
    kit.list.setPipeline(kit.graphics(formats, Format::Undefined, 4, PrimitiveClass::Line, true));
#endif
    kit.list.endRenderPass();
    CHECK_FALSE(state.passOpen);
#ifndef NDEBUG
    CHECK_FALSE(state.pipeline.bound);
#endif
    kit.beginSimplePass();
#ifndef NDEBUG
    CHECK_FALSE(state.pass.viewportSet);
#endif
    kit.list.endRenderPass();
    kit.finish();
}

TEST_CASE("a group total is compared with its limit without the product wrapping", "[core]")
{
    constexpr uint32_t kTotal = 1u << 22;
    // 2^66, which is 0 in 64 bits.
    CHECK_FALSE(core::groupTotalWithin(kTotal, kTotal, kTotal, kTotal));
    CHECK_FALSE(core::groupTotalWithin(UINT32_MAX, UINT32_MAX, UINT32_MAX, kTotal));
    CHECK_FALSE(core::groupTotalWithin(UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX));
    CHECK(core::groupTotalWithin(256, 128, 128, kTotal));
    CHECK(core::groupTotalWithin(1, 1, kTotal, kTotal));
    // 5 * 397 * 2113 is 2^22 + 1.
    CHECK_FALSE(core::groupTotalWithin(5, 397, 2113, kTotal));
    CHECK(core::groupTotalWithin(0, kTotal, kTotal, kTotal));
    CHECK(core::groupTotalWithin(kTotal, 0, kTotal, kTotal));
    CHECK(core::groupTotalWithin(kTotal, kTotal, 0, kTotal));
}

TEST_CASE("scopes record which side of a pass each began on", "[core]")
{
    test::PassKit kit;
    const core::CommandListCore& state = core::coreOf(kit.list);
    kit.list.beginScope("outside");
    kit.beginSimplePass();
    kit.list.beginScope("inside");
    CHECK(state.scopes == std::vector<bool>{ false, true });
    kit.list.endScope();
    kit.list.endRenderPass();
    kit.list.endScope();
    CHECK(state.scopes.empty());
    kit.finish();
}
